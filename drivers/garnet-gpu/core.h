/* Portable driver core: BO/IOVA table, deferred free, ring, fences, state. No OS calls, no allocation.
 * Every function except gg_check* runs under the device lock, and now_ms is sampled under it. Design: collect/2026-12-22-gpu-kmdf/DESIGN.md. */
#ifndef GARNET_GPU_CORE_H
#define GARNET_GPU_CORE_H
#include "garnet_gpu_abi.h"

/* Values are the NTSTATUS codes returned to the client. */
#define GG_OK          ((int32_t)0)
#define GG_PENDING     ((int32_t)0x00000103) /* STATUS_PENDING */
#define GG_BUSY        ((int32_t)0x80000011) /* STATUS_DEVICE_BUSY */
#define GG_INVALID     ((int32_t)0xC000000D) /* STATUS_INVALID_PARAMETER */
#define GG_REVISION    ((int32_t)0xC0000059) /* STATUS_REVISION_MISMATCH */
#define GG_NO_RESOURCE ((int32_t)0xC000009A) /* STATUS_INSUFFICIENT_RESOURCES */
#define GG_CLOSED      ((int32_t)0xC0000128) /* STATUS_FILE_CLOSED */
#define GG_NOT_READY   ((int32_t)0xC00000A3) /* STATUS_DEVICE_NOT_READY */
#define GG_NOT_FOUND   ((int32_t)0xC0000225) /* STATUS_NOT_FOUND */
#define GG_REMOVED     ((int32_t)0xC00002B6) /* STATUS_DEVICE_REMOVED */

#define GG_RING_DWORDS 8192u
#define GG_HEAP_PAGES  ((uint32_t)(GG_VA_SIZE / GG_PAGE_SIZE))
#define GG_PTE_ATTR    0x443ull /* page, AP RW, AF, AttrIndx 0 = Normal NC (gmuboot v10) */
#define GG_WATCHDOG_MS 5000u

enum gg_reason { GG_R_NONE, GG_R_START, GG_R_TLB, GG_R_HEALTH, GG_R_WATCHDOG, GG_R_MAPPED_AT_CLOSE, GG_R_POWER };

/* Embedded in the shell's per-handle context, zeroed at create. */
struct gg_file { int cleaned; };

/* Embedded in the shell's BO object, which also owns the pages. */
struct gg_bo {
   struct gg_bo *next;  /* sorted by page */
   uint64_t id;         /* 0 once freed; pages and IOVA stay reserved until drained */
   uint64_t user_va;    /* set and cleared by the shell */
   uint32_t page, pages;
};

struct gg_ops {
   void (*set_pte)(void *ctx, uint32_t page, uint64_t pte);
   void (*barrier)(void *ctx);
   int (*tlb_sync)(void *ctx);                  /* CB4 TLBIALL + bounded sync; 0 = done */
   int (*healthy)(void *ctx);                   /* full gate: GX on, FSR, TSB, CP faults, RPTR == WPTR (bounded poll) */
   uint32_t (*marker)(void *ctx);
   void (*publish)(void *ctx, uint32_t wptr);   /* barrier, then CP_RB_WPTR once */
   void (*release)(void *ctx, struct gg_bo *bo); /* free pages and object */
};

struct gg_core {
   const struct gg_ops *ops;
   void *ctx;
   volatile uint32_t *ring;
   uint64_t marker_iova;
   struct gg_bo *bos;
   const struct gg_file *owner; /* compared only, may dangle while closing; NULL = unclaimed */
   int closing;
   uint32_t state, stage, reason;
   uint32_t wptr;
   uint64_t next_id, submitted, completed, submit_ms;
};

int32_t gg_check(const void *in, uint64_t in_len, uint64_t expected);
int32_t gg_check_alloc(const void *in, uint64_t in_len);
int32_t gg_check_map(const void *in, uint64_t in_len);
int32_t gg_check_submit(const void *in, uint64_t in_len);

int32_t gg_start_begin(struct gg_core *c);
void gg_start_end(struct gg_core *c, uint32_t stage, uint32_t reason, int wrote_hw, uint32_t wptr);
void gg_lost(struct gg_core *c, uint32_t reason);
void gg_poll(struct gg_core *c, uint64_t now_ms);

int32_t gg_can_alloc(struct gg_core *c, const struct gg_file *file, uint64_t bytes, uint64_t now_ms);
int32_t gg_alloc(struct gg_core *c, const struct gg_file *file, struct gg_bo *bo, uint64_t bytes, const uint64_t *pfns, uint64_t now_ms);
int32_t gg_lookup(struct gg_core *c, const struct gg_file *file, uint64_t id, struct gg_bo **bo);
int32_t gg_free(struct gg_core *c, const struct gg_file *file, uint64_t id, uint64_t now_ms);
void gg_close(struct gg_core *c, struct gg_file *file, uint64_t now_ms);
int32_t gg_submit(struct gg_core *c, const struct gg_file *file, const struct gg_ib *ibs, uint32_t count, uint64_t now_ms, uint64_t *fence);
int32_t gg_wait_check(struct gg_core *c, const struct gg_file *file, uint64_t fence, uint64_t now_ms);
void gg_status(struct gg_core *c, uint64_t now_ms, struct gg_status_out *out);

/* Exposed for the tests. */
uint32_t gg_pkt7(uint32_t opcode, uint32_t count);
int gg_ring_reserve(volatile uint32_t *ring, uint32_t rptr, uint32_t *wptr, uint32_t dwords, uint32_t *at);

static inline uint64_t gg_bo_iova(const struct gg_bo *bo) { return GG_VA_START + (uint64_t)bo->page * GG_PAGE_SIZE; }
static inline uint64_t gg_pages(uint64_t bytes) { return bytes / GG_PAGE_SIZE + (bytes % GG_PAGE_SIZE != 0); }
#endif
