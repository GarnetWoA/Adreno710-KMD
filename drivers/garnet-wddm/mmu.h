/* VidMm page tables as ARM LPAE descriptors, process roots, and paging commands. Portable. PASSIVE, caller serializes (the wait callback
 * may sleep). Design: collect/2026-12-23-wddm-exec/DESIGN.md section 1, with its amendments. */
#ifndef GARNET_MMU_H
#define GARNET_MMU_H
#include "../garnet-gpu/hw.h"
#include "garnet_wddm_abi.h"

#define MMU_LEAF 0u
#define MMU_ROOT 2u
#define MMU_ROOTS 128u
#define MMU_ROOT_ENTRIES 2u

struct mmu_pte { uint64_t flags, page; }; /* = DXGK_PTE */

struct mmu_process {
   uint32_t slot;  /* 1.. ; 0 = free */
   uint32_t bad;   /* an entry could not be translated: its next submission is refused */
   uint64_t root;  /* physical address of the VidMm root in use; 0 = none yet */
   volatile uint32_t screen_flags, progress_jobs; /* bit 0 primary, bit 1 unknown handle; reset on slot reuse */
};

struct mmu_root { uint64_t pa, tables[MMU_ROOT_ENTRIES]; const struct mmu_process *owner; uint32_t replaced; };

struct mmu {
   struct mmu_process processes[HW_SLOTS]; /* [0] unused */
   struct mmu_root roots[MMU_ROOTS];
   void (*wait)(uint32_t slot); /* until no job of this slot runs; 0 = no job at all */
};

struct mmu_process *mmu_create(struct mmu *m);
/* The last job of the process has retired. */
void mmu_destroy(struct mmu *m, struct mmu_process *p);
/* 0 = the request has a shape we never declared; nothing was written. p may be NULL (owner not known). */
int mmu_update(struct mmu *m, struct mmu_process *p, uint32_t level, volatile uint64_t *table, uint64_t table_pa, uint32_t start, uint32_t count,
               const struct mmu_pte *e, int repeat, int initial);
int mmu_set_root(struct mmu *m, struct mmu_process *p, uint64_t root_pa);

/* Append commands to a DMA buffer of *space dwords. *done counts dwords of data over all passes; 1 = finished, 0 = call again with a new buffer. */
int mmu_fill(uint32_t **p, uint32_t *space, uint64_t va, uint64_t bytes, uint32_t pattern, uint32_t *done);
int mmu_copy(uint32_t **p, uint32_t *space, uint64_t to, uint64_t from, uint64_t bytes, uint32_t *done);
#endif
