/* A710 hardware layer for the WDDM miniport (HW_MINIPORT). One owner per boot; the KMDF driver uses shell.h over the same code.
 * Design: collect/2026-12-23-wddm-exec/DESIGN.md section 8. Polled: no interrupt is ever unmasked. */
#ifndef GARNET_HW_H
#define GARNET_HW_H
#include <stdint.h>

/* HW_LOST: no later call but hw_contain and hw_recover touches the GPU. HW_BUSY: not idle, nothing was changed. */
enum hw_result { HW_OK, HW_BUSY, HW_NOT_STARTED /* failed before the first write */, HW_LOST };
#define HW_SLOTS 64u               /* 0 = park root: driver window only */
#define HW_USER_VA_END 0x80000000u /* L1 entries 0 and 1. The driver window is entry 3: VidMm allocates from 0 up, with 31-bit VA it cannot reach it */

struct hw_info {
   volatile uint32_t *ring; /* GG_RING_DWORDS */
   uint64_t marker_iova;
   uint32_t stage, wptr;
   int wrote_hw;
   volatile const uint64_t *stamps; /* GPU memory at marker_iova + 16: always-on counter before and after a job; NULL = none */
#ifdef GW_DISPLAY
   struct hw_job {
      uint64_t started;
      const struct gg_ib *ibs; /* FIFO head, pinned through recovery */
      uint32_t count, fence, slot, token, looked;
   } job;
#endif
};

/* PASSIVE, before anything is taken from Windows. Reads only. HW_OK = nobody started the GPU in this boot: hw_start. HW_BUSY = an
 * earlier image parked it and it is intact: hw_resume. Anything else: hands off. */
enum hw_result hw_fresh(void);
/* PASSIVE, instead of hw_start, about 0.4 s: resets the parked GPU and takes it over. HW_LOST = nobody can use it until a restart. */
enum hw_result hw_resume(struct hw_info *out);
/* PASSIVE, once per boot, about 2 s. stopping() is polled between stages. */
enum hw_result hw_start(struct hw_info *out, int (*stopping)(void));

/* Memory only; the caller serializes per slot. slot 1.., index 0..1; table_pa 0 = invalid. 0 = refused, nothing written. */
int hw_root_entry(uint32_t slot, uint32_t index, uint64_t table_pa);
/* Clean table writes to memory, then barrier. */
void hw_tables_written(const void *va, uint32_t bytes);

/* Executor thread only, PASSIVE. Idle check, TTBR0 switch, full TLB flush; a flush timeout is HW_LOST. */
enum hw_result hw_install(uint32_t slot);
#ifdef GW_DISPLAY
uint64_t hw_now(void); /* 100 ns */
void hw_early(struct hw_info *c);
#define HW_COLOUR 0xca000000u
void hw_colour(const void *code, uint32_t size, const void *data);
#define HW_COPY_SRC 0xc1200000u
#define HW_COPY_DST 0xc5200000u
/* Where a frame copy may write: the UEFI picture; flip-swap: also the two buffers behind it. */
#ifdef GW_RAM_SCAN
extern uint64_t hw_fb_ram; /* ordinary RAM in place of the last one; 0: none (flip_swap.h) */
#define HW_FB_BAD(pa) ((pa) != 0xb8000000 && (pa) != 0xb8ca0000 && (pa) != 0xb99e0000 && (!hw_fb_ram || (pa) != hw_fb_ram))
#elif defined(GW_FLIP_SWAP)
#define HW_FB_BAD(pa) ((pa) != 0xb8000000 && (pa) != 0xb8ca0000 && (pa) != 0xb99e0000)
#else
#define HW_FB_BAD(pa) ((pa) != 0xb8000000)
#endif
/* Only between jobs. Slot 0 alone, until unmap + sync. */
int hw_copy_map(const uint64_t *pfn, uint32_t count, uint64_t fb, uint32_t bytes);
int hw_copy_unmap(void);
void hw_copy_end(void); /* after releasing aperture pages; may persist a recovery trace */
#endif
static inline enum hw_result hw_park(void) { return hw_install(0); }
/* Executor only. Barrier, then the doorbell. HW_LOST = not published. */
enum hw_result hw_publish(uint32_t wptr);
/* Memory read. A hint, never proof of completion. */
uint32_t hw_marker(void);
/* PASSIVE. HW_BUSY while not idle; HW_OK = idle and every gate clean. A client access to an unmapped page of its own range is ended by the
 * SMMU, counted here and cleared, as KGSL and msm do: the job goes on with wrong data. Any other fault is HW_LOST. */
struct hw_fault { uint32_t count, fsr, va, fsynr, block /* FSYNR1[7:0]: 0 CP, 3 UCHE, 4 CCU, 6 flag cache */, uche; }; /* the last one */
extern struct hw_fault hw_fault;
enum hw_result hw_gate(void);

#ifdef GW_DDR_VOTE
/* Executor only, between jobs. Level 2 to 4: that bandwidth index at 345 MHz. 5: 500 MHz, bandwidth 4. HW_295, HW_345: that clock at bandwidth 2, measured. Anything else is 2. HW_BUSY: nothing sent. HW_LOST: the level may be above the normal one;
 * then only hw_stop ends it.
 * hw_recover and hw_retire go back to 2 themselves. hw_contain ends in hw_stop if it cannot take the pages out of reach. */
enum { HW_295 = 295, HW_345 = 345 };
enum { HW_DDR_ACK, HW_DDR_REFUSED /* nothing sent */, HW_DDR_FAILED };
extern struct hw_ddr { uint32_t n /* tries */, asked, set /* 0 = unknown */, result, line; } hw_ddr;
enum hw_result hw_ddr_vote(uint32_t index);
/* Above the normal level, or unknown: it has to end. 295 and 345 MHz with the normal bus may stay for ever, so a vote between them that fails costs nothing but the next votes. */
static inline int hw_ddr_high(void) { return hw_ddr.set != 2 && hw_ddr.set != HW_295 && hw_ddr.set != HW_345; }
extern int hw_meter; /* measure the clock of jobs: costs some register reads for each */
/* MHz measured while jobs ran above level 2, since the last vote. Written by the executor. */
extern struct hw_clock { uint32_t samples, low, high, last; } hw_clock;
/* PASSIVE, by the owner of the hardware (executor, or with it stopped or acknowledged), after hw_contain. Under 0.1 s. Takes the power from the GPU
 * without the GMU. 1 = proven off, and no DMA is left. 0 = only a restart ends it; if hw_contain had failed too, it stops Windows (0xe0475702). Either way the GPU is LOST until a restart. test: every step on disk. */
int hw_stop(int test);
/* Test, PASSIVE, with the executor stopped: a job of the driver that never ends, from the park root. 1 = it runs and the GPU is busy. hw_contain and hw_stop must follow. */
int hw_hang(struct hw_info *c);
void hw_save(void); /* PASSIVE, any thread but the executor: writes the trace that the owner of the GPU did not wait for */
enum { HW_STOP_OFF = 1, HW_STOP_UNPROVEN };
enum { HW_STOP_CX = 1, HW_STOP_HELD = 2, HW_STOP_WAS_ON = 4, HW_STOP_CLOCKED = 8, HW_STOP_GX_HALT = 16, HW_STOP_CX_HALT = 32, HW_STOP_STAYED = 64 };
extern struct hw_stopped { uint32_t result /* 0 = never asked */, step, was, gdsc[2] /* GPUCC 05c before and after */, busy /* RBBM_STATUS before */; } hw_stopped;
#endif

/* Executor only, after hw_install. Copies memory of the installed client; 0 = not mapped. */
int hw_peek(uint32_t va, void *to, uint32_t bytes);

/* Memory only, any state of the GPU: {trace bytes, sample bytes}, the trace, then the look at a job after 1 s (hw_early; may belong to an older job:
 * hw_job.looked). Returns the bytes written. */
uint32_t hw_dump(void *to, uint32_t bytes);

/* PASSIVE, with the executor stopped; about 0.4 s. Resets the GPU, hung or LOST, and drops its job. HW_OK = idle, clean, parked, ring empty: wptr and
 * marker start again. HW_LOST = no recovery. */
enum hw_result hw_recover(struct hw_info *c);

/* PASSIVE, on the executor thread or with it stopped. Best effort: park root and TLB flush under a hung GPU. Always ends LOST, never proof of recovery. */
void hw_contain(void);
/* PASSIVE, with the executor stopped: the end of this image's use of the GPU. Waits up to 0.5 s for the last job, else resets the GPU; takes every client page out of
 * reach, checks it and leaves a mark for the next image; if any of it fails, hw_contain and no mark. */
void hw_retire(struct hw_info *c);
/* The last call, after hw_retire or a failed start: unmaps everything. */
void hw_release(void);
/* 1 = leaving D0 loses nothing (no hardware behind it). */
extern const int hw_keeps_state;
#endif
