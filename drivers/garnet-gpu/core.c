#include "core.h"

#define CP_NOP 0x10u
#define CP_INDIRECT_BUFFER_PFE 0x3fu
#define CP_EVENT_WRITE 0x46u
#define CACHE_CLEAN_TS 0x08000031u /* CACHE_CLEAN | BIT27 timestamp write; BIT31 (IRQ) never */

/* ---- input shape ---- */

int32_t gg_check(const void *in, uint64_t in_len, uint64_t expected)
{
   const struct gg_hdr *h = in;
   if (!in || in_len < sizeof(*h))
      return GG_INVALID;
   if (h->version != GG_ABI_VERSION)
      return GG_REVISION;
   return in_len == expected && h->size == expected ? GG_OK : GG_INVALID;
}

int32_t gg_check_alloc(const void *in, uint64_t in_len)
{
   const struct gg_alloc_in *a = in;
   int32_t r = gg_check(in, in_len, sizeof(*a));
   return r ? r : a->flags || a->reserved ? GG_INVALID : GG_OK;
}

int32_t gg_check_map(const void *in, uint64_t in_len)
{
   const struct gg_map_in *m = in;
   int32_t r = gg_check(in, in_len, sizeof(*m));
   return r ? r : (m->op != GG_MAP && m->op != GG_UNMAP) || m->reserved ? GG_INVALID : GG_OK;
}

int32_t gg_check_submit(const void *in, uint64_t in_len)
{
   const struct gg_submit_in *s = in;
   if (!in || in_len < sizeof(*s))
      return gg_check(in, in_len, sizeof(*s));
   int32_t r = gg_check(in, in_len, sizeof(*s) + (uint64_t)s->count * sizeof(struct gg_ib));
   if (r)
      return r;
   return s->count && s->count <= GG_MAX_IBS && !s->reserved ? GG_OK : GG_INVALID;
}

/* ---- state ---- */

void gg_lost(struct gg_core *c, uint32_t reason)
{
   if (c->state == GG_STATE_LOST)
      return; /* keep first evidence */
   c->state = GG_STATE_LOST;
   c->reason = reason;
}

/* GG_PENDING: caller now runs the bring-up and must call gg_start_end. */
int32_t gg_start_begin(struct gg_core *c)
{
   if (c->state == GG_STATE_READY)
      return GG_OK;
   if (c->state == GG_STATE_LOST)
      return GG_REMOVED;
   if (c->state == GG_STATE_STARTING)
      return GG_BUSY;
   c->state = GG_STATE_STARTING;
   return GG_PENDING;
}

void gg_start_end(struct gg_core *c, uint32_t stage, uint32_t reason, int wrote_hw, uint32_t wptr)
{
   c->stage = stage;
   if (c->state != GG_STATE_STARTING)
      return; /* went LOST meanwhile (power) */
   c->wptr = wptr; /* the bring-up already used the ring */
   c->reason = reason;
   c->state = !reason ? GG_STATE_READY : wrote_hw ? GG_STATE_LOST : GG_STATE_IDLE;
}

static int in_flight(const struct gg_core *c) { return c->submitted != c->completed; }

/* Queue idle only: nothing the GPU runs can still use these translations. */
static void drain(struct gg_core *c)
{
   struct gg_bo *bo, **link;
   int any = 0;

   for (bo = c->bos; bo; bo = bo->next) {
      if (bo->id)
         continue;
      for (uint32_t i = 0; i < bo->pages; i++)
         c->ops->set_pte(c->ctx, bo->page + i, 0);
      any = 1;
   }
   if (any) {
      c->ops->barrier(c->ctx);
      if (c->ops->tlb_sync(c->ctx)) {
         gg_lost(c, GG_R_TLB); /* pages and IOVAs leak until reboot */
         return;
      }
      for (link = &c->bos; (bo = *link);) {
         if (bo->id) {
            link = &bo->next;
         } else {
            *link = bo->next;
            c->ops->release(c->ctx, bo);
         }
      }
   }
   if (c->closing) {
      c->owner = 0;
      c->closing = 0;
   }
}

/* Runs first in every operation, so deferred frees never outlive an idle queue. */
void gg_poll(struct gg_core *c, uint64_t now_ms)
{
   if (c->state != GG_STATE_READY)
      return;
   if (in_flight(c)) {
      if (c->ops->marker(c->ctx) == (uint32_t)c->submitted) {
         /* A faulted job still writes its marker (OBSERVED 2026-12-15, TSB). */
         if (c->ops->healthy(c->ctx))
            c->completed = c->submitted;
         else
            gg_lost(c, GG_R_HEALTH);
      } else if (now_ms > c->submit_ms && now_ms - c->submit_ms > GG_WATCHDOG_MS) {
         gg_lost(c, GG_R_WATCHDOG);
      }
   }
   if (c->state == GG_STATE_READY && !in_flight(c))
      drain(c);
}

static int32_t enter(struct gg_core *c, uint64_t now_ms)
{
   gg_poll(c, now_ms);
   return c->state == GG_STATE_READY ? GG_OK : c->state == GG_STATE_LOST ? GG_REMOVED : GG_NOT_READY;
}

/* ---- buffers ---- */

/* The shell also calls this before it allocates pages. */
int32_t gg_can_alloc(struct gg_core *c, const struct gg_file *file, uint64_t bytes, uint64_t now_ms)
{
   int32_t r = enter(c, now_ms);

   if (r)
      return r;
   if (file->cleaned)
      return GG_CLOSED; /* raced file cleanup: nobody would release the ownership */
   if (c->owner && (c->owner != file || c->closing))
      return GG_BUSY;
   if (!bytes)
      return GG_INVALID;
   return gg_pages(bytes) < GG_HEAP_PAGES ? GG_OK : GG_NO_RESOURCE;
}

/* pfns: gg_pages(bytes) entries. On failure the caller still owns bo and its pages. */
int32_t gg_alloc(struct gg_core *c, const struct gg_file *file, struct gg_bo *bo, uint64_t bytes, const uint64_t *pfns, uint64_t now_ms)
{
   uint64_t pages = gg_pages(bytes);
   int32_t r = gg_can_alloc(c, file, bytes, now_ms);

   if (r)
      return r;

   /* First fit, one trailing guard page.
    * shortcut: linear list, upgrade when thousands of BOs show up in a profile. */
   uint32_t at = 0;
   struct gg_bo **link = &c->bos;
   while (*link && (*link)->page - at < pages + 1) {
      at = (*link)->page + (*link)->pages + 1;
      link = &(*link)->next;
   }
   if (at + pages + 1 > GG_HEAP_PAGES)
      return GG_NO_RESOURCE;

   bo->page = at;
   bo->pages = (uint32_t)pages;
   bo->user_va = 0;
   for (uint32_t i = 0; i < bo->pages; i++)
      c->ops->set_pte(c->ctx, at + i, pfns[i] * GG_PAGE_SIZE | GG_PTE_ATTR);
   c->ops->barrier(c->ctx);

   bo->id = ++c->next_id;
   bo->next = *link;
   *link = bo;
   c->owner = file;
   return GG_OK;
}

/* No state check: UNMAP must work when LOST. */
int32_t gg_lookup(struct gg_core *c, const struct gg_file *file, uint64_t id, struct gg_bo **out)
{
   if (c->owner != file)
      return GG_BUSY;
   for (struct gg_bo *bo = c->bos; bo; bo = bo->next) {
      if (id && bo->id == id) {
         *out = bo;
         return GG_OK;
      }
   }
   return GG_NOT_FOUND;
}

int32_t gg_free(struct gg_core *c, const struct gg_file *file, uint64_t id, uint64_t now_ms)
{
   struct gg_bo *bo;
   int32_t r = enter(c, now_ms);

   if (r || (r = gg_lookup(c, file, id, &bo)))
      return r;
   if (bo->user_va)
      return GG_BUSY;
   bo->id = 0;
   gg_poll(c, now_ms);
   return GG_OK;
}

/* File cleanup, after the shell unmapped every BO. Never waits: the owner slot frees once drained. */
void gg_close(struct gg_core *c, struct gg_file *file, uint64_t now_ms)
{
   file->cleaned = 1;
   if (c->owner != file)
      return;
   for (struct gg_bo *bo = c->bos; bo; bo = bo->next) {
      if (bo->user_va)
         gg_lost(c, GG_R_MAPPED_AT_CLOSE); /* never release mapped pages */
      bo->id = 0;
   }
   c->closing = 1;
   gg_poll(c, now_ms);
}

/* ---- submission ---- */

uint32_t gg_pkt7(uint32_t opcode, uint32_t count)
{
#define ODD(v) (0x9669u >> (((v) ^ (v) >> 4 ^ (v) >> 8 ^ (v) >> 12) & 0xf) & 1u) /* v < 2^16 */
   return 0x70000000u | count | ODD(count) << 15 | opcode << 16 | ODD(opcode) << 23;
#undef ODD
}

/* KGSL adreno_ringbuffer_allocspace(). Returns 0 and the write position, or -1 when full. */
int gg_ring_reserve(volatile uint32_t *ring, uint32_t rptr, uint32_t *wptr, uint32_t dwords, uint32_t *at)
{
   uint32_t w = *wptr;

   if (rptr <= w) {
      if (w + dwords <= GG_RING_DWORDS - 2) {
         *at = w;
         *wptr = w + dwords;
         return 0;
      }
      if (dwords < rptr) {
         ring[w] = gg_pkt7(CP_NOP, GG_RING_DWORDS - w - 1);
         *at = 0;
         *wptr = dwords;
         return 0;
      }
   }
   if (w + dwords < rptr) {
      *at = w;
      *wptr = w + dwords;
      return 0;
   }
   return -1;
}

/* Queue idle: enter() already drained freed BOs, so every BO listed is live. */
static int ib_ok(const struct gg_core *c, const struct gg_ib *ib)
{
   if (ib->reserved || !ib->dwords || ib->dwords > GG_MAX_IB_DWORDS || ib->iova & 3)
      return 0;
   for (const struct gg_bo *bo = c->bos; bo; bo = bo->next) {
      uint64_t start = gg_bo_iova(bo), size = (uint64_t)bo->pages * GG_PAGE_SIZE;
      if (ib->iova >= start && ib->iova - start < size)
         return ib->dwords * 4ull <= size - (ib->iova - start);
   }
   return 0;
}

int32_t gg_submit(struct gg_core *c, const struct gg_file *file, const struct gg_ib *ibs, uint32_t count, uint64_t now_ms, uint64_t *fence)
{
   uint32_t at, i, wptr = c->wptr;
   int32_t r = enter(c, now_ms);

   if (r)
      return r;
   if (c->owner != file || c->closing || in_flight(c))
      return GG_BUSY;
   if (!count || count > GG_MAX_IBS)
      return GG_INVALID;
   for (i = 0; i < count; i++)
      if (!ib_ok(c, &ibs[i]))
         return GG_INVALID;
   if (!c->ops->healthy(c->ctx)) {
      gg_lost(c, GG_R_HEALTH);
      return GG_REMOVED;
   }
   /* Idle and healthy() checked RPTR == WPTR, so the whole ring is free. */
   if (gg_ring_reserve(c->ring, wptr, &wptr, count * 4 + 5, &at))
      return GG_NO_RESOURCE;

   uint64_t f = c->submitted + 1;
   if (!(uint32_t)f)
      f++; /* token 0 is the marker's reset value */

   volatile uint32_t *p = c->ring + at;
   for (i = 0; i < count; i++) {
      *p++ = gg_pkt7(CP_INDIRECT_BUFFER_PFE, 3);
      *p++ = (uint32_t)ibs[i].iova;
      *p++ = (uint32_t)(ibs[i].iova >> 32);
      *p++ = ibs[i].dwords;
   }
   *p++ = gg_pkt7(CP_EVENT_WRITE, 4);
   *p++ = CACHE_CLEAN_TS;
   *p++ = (uint32_t)c->marker_iova;
   *p++ = (uint32_t)(c->marker_iova >> 32);
   *p++ = (uint32_t)f;

   c->wptr = wptr;
   c->submitted = f;
   c->submit_ms = now_ms;
   c->ops->publish(c->ctx, wptr);
   *fence = f;
   return GG_OK;
}

/* GG_OK done, GG_PENDING keep waiting, else final error. */
int32_t gg_wait_check(struct gg_core *c, const struct gg_file *file, uint64_t fence, uint64_t now_ms)
{
   int32_t r = enter(c, now_ms);

   if (r)
      return r;
   if (c->owner != file)
      return GG_BUSY;
   if (!(uint32_t)fence || fence > c->submitted) /* low half 0 is never issued */
      return GG_NOT_FOUND;
   return fence <= c->completed ? GG_OK : GG_PENDING;
}

void gg_status(struct gg_core *c, uint64_t now_ms, struct gg_status_out *out)
{
   uint64_t used = 0, deferred = 0;

   gg_poll(c, now_ms);
   for (const struct gg_bo *bo = c->bos; bo; bo = bo->next) {
      used += bo->pages + 1ull;
      deferred += bo->id ? 0 : bo->pages;
   }
   out->h.size = sizeof(*out);
   out->h.version = GG_ABI_VERSION;
   out->state = c->state;
   out->stage = c->stage;
   out->reason = c->reason;
   out->in_flight = in_flight(c);
   out->submitted = c->submitted;
   out->completed = c->completed;
   out->deferred_bytes = deferred * GG_PAGE_SIZE;
   out->heap_free = (GG_HEAP_PAGES - used) * GG_PAGE_SIZE;
}
