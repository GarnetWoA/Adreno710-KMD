/* Host tests for core.c: mock SMMU/TLB, mock CP, randomized client. Run through test.sh. */
#include "core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define MARKER 0x01010200ull
#define PTE_VALID 1ull

struct mock_bo { struct gg_bo b; uint64_t pfn0; };

static uint64_t pte[GG_HEAP_PAGES];
static uint8_t stale[GG_HEAP_PAGES];  /* cleared but not yet invalidated in the TLB */
static uint32_t ring[GG_RING_DWORDS];
static struct gg_core core;
static int unordered, gpu_busy, sync_fails, sick;
static uint32_t marker, rptr, hw_wptr, releases, syncs;
static uint32_t nseen;
static struct gg_ib seen[GG_MAX_IBS];
static uint64_t now, next_pfn = 0x80000;

static void m_set_pte(void *x, uint32_t page, uint64_t v)
{
   (void)x;
   CHECK(page < GG_HEAP_PAGES - 1);
   if (v & PTE_VALID) {
      CHECK(!(pte[page] & PTE_VALID)); /* never valid -> valid */
      CHECK(!stale[page]);             /* reuse before sync */
   } else {
      CHECK(!gpu_busy);                /* v1 only unmaps with the queue idle */
      stale[page] = 1;
   }
   pte[page] = v;
   unordered = 1;
}
static void m_barrier(void *x) { (void)x; unordered = 0; }
static int m_sync(void *x)
{
   (void)x;
   CHECK(!unordered && !gpu_busy);
   syncs++;
   if (sync_fails)
      return 1;
   memset(stale, 0, sizeof(stale));
   return 0;
}
static int m_healthy(void *x) { (void)x; CHECK(!gpu_busy); return !sick && rptr == hw_wptr; }
static uint32_t m_marker(void *x) { (void)x; return marker; }
static void m_release(void *x, struct gg_bo *b)
{
   (void)x;
   CHECK(!b->id && !b->user_va);
   for (uint32_t i = 0; i < b->pages; i++)
      CHECK(!pte[b->page + i] && !stale[b->page + i]);
   releases++;
   free(b);
}

/* CP front end: parses exactly rptr..wptr, checks every IB is mapped now. */
static uint32_t fetch(void) { uint32_t v = ring[rptr]; rptr = (rptr + 1) % GG_RING_DWORDS; return v; }
static uint32_t token;
static void m_publish(void *x, uint32_t wptr)
{
   (void)x;
   CHECK(!unordered && !gpu_busy && wptr < GG_RING_DWORDS && wptr != rptr);
   hw_wptr = wptr;
   nseen = token = 0;
   while (rptr != wptr) {
      uint32_t h = fetch(), op = h >> 16 & 0x7f, n = h & 0x3fff;
      CHECK(h == gg_pkt7(op, n));
      if (op == 0x10) {
         CHECK(rptr + n == GG_RING_DWORDS); /* only as tail filler */
         rptr = 0;
      } else if (op == 0x3f) {
         CHECK(n == 3 && !token);
         struct gg_ib ib = {0};
         ib.iova = fetch();
         ib.iova |= (uint64_t)fetch() << 32;
         ib.dwords = fetch();
         for (uint64_t a = ib.iova; a < ib.iova + ib.dwords * 4ull; a += 4)
            CHECK(pte[(a - GG_VA_START) / GG_PAGE_SIZE] & PTE_VALID);
         seen[nseen++] = ib;
      } else {
         CHECK(h == 0x70460004 && fetch() == 0x08000031);
         CHECK(fetch() == (uint32_t)MARKER && fetch() == 0);
         token = fetch();
         CHECK(token && token != marker);
      }
   }
   CHECK(token);
   gpu_busy = 1;
}
static void gpu_finish(void) { if (gpu_busy) { gpu_busy = 0; marker = token; } }

static const struct gg_ops ops = { m_set_pte, m_barrier, m_sync, m_healthy, m_marker, m_publish, m_release };

static void reset(int ready)
{
   while (core.bos) { struct gg_bo *n = core.bos->next; free(core.bos); core.bos = n; }
   memset(&core, 0, sizeof(core));
   memset(pte, 0, sizeof(pte));
   memset(stale, 0, sizeof(stale));
   memset(ring, 0xaa, sizeof(ring));
   unordered = gpu_busy = sync_fails = sick = 0;
   marker = rptr = hw_wptr = releases = syncs = 0;
   core.ops = &ops;
   core.ring = ring;
   core.marker_iova = MARKER;
   if (ready) {
      CHECK(gg_start_begin(&core) == GG_PENDING);
      gg_start_end(&core, 9, 0, 1, 0);
   }
}

static int32_t alloc(const struct gg_file *f, uint64_t bytes, uint64_t *id, uint64_t *iova)
{
   uint64_t n = gg_pages(bytes), *pfn = malloc((n < GG_HEAP_PAGES ? n : 0) * 8 + 8);
   struct mock_bo *b = calloc(1, sizeof(*b));
   CHECK(pfn && b);
   b->pfn0 = next_pfn;
   for (uint64_t i = 0; n < GG_HEAP_PAGES && i < n; i++)
      pfn[i] = next_pfn++;
   int32_t r = gg_alloc(&core, f, &b->b, bytes, pfn, now);
   free(pfn);
   if (r) { free(b); return r; }
   *id = b->b.id;
   *iova = gg_bo_iova(&b->b);
   for (uint32_t i = 0; i < b->b.pages; i++)
      CHECK(pte[b->b.page + i] == ((b->pfn0 + i) << 12 | 0x443));
   return r;
}
static int32_t submit1(const struct gg_file *f, uint64_t iova, uint32_t dw, uint64_t *fence)
{
   struct gg_ib ib = { iova, dw, 0 };
   return gg_submit(&core, f, &ib, 1, now, fence);
}
static struct gg_status_out status(void) { struct gg_status_out s; gg_status(&core, now, &s); return s; }

static void test_abi(void)
{
   struct { struct gg_submit_in s; struct gg_ib ib[2]; } in = { { { sizeof(in), 1 }, 2, 0 }, { { 0 } } };
   struct gg_free_in fr = { { sizeof(fr), 1 }, 7 };
   CHECK(gg_check(&fr, sizeof(fr), sizeof(fr)) == GG_OK);
   CHECK(gg_check(&fr, sizeof(fr) - 1, sizeof(fr)) == GG_INVALID);
   CHECK(gg_check(&fr, 4, sizeof(fr)) == GG_INVALID);
   CHECK(gg_check(0, 0, sizeof(fr)) == GG_INVALID);
   fr.h.size++; CHECK(gg_check(&fr, sizeof(fr), sizeof(fr)) == GG_INVALID); fr.h.size--;
   fr.h.version = 2; CHECK(gg_check(&fr, sizeof(fr), sizeof(fr)) == GG_REVISION);
   struct gg_alloc_in al = { { sizeof(al), 1 }, 1, 0, 0 };
   struct gg_map_in mp = { { sizeof(mp), 1 }, 1, GG_MAP, 0 };
   CHECK(!gg_check_alloc(&al, sizeof(al)) && gg_check_alloc(&al, 8) == GG_INVALID);
   al.flags = 1; CHECK(gg_check_alloc(&al, sizeof(al)) == GG_INVALID); al.flags = 0;
   al.reserved = 1; CHECK(gg_check_alloc(&al, sizeof(al)) == GG_INVALID);
   CHECK(!gg_check_map(&mp, sizeof(mp)) && gg_check_map(&mp, 8) == GG_INVALID);
   mp.op = GG_UNMAP; CHECK(!gg_check_map(&mp, sizeof(mp)));
   mp.op = 0; CHECK(gg_check_map(&mp, sizeof(mp)) == GG_INVALID); mp.op = 3; CHECK(gg_check_map(&mp, sizeof(mp)) == GG_INVALID);
   mp.op = GG_MAP; mp.reserved = 1; CHECK(gg_check_map(&mp, sizeof(mp)) == GG_INVALID);
   CHECK(gg_check_submit(&in, sizeof(in)) == GG_OK);
   CHECK(gg_check_submit(&in, sizeof(in) - 16) == GG_INVALID);
   CHECK(gg_check_submit(&in, 12) == GG_INVALID);
   in.s.reserved = 1; CHECK(gg_check_submit(&in, sizeof(in)) == GG_INVALID); in.s.reserved = 0;
   in.s.count = 0x10000002; /* count*16 wraps in 32 bits */
   CHECK(gg_check_submit(&in, sizeof(in)) == GG_INVALID);
   in.s.count = 0; in.s.h.size = 16; CHECK(gg_check_submit(&in, 16) == GG_INVALID);
   CHECK(GG_IOC_QUERY == 0x8000e000u && GG_IOC_STATUS == 0x8000e01cu);
}

static void test_state(void)
{
   struct gg_file a = {0}; uint64_t id, va;
   reset(0);
   CHECK(status().state == GG_STATE_IDLE && alloc(&a, 1, &id, &va) == GG_NOT_READY);
   CHECK(gg_start_begin(&core) == GG_PENDING && gg_start_begin(&core) == GG_BUSY);
   gg_start_end(&core, 1, GG_R_START, 0, 0); /* preflight miss: may retry */
   CHECK(status().state == GG_STATE_IDLE && gg_start_begin(&core) == GG_PENDING);
   gg_start_end(&core, 9, 0, 1, 0);
   CHECK(gg_start_begin(&core) == GG_OK && status().state == GG_STATE_READY);
   reset(0);
   gg_start_begin(&core);
   gg_start_end(&core, 4, GG_R_START, 1, 0);
   CHECK(gg_start_begin(&core) == GG_REMOVED && status().stage == 4);
   reset(0);
   gg_start_begin(&core);
   gg_lost(&core, GG_R_POWER);
   gg_start_end(&core, 9, 0, 1, 0);
   CHECK(status().state == GG_STATE_LOST && status().reason == GG_R_POWER && status().stage == 9);
}

static void test_ring(void)
{
   CHECK(gg_pkt7(0x3f, 3) == 0x70bf8003 && gg_pkt7(0x46, 4) == 0x70460004 && gg_pkt7(0x66, 1) == 0x70e60001);
   /* Exhaustive near both ends: reservation never touches unread words or closes the gap. */
   for (uint32_t r = 0; r < GG_RING_DWORDS; r += (r > 40 && r < 8150) ? 37 : 1)
      for (uint32_t w = 0; w < GG_RING_DWORDS - 1; w += (w > 40 && w < 8150) ? 41 : 1)
         for (uint32_t n = 1; n < 1100; n += n < 40 ? 1 : 97) {
            uint32_t nw = w, at = ~0u;
            if (gg_ring_reserve(ring, r, &nw, n, &at)) { CHECK(nw == w); continue; }
            uint32_t freew = r > w ? r - w : GG_RING_DWORDS - w + r;
            uint32_t used = nw > w ? nw - w : GG_RING_DWORDS - w + nw;
            CHECK(nw == at + n && nw <= GG_RING_DWORDS - 2 && used < freew);
            CHECK(at == w || (at == 0 && ring[w] == gg_pkt7(0x10, GG_RING_DWORDS - w - 1)));
         }
   for (uint32_t w = 0; w < GG_RING_DWORDS - 1; w++)
      for (uint32_t n = 9; n <= 4 * GG_MAX_IBS + 5; n += 4) {
         uint32_t nw = w, at;
         CHECK(!gg_ring_reserve(ring, w, &nw, n, &at)); /* idle ring always fits a submit */
      }
}

static void test_basic(void)
{
   struct gg_file a = {0}, b = {0}, d = {0}; uint64_t id, va, id2, va2, f, old; struct gg_bo *bo;
   reset(1);
   uint64_t all = status().heap_free;
   CHECK(all == GG_VA_SIZE);
   CHECK(alloc(&a, 0, &id, &va) == GG_INVALID && alloc(&a, ~0ull, &id, &va) == GG_NO_RESOURCE);
   CHECK(alloc(&a, GG_VA_SIZE, &id, &va) == GG_NO_RESOURCE && !core.owner);
   CHECK(alloc(&a, 0x15000, &id, &va) == GG_OK && va == 0x01200000); /* Mesa fixture address */
   CHECK(alloc(&b, 1, &id2, &va2) == GG_BUSY);
   CHECK(submit1(&b, va, 4, &f) == GG_BUSY && gg_wait_check(&core, &b, 1, now) == GG_BUSY);
   CHECK(submit1(&a, va, 0, &f) == GG_INVALID && submit1(&a, va + 2, 1, &f) == GG_INVALID);
   CHECK(submit1(&a, va, 0x15000 / 4 + 1, &f) == GG_INVALID && submit1(&a, va + 0x15000, 1, &f) == GG_INVALID);
   CHECK(submit1(&a, va - 4, 1, &f) == GG_INVALID && submit1(&a, va | 1ull << 32, 1, &f) == GG_INVALID);
   CHECK(submit1(&a, va, 0x100000, &f) == GG_INVALID && gg_submit(&core, &a, 0, 0, now, &f) == GG_INVALID);
   CHECK(gg_wait_check(&core, &a, 0, now) == GG_NOT_FOUND && gg_wait_check(&core, &a, 1, now) == GG_NOT_FOUND);
   CHECK(submit1(&a, va + 0x14ffc, 1, &f) == GG_OK && f == 1 && nseen == 1);
   CHECK(submit1(&a, va, 1, &f) == GG_BUSY && gg_wait_check(&core, &a, 1, now) == GG_PENDING);
   /* alloc and free while in flight: free is deferred, its IOVA is not reused */
   CHECK(alloc(&a, 4096, &id2, &va2) == GG_OK && va2 == 0x01216000);
   CHECK(gg_free(&core, &a, id2, now) == GG_OK && gg_free(&core, &a, id2, now) == GG_NOT_FOUND);
   CHECK(status().deferred_bytes == 4096 && !releases);
   old = va2;
   CHECK(alloc(&a, 4096, &id2, &va2) == GG_OK && va2 != old);
   gpu_finish();
   CHECK(gg_wait_check(&core, &a, 1, now) == GG_OK && releases == 1 && !status().deferred_bytes);
   uint64_t id3;
   CHECK(alloc(&a, 4096, &id3, &va2) == GG_OK && va2 == old); /* hole reused after sync */
   /* mapped BO cannot be freed */
   CHECK(gg_lookup(&core, &a, id, &bo) == GG_OK);
   bo->user_va = 1; CHECK(gg_free(&core, &a, id, now) == GG_BUSY); bo->user_va = 0;
   /* client dies mid-run: owner kept until drained */
   CHECK(submit1(&a, va, 1, &f) == GG_OK && f == 2);
   gg_close(&core, &b, now); CHECK(!core.closing);
   gg_close(&core, &a, now);
   CHECK(alloc(&d, 1, &id2, &va2) == GG_BUSY && alloc(&a, 1, &id2, &va2) == GG_CLOSED);
   gpu_finish();
   CHECK(status().heap_free == all && !core.owner && !core.bos);
   CHECK(alloc(&d, 1, &id2, &va2) == GG_OK && va2 == GG_VA_START);
}

static void test_review2(void)
{
   struct gg_file a = {0}, b = {0}; uint64_t id, va, f; struct gg_bo *bo;
   /* bring-up leaves the ring at a non-zero WPTR */
   reset(0);
   gg_start_begin(&core);
   rptr = hw_wptr = 0x29;
   gg_start_end(&core, 9, 0, 1, 0x29);
   CHECK(!alloc(&a, 0x500000, &id, &va) && !submit1(&a, va, 4, &f) && hw_wptr == 0x29 + 9);
   gpu_finish();
   /* other handles cannot reach the BO; IB limits hold inside a large BO */
   CHECK(gg_lookup(&core, &b, id, &bo) == GG_BUSY && gg_free(&core, &b, id, now) == GG_BUSY);
   CHECK(submit1(&a, va, GG_MAX_IB_DWORDS + 1, &f) == GG_INVALID);
   struct gg_ib ib = { va, 1, 1 };
   CHECK(gg_submit(&core, &a, &ib, 1, now, &f) == GG_INVALID);
   /* clock sampled before another thread submitted */
   now = 1001;
   CHECK(!submit1(&a, va, 1, &f) && gg_wait_check(&core, &a, f, 1000) == GG_PENDING);
   gpu_finish();
   gg_close(&core, &a, now);
   /* ALLOC still running when its handle was cleaned up */
   CHECK(alloc(&a, 1, &id, &va) == GG_CLOSED && !core.owner);
   CHECK(!alloc(&b, 1, &id, &va));
}

static void test_fence_low32(void)
{
   struct gg_file a = {0}; uint64_t id, va, f;
   reset(1);
   CHECK(!alloc(&a, 4096, &id, &va));
   core.submitted = core.completed = 0xfffffffeull;
   marker = 0xfffffffe;
   CHECK(!submit1(&a, va, 1, &f) && f == 0xffffffffull); gpu_finish();
   CHECK(!submit1(&a, va, 1, &f) && f == 0x100000001ull);
   CHECK(gg_wait_check(&core, &a, 0x100000000ull, now) == GG_NOT_FOUND);
   gpu_finish();
   CHECK(gg_wait_check(&core, &a, f, now) == GG_OK);
}

static void test_lost(void)
{
   struct gg_file a = {0}; uint64_t id, va, f; struct gg_bo *bo;
   for (int why = 0; why < 5; why++) {
      reset(1); a.cleaned = 0;
      CHECK(!alloc(&a, 4096, &id, &va));
      if (why == 0) { sick = 1; CHECK(submit1(&a, va, 1, &f) == GG_REMOVED && hw_wptr == 0); }
      if (why == 1) {
         CHECK(!submit1(&a, va, 1, &f));
         now += GG_WATCHDOG_MS; CHECK(gg_wait_check(&core, &a, f, now) == GG_PENDING);
         now++; CHECK(gg_wait_check(&core, &a, f, now) == GG_REMOVED);
         gpu_finish(); /* late completion revives nothing */
      }
      if (why == 2) { sync_fails = 1; gg_free(&core, &a, id, now); sync_fails = 0; }
      if (why == 3) { CHECK(!gg_lookup(&core, &a, id, &bo)); bo->user_va = 1; gg_close(&core, &a, now); }
      if (why == 4) { /* job faults but its marker lands */
         CHECK(!submit1(&a, va, 1, &f));
         gpu_finish(); sick = 1;
         CHECK(gg_wait_check(&core, &a, f, now) == GG_REMOVED && gg_free(&core, &a, id, now) == GG_REMOVED);
      }
      static const uint32_t want[] = { GG_R_HEALTH, GG_R_WATCHDOG, GG_R_TLB, GG_R_MAPPED_AT_CLOSE, GG_R_HEALTH };
      CHECK(status().state == GG_STATE_LOST && status().reason == want[why]);
      CHECK(alloc(&a, 1, &id, &va) == GG_REMOVED && submit1(&a, va, 1, &f) == GG_REMOVED);
      gg_lost(&core, GG_R_POWER); CHECK(status().reason == want[why]); /* first evidence kept */
      if (core.bos->id) CHECK(!gg_lookup(&core, &a, core.bos->id, &bo)); /* UNMAP still possible */
      gg_close(&core, &a, now);
      CHECK(!releases && core.bos); /* quarantined until reboot */
   }
   /* completion seen in the same poll as the deadline wins */
   reset(1); a.cleaned = 0;
   CHECK(!alloc(&a, 4096, &id, &va) && !submit1(&a, va, 1, &f));
   gpu_finish(); now += 10 * GG_WATCHDOG_MS;
   CHECK(gg_wait_check(&core, &a, f, now) == GG_OK);
}

static void test_random(unsigned seed)
{
   enum { N = 64 };
   static struct { uint64_t id, va, pages; } bo[N];
   struct gg_file a = {0}; uint64_t f, wraps = 0, submits = 0, reused = 0;
   srand(seed);
   memset(bo, 0, sizeof(bo));
   reset(1);
   for (int step = 0; step < 60000; step++) {
      int i = rand() % N, op = rand() % 8;
      now++;
      if (op < 2 && !bo[i].id) {
         uint64_t pages = rand() % 8 ? 1 + rand() % 40 : 1 + rand() % 4000, id, va;
         int32_t r = alloc(&a, pages * 4096 - rand() % 4096, &id, &va);
         if (r) { CHECK(r == GG_NO_RESOURCE); continue; }
         for (int k = 0; k < N; k++) /* disjoint, guard page kept */
            CHECK(!bo[k].id || va >= bo[k].va + (bo[k].pages + 1) * 4096 || bo[k].va >= va + (pages + 1) * 4096);
         bo[i].id = id; bo[i].va = va; bo[i].pages = pages;
         reused += releases > 0;
      } else if (op == 2 && bo[i].id) {
         CHECK(!gg_free(&core, &a, bo[i].id, now));
         bo[i].id = 0;
      } else if (op < 6) {
         struct gg_ib ib[GG_MAX_IBS];
         uint32_t n = 0, want = rand() % 4 ? 1 + rand() % 8 : 1 + rand() % GG_MAX_IBS, before = hw_wptr;
         for (int tries = 0; n < want && tries < 2000; tries++) {
            int k = rand() % N;
            if (!bo[k].id) continue;
            uint32_t dw = 1 + rand() % 1024, off = rand() % (bo[k].pages * 1024 - dw + 1);
            ib[n++] = (struct gg_ib){ bo[k].va + off * 4ull, dw, 0 };
         }
         if (!n) continue;
         int busy = gpu_busy;
         int32_t r = gg_submit(&core, &a, ib, n, now, &f);
         CHECK(r == (busy ? GG_BUSY : GG_OK));
         if (!r) {
            CHECK(f == ++submits && nseen == n && !memcmp(seen, ib, n * sizeof(ib[0])));
            wraps += hw_wptr < before;
         }
      } else if (rand() % 2) {
         gpu_finish();
      }
   }
   gpu_finish();
   gg_close(&core, &a, now);
   struct gg_status_out s = status();
   CHECK(s.state == GG_STATE_READY && s.heap_free == GG_VA_SIZE && !s.deferred_bytes && s.completed == submits);
   CHECK(wraps > 20 && releases > 100 && reused > 100);
   printf("random seed %u: %llu submits, %llu wraps, %u frees, %u syncs\n", seed,
          (unsigned long long)submits, (unsigned long long)wraps, releases, syncs);
}

int main(void)
{
   test_abi();
   test_state();
   test_ring();
   test_basic();
   test_review2();
   test_fence_low32();
   test_lost();
   for (unsigned s = 1; s <= 5; s++)
      test_random(s);
   reset(0);
   puts("PASS");
   return 0;
}
