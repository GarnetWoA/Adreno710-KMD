/* A710 hardware layer: GMU cold boot, HFI, GX, CB4, CP, zap, secure exit. All MMIO and SCM of the driver is here.
 * Order and values: garnet-gmuboot v10 + garnet-scm as driven by compute-run.py (7 PASS boots). Design: DESIGN.md sections 1, 4-6.
 * No rollback: any failure after the first write is LOST until reboot. No IRQ, no RPMh TCS, no secure registers. */
#include "shell.h"
#include "hw.h"
#include <bcrypt.h>
#include "keep_log.h"
#include "a710_tables.h"

#define PG 0x1000u

/* GR0/GR1 are emulated by Gunyah: never NOCACHE. Context banks only with the SMMU vote held. */
enum { GCCVOTE, GCC, GPUCC, SMMUV, GR0, GR1, CB3, CB4, ITCM, DTCM, CACHECFG, CM3, AO, CXMISC, GPU, MAPS };
static const struct { uint32_t pa, size, prot; } maps[MAPS] = {
   [GCCVOTE] = {0x0162000, PG, PAGE_READWRITE | PAGE_NOCACHE},
   [GCC] = {0x0181000, PG, PAGE_READONLY},
   [GPUCC] = {0x3d99000, PG, PAGE_READWRITE | PAGE_NOCACHE},
   [SMMUV] = {0x3d97000, PG, PAGE_READWRITE | PAGE_NOCACHE},
   [GR0] = {0x3da0000, PG, PAGE_READWRITE},
   [GR1] = {0x3da1000, PG, PAGE_READWRITE},
   [CB3] = {0x3dc3000, PG, PAGE_READWRITE | PAGE_NOCACHE},
   [CB4] = {0x3dc4000, PG, PAGE_READWRITE | PAGE_NOCACHE},
   [ITCM] = {0x3d6d000, PG, PAGE_READWRITE},
   [DTCM] = {0x3d74000, PG, PAGE_READWRITE},
   [CACHECFG] = {0x3d7d000, PG, PAGE_READWRITE},
   [CM3] = {0x3d7e000, PG, PAGE_READWRITE},
   [AO] = {0x3d8e000, PG, PAGE_READWRITE},
   [CXMISC] = {0x3d9e000, PG, PAGE_READWRITE},
   [GPU] = {0x3d00000, 0x40000, PAGE_READWRITE | PAGE_NOCACHE},
};
static volatile uint8_t *m[MAPS];

enum stage { S_NONE, S_FIRMWARE, S_PREFLIGHT, S_CLOCKS, S_GMU_SMMU, S_GMU_LOAD, S_GMU_RUN, S_HFI, S_GX, S_GPU_SMMU, S_GPU_REGS, S_ME_INIT,
             S_CP_TEST, S_ZAP, S_SECURE_EXIT, S_PROBE };

/* First failure and the last gate values. Survives a crash in the registry: HKLM\SOFTWARE\GarnetGpu\Trace. */
#define GATES 18
static struct { uint32_t entered, line, got, want, gate[GATES]; uint64_t scm[3][4]; uint32_t probe[9];
#ifdef GG_RESET
#define SNAPS 21
   uint32_t reset_op, reset_step, resets, snap[3][SNAPS]; /* before, right after the reset, at the end */
   uint32_t sqe_halt; /* 0x2020 after the halt request */
   uint32_t cp[7]; /* with snap[0]: IB1 base low, high, dwords left; the same of IB2; RBBM_STATUS3 */
   uint32_t first[SNAPS + 7]; /* snap[0] and cp of the first reset of the boot */
#endif
   uint32_t second; /* start with the GPU already running: 1 = the parked state of an earlier image is intact, 2 = it is not (see line) */
   uint32_t hwcg[3]; /* RBBM_CLOCK_CNTL before and after clock_gating(), registers that read back another value */
#ifdef GW_IFPC_A
   uint32_t takes, drops, adopts, state, clocks, entries, baseline;
#endif
#line 47
} trace;

#ifdef GW_DISPLAY
static int copying, trace_deferred;
#endif
#ifdef HW_MINIPORT
static volatile int up, lost, retired;
#endif
#if defined(HW_MINIPORT) && defined(GG_RESET)
/* What the CP was doing in the last hang: its state and the end of both IBs, as far as they were fetched. */
#define HANG_WORDS 1024u
struct hang_sample {
   uint32_t sqe[64];
   struct { uint32_t va, dwords, from, words[HANG_WORDS]; } ib[2];
   uint32_t ms, rptr, wptr, left[2], copied[2], status[4], avail[4], thresholds, count, roq[4096];
};
static struct hang {
   uint32_t version, fence, slot, token, count;
   struct { uint32_t lo, hi, dwords; } ib[GG_MAX_IBS];
   struct hang_sample early, late;
} hang;
C_ASSERT(sizeof(hang) == (5 + 256 * 3 + 2 * (2118 + 17 + 4096)) * 4);
static int hang_unsaved, hang_saved;
#ifdef GW_DDR_VOTE
/* The logger saves a copy, taken whole: another hang may be recorded while it waits for the disk. */
static struct hang hang_out;
static volatile uint32_t hang_seq; /* odd: being written */
static volatile LONG saving;
#define HANG_WRITE() (KeMemoryBarrier(), hang_seq++, KeMemoryBarrier())
static int hang_take(void)
{
   uint32_t seq = hang_seq;
   KeMemoryBarrier();
   if (!(seq & 1)) {
      hang_unsaved = 0; /* before the copy: the next hang sets it again */
      KeMemoryBarrier();
      RtlCopyMemory(&hang_out, &hang, sizeof(hang));
      KeMemoryBarrier();
      if (hang_seq == seq)
         return 1;
      hang_unsaved = 1;
   }
   trace_deferred = 1;
   return 0;
}
#endif
#endif

#ifdef GW_DDR_VOTE
/* From the end of the start on nobody who owns the GPU waits for the disk: the logger saves (hw_save). */
static int live;
static void persist_now(void);
static void persist(void)
{
   if (live)
      trace_deferred = 1;
   else
      persist_now();
}
void hw_save(void)
{
   if (InterlockedExchange(&saving, 1)) /* the logger and a failed reset: one is enough */
      return;
   if (trace_deferred) {
      trace_deferred = 0;
      persist_now();
   }
   InterlockedExchange(&saving, 0);
}
static void persist_now(void)
#else
static void persist(void)
#endif
{
#ifdef GW_DISPLAY
   if (copying) { /* registry I/O can page: never under the aperture mutex */
      trace_deferred = 1;
      return;
   }
#endif
   DECLARE_CONST_UNICODE_STRING(path, L"\\Registry\\Machine\\SOFTWARE\\GarnetGpu");
   DECLARE_CONST_UNICODE_STRING(name, L"Trace");
   OBJECT_ATTRIBUTES oa;
   HANDLE key;

   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   if (!NT_SUCCESS(ZwCreateKey(&key, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL)))
      return;
   DECLARE_CONST_UNICODE_STRING(prev, L"TracePrev");
   keep_previous(key, &name, &prev, GG_TAG);
   ZwSetValueKey(key, (PUNICODE_STRING)&name, 0, REG_BINARY, &trace, sizeof(trace));
#if defined(HW_MINIPORT) && defined(GG_RESET)
#ifdef GW_DDR_VOTE
#define hang hang_out
   if (hang_unsaved && hang_take()) {
#else
   if (hang_unsaved) {
#endif
      DECLARE_CONST_UNICODE_STRING(first, L"HangFirst");
      DECLARE_CONST_UNICODE_STRING(last, L"HangLast");
      if (!hang_saved)
         ZwSetValueKey(key, (PUNICODE_STRING)&first, 0, REG_BINARY, &hang, sizeof(hang));
      ZwSetValueKey(key, (PUNICODE_STRING)&last, 0, REG_BINARY, &hang, sizeof(hang));
#ifdef GW_DDR_VOTE
#undef hang
#else
      hang_unsaved = 0;
#endif
      hang_saved = 1;
   }
#endif
   ZwFlushKey(key);
   ZwClose(key);
}

static uint32_t rd(int map, uint32_t off) { return READ_REGISTER_ULONG((volatile ULONG *)(m[map] + off)); }
static void wr(int map, uint32_t off, uint32_t v)
{
   if (map == GPU && off >= 0x3d000)
      return; /* secure block: a TRUST_CNTL write is a bugcheck 0x124 */
   WRITE_REGISTER_ULONG((volatile ULONG *)(m[map] + off), v);
}
static void barrier(void *ctx) { UNREFERENCED_PARAMETER(ctx); __dsb(_ARM64_BARRIER_SY); }

static int check(uint32_t line, uint32_t got, uint32_t want)
{
   if (got == want)
      return 1;
   if (!trace.line) {
      trace.line = line;
      trace.got = got;
      trace.want = want;
   }
   return 0;
}
#define NEED(got, want) do { if (!check(__LINE__, got, want)) return 0; } while (0)
#define NEED_WR(map, off, v) do { wr(map, off, v); NEED(rd(map, off), v); } while (0)

static void sleep_ms(void)
{
   LARGE_INTEGER t = { .QuadPart = -10000 };
   KeDelayExecutionThread(KernelMode, FALSE, &t);
}
#ifdef GW_DDR_VOTE
/* One end for all waits of hw_recover: the reset gives the executor 2 s in all. One wait of its own could take 31 s with a 15.6 ms clock tick. */
static uint64_t recover_until;
#define LATE() (recover_until && KeQueryInterruptTime() >= recover_until)
#else
#define LATE() 0
#endif
/* Last value read, so the caller can check and report it. */
static uint32_t poll(int map, uint32_t off, uint32_t mask, uint32_t want, uint32_t ms)
{
   uint32_t v;
   for (uint32_t i = 0; ((v = rd(map, off) & mask) != want) && i < ms && !LATE(); i++)
      sleep_ms();
   return v;
}

/* Does Windows use any of it? 1 also when the question fails. */
static int windows_has(uint64_t pa, uint64_t size)
{
   PPHYSICAL_MEMORY_RANGE ram = MmGetPhysicalMemoryRanges();
   int has = !ram;
   for (uint32_t i = 0; ram && (ram[i].BaseAddress.QuadPart || ram[i].NumberOfBytes.QuadPart); i++)
      has |= ram[i].BaseAddress.QuadPart < (LONGLONG)(pa + size) && ram[i].BaseAddress.QuadPart + ram[i].NumberOfBytes.QuadPart > (LONGLONG)pa;
   if (ram)
      ExFreePool(ram);
   return has;
}

/* Memory the GMU and the GPU keep using after this image is unloaded. The WDDM driver puts it in RAM the UEFI hides from Windows ("Kernel",
 * 0xa8000000 + 256 MB, reserved in every image; Android uses it as plain RAM), so the next image of the same boot finds it. */
enum { K_GMU = 1, K_CTX = 0x80, K_META = 0x1ff, K_PAGES = 0x200 }; /* page 0: struct keep */
#ifdef HW_MINIPORT
#define KEEP_PA 0xb7000000ull
#define KEEP_MAGIC 0x31504b47u /* GKP1: raise it with any change of layout or table contents */
#ifdef GW_IFPC_A
#undef KEEP_MAGIC
#define KEEP_MAGIC 0x41504b47u
struct keep { uint32_t magic, sum, probe[9], perf; };
#else
struct keep { uint32_t magic, sum, probe[9]; };
#endif /* magic 0 = not parked. Written last, only by hw_retire */
#line 160
static uint8_t *keep_mem;
static int map_keep(void)
{
   PHYSICAL_ADDRESS pa = { .QuadPart = KEEP_PA };
   NEED(windows_has(KEEP_PA, K_PAGES * PG), 0);
   if (!keep_mem)
      keep_mem = MmMapIoSpaceEx(pa, K_PAGES * PG, PAGE_READWRITE | PAGE_WRITECOMBINE); /* normal memory, not cached */
   NEED(keep_mem != NULL, 1);
   return 1;
}
static uint32_t pages_zeroed(uint32_t at, uint32_t pages, uint8_t **va, uint64_t *pa)
{
   *va = keep_mem + at * PG;
   *pa = KEEP_PA + at * PG;
#ifndef GG_HOST_TEST
   for (uint32_t i = 0; i < pages * PG; i += 64) /* no old cached line of the firmware may come out later */
      __asm__ volatile("dc civac, %0" : : "r"(*va + i) : "memory");
   __dsb(_ARM64_BARRIER_SY);
#endif
   RtlZeroMemory(*va, pages * PG);
   return 1;
}
#else
static uint32_t pages_zeroed(uint32_t at, uint32_t pages, uint8_t **va, uint64_t *pa)
{
   UNREFERENCED_PARAMETER(at);
   PHYSICAL_ADDRESS lo = {0}, hi = { .QuadPart = (1ll << 40) - 1 }, none = {0};

   *va = MmAllocateContiguousMemorySpecifyCache(pages * PG, lo, hi, none, MmNonCached);
   if (!*va)
      return 0;
   RtlZeroMemory(*va, pages * PG);
   *pa = MmGetPhysicalAddress(*va).QuadPart;
   return 1;
}
#endif

/* ---- firmware file ---- */

static struct fw *load_firmware(void)
{
   DECLARE_CONST_UNICODE_STRING(path, L"\\SystemRoot\\System32\\drivers\\garnetgpu.fw");
   OBJECT_ATTRIBUTES oa;
   IO_STATUS_BLOCK io;
   HANDLE file;
   uint8_t sha[32];
   struct fw *fw = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*fw), GG_TAG);

   if (!fw)
      return NULL;
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   NTSTATUS s = ZwCreateFile(&file, GENERIC_READ | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN,
                             FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
   if (NT_SUCCESS(s)) {
      s = ZwReadFile(file, NULL, NULL, NULL, &io, fw, sizeof(*fw), NULL, NULL);
      ZwClose(file);
      if (NT_SUCCESS(s) && io.Information == sizeof(*fw))
         s = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)fw, sizeof(*fw), sha, sizeof(sha));
      else
         s = STATUS_END_OF_FILE;
      if (NT_SUCCESS(s) && RtlCompareMemory(sha, fw_sha256, 32) == 32)
         return fw;
   }
   ExFreePoolWithTag(fw, GG_TAG);
   return NULL;
}

/* ---- preflight and clocks ---- */

static int map_all(void)
{
   for (int i = 0; i < MAPS; i++) {
      PHYSICAL_ADDRESS pa = { .QuadPart = maps[i].pa };
      if (!m[i])
         m[i] = MmMapIoSpaceEx(pa, maps[i].size, maps[i].prot);
      NEED(m[i] != NULL, 1);
   }
   return 1;
}

/* Reads only. The order matters: each block is readable only if the previous gate is open. */
static int preflight(void)
{
   NEED(rd(GCC, 0x004) & 0x80000001, 1);
   NEED(rd(GPUCC, 0x108) & 0x80000001, 0x80000000);
   NEED(rd(GPUCC, 0x13c) & 0x80000001, 1);
   NEED(rd(GPUCC, 0x11c) & 0x80000000, 0);
   NEED(rd(CM3, 0x000), 1); /* GMU held in reset and never started: one START per boot */
   NEED(rd(CM3, 0x070), 0);
   NEED(rd(CXMISC, 0x0e4), 0);
   NEED(rd(SMMUV, 0), 0x80000000);
   NEED(rd(GPUCC, 0x318), 0);
   NEED(rd(GPUCC, 0x31c), 0);
   NEED(rd(GPUCC, 0x3ec), 0);
   NEED(rd(GPUCC, 0x3f0), 0);
   NEED(rd(GCCVOTE, 0) & 1u << 16, 0);
   return 1;
}

static int set_clock(uint32_t cmd, uint32_t cfg, uint32_t v)
{
   wr(GPUCC, cfg, v);
   wr(GPUCC, cmd, rd(GPUCC, cmd) | 1);
   NEED(poll(GPUCC, cmd, 1, 0, 20), 0);
   return 1;
}

static int clocks(void)
{
   wr(GCCVOTE, 0, rd(GCCVOTE, 0) | 1u << 16);
   KeStallExecutionProcessor(10);
   if (!set_clock(0x318, 0x31c, 0x602) || !set_clock(0x3ec, 0x3f0, 0x603)) /* GMU 200 MHz, hub 150 MHz */
      return 0;
   NEED(rd(GPUCC, 0x13c) & 0x80000001, 1);
   wr(SMMUV, 0, rd(SMMUV, 0) | 1);
   NEED(poll(SMMUV, 0, 0x80000001, 1, 20), 1);
   return 1;
}

/* ---- SMMU ---- */

static int tlb_flush(int cb)
{
   uint32_t i;
   barrier(NULL);
   wr(cb, 0x618, 0);
   wr(cb, 0x7f0, 0);
   for (i = 0; i < 1000 && rd(cb, 0x7f4) & 1; i++)
      KeStallExecutionProcessor(2);
   return i < 1000;
}

/* Stream slot n (SMR/S2CR) to context bank cb = 3 + n. A bank is freed with SCTLR 0, never CBAR 0. */
static int bank_on(int cb, uint32_t n, uint32_t smr, uint64_t l1, uint32_t sctlr)
{
   uint32_t bank = 3 + n, cbar = rd(GR1, bank * 4);

   NEED(rd(GR0, 0x800 + n * 4), 0);
   NEED(rd(GR0, 0xc00 + n * 4), 0x20000);
   NEED(rd(cb, 0) & 1, 0);
   NEED(rd(GR1, 0x800 + bank * 4) & 1, 0);
   if (cbar != 0x10000) {
      NEED(cbar, 0);
      NEED_WR(GR1, bank * 4, 0x10000);
   }
   NEED_WR(cb, 0x30, 0x80800000);
   NEED_WR(cb, 0x38, 0xff44); /* MAIR0: 0 = Normal NC, 1 = write-back, snoops the CPU caches (dma-coherent in the vendor DT) */
   NEED_WR(cb, 0x20, (uint32_t)l1);
   NEED_WR(cb, 0x24, (uint32_t)(l1 >> 32) & 0xff);
   NEED_WR(cb, 0x34, 0);
   NEED(tlb_flush(cb), 1);
   wr(cb, 0, sctlr);
   NEED(rd(cb, 0) & 1, 1);
   NEED_WR(GR0, 0xc00 + n * 4, bank);
   NEED_WR(GR0, 0x800 + n * 4, smr);
   return 1;
}

/* ---- GMU ---- */

/* l3: table page. Backing follows the 6 table pages, in this order. */
static const struct { uint32_t iova, pages, l3; } gmu_ranges[] = {
   {0x00004000, 14, 3}, {0x00100000, 9, 3}, {0x00200000, 19, 4}, {0x00300000, 7, 4}, {0x60000000, 10, 5},
};
#define GMU_PAGES 65u
#define HFI_IOVA 0x60006000u
#define LOG_IOVA 0x60002000u
static volatile uint32_t *hfi_mem; /* queue table, then the queues */

static int gmu_smmu(const struct fw *fw)
{
   uint8_t *va;
   uint64_t pa;
   uint32_t next = 6;

   NEED(pages_zeroed(K_GMU, GMU_PAGES, &va, &pa), 1);
   volatile uint64_t *t = (volatile uint64_t *)va; /* 512 entries per page */
   t[0] = (pa + 1 * PG) | 3;
   t[1] = (pa + 2 * PG) | 3;
   t[512 + 0] = (pa + 3 * PG) | 3;
   t[512 + 1] = (pa + 4 * PG) | 3;
   t[1024 + 0x100] = (pa + 5 * PG) | 3;
   for (uint32_t r = 0; r < ARRAYSIZE(gmu_ranges); r++) {
      if (gmu_ranges[r].iova == 0x4000)
         RtlCopyMemory(va + next * PG, fw->cache, sizeof(fw->cache));
      if (gmu_ranges[r].iova == 0x60000000)
         hfi_mem = (volatile uint32_t *)(va + (next + 6) * PG);
      for (uint32_t k = 0; k < gmu_ranges[r].pages; k++, next++)
         t[gmu_ranges[r].l3 * 512 + (gmu_ranges[r].iova >> 12 & 511) + k] = (pa + (uint64_t)next * PG) | GG_PTE_ATTR;
   }
   NEED(next, GMU_PAGES);

   /* KGSL queue table: 3 active queues (commands, messages, debug) of 1024 dwords */
   static const uint32_t head[] = {0, 210, 6, 12, 3, 3}, type[] = {0x0a00, 0x0a01, 0x2802};
   for (int i = 0; i < 6; i++)
      hfi_mem[i] = head[i];
   for (uint32_t i = 0; i < 3; i++) {
      volatile uint32_t *q = hfi_mem + 6 + i * 12;
      q[0] = 1;
      q[1] = HFI_IOVA + 0x350 + i * 0x1000;
      q[2] = type[i];
      q[3] = 0x400;
   }
   return bank_on(CB3, 0, 0x84000005, pa, 7); /* SID 5 */
}

static int gmu_load(const struct fw *fw)
{
   static const uint32_t version[] = {0x40000007, 0xffffffff, 0x40000007, 0, 0x20010000};
   uint32_t i;

   for (i = 0; i < ARRAYSIZE(fw->itcm); i++)
      wr(ITCM, i * 4, fw->itcm[i]);
   for (i = 0; i < ARRAYSIZE(fw->dtcm0); i++)
      wr(DTCM, 0xf98 + i * 4, fw->dtcm0[i]);
   for (i = 0; i < ARRAYSIZE(fw->dtcm1); i++)
      wr(DTCM, 0xfdc + i * 4, fw->dtcm1[i]);
   i = ARRAYSIZE(fw->itcm) - 1;
   NEED(rd(ITCM, 0), fw->itcm[0]);
   NEED(rd(ITCM, 4), fw->itcm[1]);
   NEED(rd(ITCM, i * 4), fw->itcm[i]);
   for (i = 0; i < ARRAYSIZE(version); i++)
      NEED(rd(DTCM, 0xfe0 + i * 4), version[i]);
   return 1;
}

static int gmu_run(void)
{
   static const struct { int map; uint32_t off, v; } pre[] = {
      {CM3, 0x3c4, 1}, {CM3, 0x3c0, 1}, {CXMISC, 0x0e4, 1}, {CM3, 0x070, 0}, {CM3, 0x004, 2}, {CM3, 0x614, HFI_IOVA}, {CM3, 0x610, 1},
      {AO, 0xc44, 0x80c808a0}, {CM3, 0x0b4, 0x4052}, {CM3, 0x738, 0}, {CM3, 0x73c, 0x07010000}, {CM3, 0x734, LOG_IOVA | 3},
      {CACHECFG, 0x03c, 1}, {CACHECFG, 0x000, 1}, {CACHECFG, 0x004, 1},
      {CM3, 0x644, ~0u}, {AO, 0xc10, ~0u}, {CM3, 0x64c, ~0u}, {AO, 0xc18, ~0u}, /* clear, then mask every GMU interrupt */
   };
   for (uint32_t i = 0; i < ARRAYSIZE(pre); i++)
      wr(pre[i].map, pre[i].off, pre[i].v);
   NEED(rd(CM3, 0x070), 0);
   NEED(rd(CM3, 0x000), 1);
   barrier(NULL);
   wr(CM3, 0x000, 0);
   NEED(poll(CM3, 0x070, 0x1ff, 0x100, 100), 0x100);
   NEED(rd(CM3, 0x648) & 0xe00, 0);
   return 1;
}

#ifdef GW_DDR_VOTE
/* Steps of 10 us, no sleep: one sleep_ms() may take 15.6 ms, and the reset path has 2 s in all. */
static uint32_t poll_us(int map, uint32_t off, uint32_t mask, uint32_t want, uint32_t us)
{
   uint32_t v;
   for (uint32_t i = 0; ((v = rd(map, off) & mask) != want) && i < us; i += 10)
      KeStallExecutionProcessor(10);
   return v;
}
static int hfi_fast; /* a vote at run time: 50 ms at most */
#define HFI_ACK (hfi_fast ? poll_us(CM3, 0x648, 1, 1, 50000) : poll(CM3, 0x648, 1, 1, 1000))
#else
#define HFI_ACK poll(CM3, 0x648, 1, 1, 1000)
#endif
#line 405
/* One message, one acknowledgement: {header, our header, 0}. */
static int hfi(const uint32_t *msg, uint32_t n)
{
   volatile uint32_t *cq = hfi_mem + 6, *mq = cq + 12, *cmd = hfi_mem + 0x350 / 4, *ack = cmd + 0x400;
   uint32_t w = cq[11], r = mq[10];

   NEED(cq[10], w); /* queue empty: the previous message was consumed */
   for (uint32_t i = 0; i < ((n + 3) & ~3u); i++, w = (w + 1) % 0x400)
      cmd[w] = i < n ? msg[i] : 0xfafafafa;
   barrier(NULL);
   cq[11] = w;
   barrier(NULL);
   wr(CM3, 0x650, 1);
   NEED(HFI_ACK, 1);
   wr(CM3, 0x644, 1);
   barrier(NULL);
   NEED(mq[11] != r && r < 0x400, 1);
   NEED(ack[r] >> 8 & 0xff, 3);
#ifdef GW_DDR_VOTE
   NEED(ack[r] >> 16 & 0xf, 1); /* HFI_MSG_ACK */
#endif
#line 423
   NEED(ack[(r + 1) % 0x400], msg[0]);
   NEED(ack[(r + 2) % 0x400], 0);
   mq[10] = (r + 4) % 0x400;
   NEED(mq[10], mq[11]); /* nothing unexpected behind it */
   NEED(rd(CB3, 0x58), 0x200);
   return 1;
}

static int gmu_config(void)
{
   static const uint32_t a[] = {0x0040020e, 0}, b[] = {0x0050041e, 1, 2, 0xff}, c[] = {0x0060041e, 1, 0xff, 2};
   return hfi(perf_table, ARRAYSIZE(perf_table)) && hfi(bw_table, ARRAYSIZE(bw_table)) && hfi(a, 2) && hfi(b, 4) && hfi(c, 4);
}

static int gx_on(void) { return rd(GPUCC, 0x05c) & 0x80000000 && !(rd(CM3, 0x340) & 3); }

/* The out-of-band request keeps GX up while the GMU starts; it stays up afterwards because IFPC is never enabled. */
#ifdef GW_IFPC_A
static int awake(void);
#endif
#line 440
static int gx_start(void)
{
   static const uint32_t start[] = {0x0070010a};

#ifdef GW_IFPC_A
   NEED(rd(CM3, 0x648) & 0x80000000, 0);
#endif
#line 444
   wr(CM3, 0x650, 0x40000000);
   NEED(poll(CM3, 0x648, 0x80000000, 0x80000000, 100), 0x80000000);
   wr(CM3, 0x644, 0x80000000);
#ifdef GW_IFPC_A
   NEED(rd(CM3, 0x648) & 0x80000000, 0);
#endif
#line 447
   if (!hfi(start, 1))
      return 0;
#ifdef GW_IFPC_A
   if (!awake()) return 0;
#else
#line 449
   wr(CM3, 0x650, 0x80000000);
#endif
#line 450
   NEED(gx_on(), 1);
   NEED(rd(CM3, 0x070), 0x100);
   NEED(rd(GPU, 0x840), 1);
   return 1;
}

/* ---- GPU address space ---- */

/* The WDDM miniport moves the driver window out of the range VidMm allocates from (DESIGN.md amendment A).
 * GG_E3: KMDF test build with that window and the client heap from VA 0, for tests E3a and E3b. */
#if defined(HW_MINIPORT) || defined(GG_E3)
#define WINDOW 0xc0000000u
#else
#define WINDOW 0u
#endif
/* M, TRE, AFE, CFRE. HUPCF (bit 8), miniport only: a client page fault is tolerated there, and without it the SMMU also drops every later
 * access of the job, end marker included. CFCFG (bit 7) stays 0: the faulting access ends, no stall. KGSL uses the same pair. */
#ifdef HW_MINIPORT
#define CB4_SCTLR 0x127u
#else
#define CB4_SCTLR 0x27u
#endif
#define SQE_IOVA (WINDOW + 0x01000000u)
#define SCRATCH_IOVA (WINDOW + 0x01010000u) /* RPTR shadow at 0 */
#define RING_IOVA (WINDOW + 0x01020000u)
#define FENCE_AT 0x200u
#define SECURE_AT 0x300u
#define TEST_AT 0xf00u
enum { T_L1, T_L2, T_L3, T_CLIENT, P_SQE = T_CLIENT + 128, P_SCRATCH = P_SQE + 9, P_RING,
#ifdef GG_E3
       T_HEAP = P_RING + 8, CTX_PAGES, HEAP_AT = 0 /* own L2: the old window address must fault */
#else
       CTX_PAGES = P_RING + 8, T_HEAP = T_L2, HEAP_AT = 9
#endif
};
#ifdef GW_DDR_VOTE
#define HFI_PAGE (K_GMU + 61) /* where gmu_smmu() puts hfi_mem */
#endif
#line 485
static uint8_t *ctx_mem;
static uint64_t ctx_pa;
C_ASSERT(K_GMU + GMU_PAGES <= K_CTX && K_CTX + CTX_PAGES <= K_META);

/* A client IB runs unprivileged; CP_APRIV_CNTL 0x6f (gpu_regs) makes SQE fetch, ring fetch, ring packets and the RPTR shadow privileged.
 * Same permissions as KGSL. GG_PRIV: 0 = all open (old), 1 = SQE, 2 = and ring, 3 = and scratch. */
#ifndef GG_PRIV
#define GG_PRIV 3
#endif
#define PTE_SQE (GG_PRIV >= 1 ? 0x4c3ull : GG_PTE_ATTR)     /* read-only for everyone */
#define PTE_RING (GG_PRIV >= 2 ? 0x483ull : GG_PTE_ATTR)    /* privileged, read-only */
#define PTE_SCRATCH (GG_PRIV >= 3 ? 0x403ull : GG_PTE_ATTR) /* privileged, read and write */

static volatile uint32_t *scratch(uint32_t off) { return (volatile uint32_t *)(ctx_mem + P_SCRATCH * PG + off); }

static int gpu_smmu(struct hw_info *c, const struct fw *fw)
{
   uint64_t pa;
   uint32_t i;

   NEED(pages_zeroed(K_CTX, CTX_PAGES, &ctx_mem, &pa), 1);
   ctx_pa = pa;
   volatile uint64_t *t = (volatile uint64_t *)ctx_mem;
#ifdef HW_MINIPORT
   for (i = 0; i < HW_SLOTS; i++) /* every root can fetch the ring, also before its first user table */
      t[i * 8 + (WINDOW >> 30)] = (pa + T_L2 * PG) | 3;
#else
   t[T_L1 * 512 + (WINDOW >> 30)] = (pa + T_L2 * PG) | 3;
   t[T_L1 * 512] = (pa + T_HEAP * PG) | 3;
#endif
   t[T_L2 * 512 + 8] = (pa + T_L3 * PG) | 3;
#ifdef GW_DISPLAY
   /* Reuse the unused KMDF heap tables. Only park links them; clients keep the ring L2 above. */
   volatile uint64_t *park = t + (T_CLIENT + 127) * 512;
   t[3] = (pa + (T_CLIENT + 127) * PG) | 3;
   park[8] = t[T_L2 * 512 + 8];
   park[80] = (pa + (T_CLIENT + 71) * PG) | 3; /* colour code and tables, slot 0 only */
   for (i = 0; i < 32 + 22; i++)
      park[HEAP_AT + i] = (pa + (uint64_t)(T_CLIENT + i) * PG) | 3;
#else
   for (i = 0; i < 128; i++) /* every client table is linked before SCTLR.M: no live table ever changes [F5] */
      t[T_HEAP * 512 + HEAP_AT + i] = (pa + (uint64_t)(T_CLIENT + i) * PG) | 3;
#endif
   volatile uint64_t *l3 = t + T_L3 * 512;
   for (i = 0; i < 9; i++)
      l3[i] = (pa + (uint64_t)(P_SQE + i) * PG) | PTE_SQE;
   l3[0x10] = (pa + (uint64_t)P_SCRATCH * PG) | PTE_SCRATCH;
   for (i = 0; i < 8; i++)
      l3[0x20 + i] = (pa + (uint64_t)(P_RING + i) * PG) | PTE_RING;
   RtlCopyMemory(ctx_mem + P_SQE * PG, fw->sqe, sizeof(fw->sqe));
   c->ring = (volatile uint32_t *)(ctx_mem + P_RING * PG);
   c->marker_iova = SCRATCH_IOVA + FENCE_AT;
#ifdef HW_MINIPORT
   c->stamps = (volatile const uint64_t *)scratch(FENCE_AT + 16);
#endif
   for (i = 0; i < GG_RING_DWORDS; i++)
      c->ring[i] = 0xaaaaaaaa;
   return bank_on(CB4, 1, 0x84000000, pa, CB4_SCTLR); /* SID 0 */
}
C_ASSERT(GG_VA_START == (uint64_t)HEAP_AT << 21 && GG_VA_SIZE == (uint64_t)128 << 21);
C_ASSERT(sizeof(((struct fw *)0)->sqe) <= 9 * PG && sizeof(((struct fw *)0)->cache) <= 14 * PG);

/* ---- health gate ---- */

#define ANY 0xffffffffu /* recorded only */
static const struct { int map; uint32_t off, want; } gates[] = {
   {CB3, 0x58, 0x200}, {CB3, 0x60, ANY}, {CB3, 0x64, ANY}, {CB3, 0x68, ANY}, /* FSR 0x200 = format field, no fault */
   {CB4, 0x58, 0x200}, {CB4, 0x60, ANY}, {CB4, 0x64, ANY}, {CB4, 0x68, ANY},
   {GR0, 0x48, 0},
   {GPU, 0x2084, 0}, {GPU, 0x208c, 0}, {GPU, 0x2090, 0}, {GPU, 0x0804, 0}, /* CP fault, CP interrupt, protect, RBBM interrupt */
   {GPU, 0x3f000, 0}, {GPU, 0x3f004, 0},                                   /* TSB_STATUS: dropped secure writes */
   {GPU, 0x0840, 1}, {GPU, 0x2018, ANY}, {GPU, 0x201c, ANY},               /* idle, RPTR, WPTR */
};
C_ASSERT(ARRAYSIZE(gates) == GATES); /* [12] = RBBM interrupt status */

static int gate(void)
{
   NEED(rd(SMMUV, 0) & 0x80000001, 1);
   NEED(gx_on(), 1);
   for (int i = 0; i < 2000; i++) { /* 20 ms: the marker may be visible before the CP is idle */
      if (rd(GPU, 0x2018) == rd(GPU, 0x201c) && rd(GPU, 0x840) == 1)
         break;
      KeStallExecutionProcessor(10);
   }
   for (int i = 0; i < GATES; i++)
      trace.gate[i] = rd(gates[i].map, gates[i].off);
#ifdef HW_MINIPORT
   trace.gate[12] &= ~(1u << 20); /* CACHE_CLEAN_TS: any client may raise it, and it is masked */
#endif
   NEED(trace.gate[GATES - 2], trace.gate[GATES - 1]);
   for (uint32_t i = 0; i < GATES; i++)
      if (gates[i].want != ANY && !check(__LINE__ * 100 + i, trace.gate[i], gates[i].want)) /* last two digits: gate index */
         return 0;
   return 1;
}

/* ---- command processor ---- */

/* Hardware clock gating: blocks without work stop their clock. Without it (all versions up to 0.0.69.0) they never rest.
 * Values: KGSL gen7_3_0_hwcg_regs and gen7_hwcg_set; 0x320 as in Linux a710_hwcg, which gates one block less. The switch is last.
 * A register that reads back another value is counted, not fatal: gating only saves power. */
static void clock_gating(void)
{
   static const uint32_t t[][2] = {
      {0x2c0, 0x02222222}, {0x2d0, 0x02022222}, {0x2f0, 0x0000f3cf}, {0x2e0, 0x00000080},
      {0x300, 0x22222220}, {0x310, 0x22222222}, {0x320, 0x22220222}, {0x330, 0x00222222},
      {0x380, 0x77777777}, {0x390, 0x77777777}, {0x3a0, 0x77777777}, {0x3b0, 0x00077777},
      {0x340, 0x11111111}, {0x350, 0x11111111}, {0x360, 0x11111111}, {0x370, 0x00011111},
      {0x42c, 0x22222222}, {0x440, 0x00000004}, {0x43c, 0x00000002}, {0x3c0, 0x22222222},
      {0x3d0, 0x01002222}, {0x3e0, 0x00002220}, {0x400, 0x44000f00}, {0x410, 0x25222022},
      {0x414, 0x00555555}, {0x418, 0x00000011}, {0x41c, 0x00440044}, {0x420, 0x04222222},
      {0xa18, 0x00000222}, {0x450, 0x02222223}, {0x444, 0x00002222}, {0x428, 0x00000000},
      {0x458, 0x04104004}, {0x44c, 0x00000000}, {0x424, 0x00004000}, {0x454, 0x00000200},
      {0x448, 0x00002222}, {0x46c, 0x00002222}, {0x470, 0x00000000}, {0x474, 0x00000000},
      {0x45c, 0x00000002}, {0x980, 0x00000223}, {0x14cc, 0x00000182}, {0x110, 0x00000000},
      {0x108, 0x00000000}, {0x460, 0x00000222}, {0x464, 0x00000111}, {0x468, 0x00000555},
      {0x2b8, 0x8aa8aa82},
   };
   trace.hwcg[0] = rd(GPU, 0x2b8);
   trace.hwcg[2] = 0;
   wr(AO, 0xc24, 0x00020000);
   wr(AO, 0xc28, 0x00010111);
   wr(AO, 0xc2c, 0x00005555);
   for (uint32_t i = 0; i < ARRAYSIZE(t); i++) {
      wr(GPU, t[i][0], t[i][1]);
      trace.hwcg[2] += rd(GPU, t[i][0]) != t[i][1];
   }
   trace.hwcg[1] = rd(GPU, 0x2b8);
}

/* again: after a reset. That puts 0x238a0 back to 0x4000 (OBSERVED 2026-12-24); the table writes it with bit 11. */
static int gpu_regs_on(int again)
{
   if (!again || rd(GPU, 0x238a0) != 0x4800)
      NEED(rd(GPU, 0x238a0), 0x4000);
   for (uint32_t i = 0; i < ARRAYSIZE(gpu_regs); i++) {
      uint32_t off = gpu_regs[i][0], base = off == 0x2010 || off == 0x2a60 || off == 0x2000 || off == 0x20c0 ? WINDOW : 0; /* RPTR shadow, its BV copy, ring, SQE */
      if (off == 0x2020)
         clock_gating(); /* before the SQE runs, as in KGSL */
      wr(GPU, off, base + gpu_regs[i][1]);
      uint32_t v = rd(GPU, off);
      if (!check(__LINE__ * 1000 + i, v, gpu_regs[i][2] == gpu_regs[i][1] ? base + gpu_regs[i][1] : gpu_regs[i][2])) /* last three digits: table index */
         return 0;
   }
   return 1;
}

static int ring_put(struct hw_info *c, const uint32_t *words, uint32_t n)
{
   for (uint32_t i = 0; i < n; i++)
      c->ring[c->wptr + i] = words[i];
   c->wptr += n;
   barrier(NULL);
   wr(GPU, 0x201c, c->wptr);
   if (!check(__LINE__, poll(GPU, 0x2018, ~0u, c->wptr, 2000), c->wptr)) {
      gate(); /* only to record FSR and FAR: they name the page a blocked CP access hit */
      return 0;
   }
   return gate();
}
static int memory_is(uint32_t off, uint32_t want)
{
   for (int i = 0; i < 100 && *scratch(off) != want && !LATE(); i++)
      sleep_ms();
   NEED(*scratch(off), want);
   return 1;
}

static int me_init(struct hw_info *c)
{
   static const uint32_t w[] = {0x70970001, 0x08000000, 0x70c80007, 0x84b, 3, 0x20000000, 2, 0, 0, 0};
   return ring_put(c, w, ARRAYSIZE(w));
}
static int cp_test(struct hw_info *c)
{
   static const uint32_t w[] = {0x703d8003, SCRATCH_IOVA + TEST_AT, 0, 0xcafe0001, 0x70100001, 0};
   return ring_put(c, w, ARRAYSIZE(w)) && memory_is(TEST_AT, 0xcafe0001);
}
/* CP_SET_SECURE_MODE(0), only valid after the zap shader. */
static int secure_exit(struct hw_info *c)
{
   static const uint32_t w[] = {0x70e60001, 0, 0x70460004, 0x08000031, SCRATCH_IOVA + SECURE_AT, 0, 0x5ec0};
   return ring_put(c, w, ARRAYSIZE(w)) && memory_is(SECURE_AT, 0x5ec0);
}

/* ---- zap shader through SCM PAS 13 ---- */

#define ZAP_PA 0x89e1a000ull
#define ZAP_SIZE 0x2000u

#ifdef GG_HOST_TEST
void smc(uint64_t a[8]);
#else
static __declspec(noinline) void smc(uint64_t a[8])
{
   register uint64_t r0 __asm__("x0") = a[0];
   register uint64_t r1 __asm__("x1") = a[1];
   register uint64_t r2 __asm__("x2") = a[2];
   register uint64_t r3 __asm__("x3") = a[3];
   register uint64_t r4 __asm__("x4") = a[4];
   register uint64_t r5 __asm__("x5") = a[5];
   register uint64_t r6 __asm__("x6") = a[6];
   register uint64_t r7 __asm__("x7") = a[7];
   __asm__ volatile("smc #0" : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7) :
                    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
   a[0] = r0; a[1] = r1; a[2] = r2; a[3] = r3; a[6] = r6;
}
#endif
/* Linux __scm_smc_do_quirk: x0 = 1 means interrupted; resume with the same arguments and the returned x6.
 * Linux __scm_smc_do: x0 = -12 means the secure world is busy with another caller and did nothing; the whole call again after 30 ms, 21 times. */
static int pas(int step, uint64_t fn, uint64_t info, uint64_t p1, uint64_t p2)
{
   uint64_t a[8] = {fn, info, 13, p1, p2}, *out = trace.scm[step];

   for (int n = 0, busy = 0; n < 2000; n++) { /* Linux has no limit. 64 were not enough at a busy Windows start (0.0.63.0, 2026-12-25) */
      smc(a);
      if ((int32_t)a[0] == -12 && busy++ < 21) {
         LARGE_INTEGER t = { .QuadPart = -300000 };
         KeDelayExecutionThread(KernelMode, FALSE, &t);
         a[0] = fn;
         a[6] = 0;
      } else if (a[0] != 1)
         break;
      else if (n >= 64)
         sleep_ms();
      a[1] = info; a[2] = 13; a[3] = p1; a[4] = p2; a[5] = 0; a[7] = 0;
   }
   for (int i = 0; i < 4; i++)
      out[i] = a[i];
   NEED((uint32_t)(a[0] | a[0] >> 32), 0);
   NEED((uint32_t)(a[1] | a[1] >> 32), 0);
   return 1;
}

/* The six checks of DESIGN.md section 6.4. Check 2 (no other PIL client) is in the runner.
 * shortcut: move check 2 here before the driver starts without the runner. */
static int zap(const struct fw *fw)
{
   PHYSICAL_ADDRESS pa = { .QuadPart = ZAP_PA }, lo = {0}, hi = { .QuadPart = 0xffffffff };
   NEED(windows_has(ZAP_PA, ZAP_SIZE), 0);

   volatile uint32_t *z = MmMapIoSpaceEx(pa, ZAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
   uint32_t *old = ExAllocatePool2(POOL_FLAG_PAGED, ZAP_SIZE, GG_TAG), i;
   NEED(z && old, 1);
   for (i = 0; i < ZAP_SIZE / 4; i++)
      old[i] = z[i];
   for (i = 0; i < 100; i++)
      sleep_ms();
   for (i = 0; i < ZAP_SIZE / 4; i++)
      NEED(z[i], old[i]); /* somebody else uses the carveout */
   ExFreePoolWithTag(old, GG_TAG);

   /* The metadata page is never freed: one page against knowing when the firmware is done with it. */
#ifdef HW_MINIPORT
   uint8_t *meta;
   uint64_t meta_pa;
   UNREFERENCED_PARAMETER(lo);
   UNREFERENCED_PARAMETER(hi);
   NEED(pages_zeroed(K_META, 1, &meta, &meta_pa), 1);
#else
   uint8_t *meta = MmAllocateContiguousMemorySpecifyCache(PG, lo, hi, lo, MmNonCached);
   NEED(meta != NULL, 1);
   uint64_t meta_pa = MmGetPhysicalAddress(meta).QuadPart;
#endif
   RtlCopyMemory(meta, fw->zap_meta, PG);
   barrier(NULL);
   if (!pas(0, 0x42000201, 0x82, meta_pa, 0) || !pas(1, 0x42000202, 3, ZAP_PA, PG))
      return 0;
   for (i = 0; i < ZAP_SIZE / 4; i++)
      z[i] = fw->zap_image[i];
   barrier(NULL);
   for (i = 0; i < ZAP_SIZE / 4; i++)
      NEED(z[i], fw->zap_image[i]);
   MmUnmapIoSpace((PVOID)z, ZAP_SIZE);
   return pas(2, 0x42000205, 1, 0, 0) && gate();
}

/* E1: read only and recorded, never checked. The GPU is up and idle, the SMMU vote is held. */
static void probe(void)
{
   static const struct { int map; uint32_t off; } regs[ARRAYSIZE(trace.probe)] = {
      {GPU, 0x0e0}, {GPU, 0x804},                                /* RBBM interrupt mask, status */
      {CB4, 0x30}, {CB4, 0x00}, {GR1, 0x800 + 4 * 4},            /* TCR, SCTLR, CBA2R(4) */
      {GPU, 0x382c}, {GPU, 0x3830}, {GPU, 0x3834}, {GPU, 0x3838}, /* UCHE_GMEM_RANGE min, max */
   };
   for (uint32_t i = 0; i < ARRAYSIZE(trace.probe); i++)
      trace.probe[i] = rd(regs[i].map, regs[i].off);
}

#ifdef GG_RESET
/* ---- reset of the GX logic, GMU alive: collect/2026-12-24-wddm-a710/RESET.md, B ----
 * Every step stops at the first surprise and leaves the hardware as it is: LOST until reboot.
 * The step number is on disk before the step, to name the one that stopped the phone. */
static void step(uint32_t n)
{
   trace.reset_step = n;
#ifndef HW_MINIPORT /* there the recovery thread waits for us: no disk between the steps */
   persist();
#endif
}
#ifdef HW_MINIPORT
static int root(uint32_t slot);
static int cb4_fault(int dropped);
#endif
static void snap(int n)
{
   static const struct { int map; uint32_t off; } regs[SNAPS] = {
      {GPUCC, 0x05c}, {CM3, 0x340}, {CM3, 0x070}, {CM3, 0x648}, {CB4, 0x58}, {CB4, 0x60}, {CB4, 0x68}, {CB4, 0x6c}, {CB3, 0x58},
      {GPU, 0x058}, {GPU, 0x05c}, {GPU, 0x804}, {GPU, 0x840}, {GPU, 0x2000}, {GPU, 0x2018}, {GPU, 0x201c}, {GPU, 0x2020}, {GPU, 0x20c0},
      {GPU, 0x2110}, {GPU, 0x238a0}, {GPU, 0x0e0},
   };
   for (uint32_t i = 0; i < SNAPS; i++)
      trace.snap[n][i] = rd(regs[i].map, regs[i].off);
}
static int gmu_well(void)
{
   NEED(rd(SMMUV, 0) & 0x80000001, 1);
   NEED(gx_on(), 1);
   NEED(rd(CM3, 0x070), 0x100);
   NEED(rd(CM3, 0x648) & 0xe00, 0);
   NEED(rd(CB3, 0x58), 0x200);
   return 1;
}
#ifdef GW_IFPC_A
static int pinned, pin_failed;
static int cx_live(void)
{
   NEED(rd(SMMUV, 0) & 0x80000001, 1);
   NEED(rd(CM3, 0x070), 0x100);
   NEED(rd(CM3, 0x648) & 0xe00, 0);
   NEED(rd(CB3, 0x58), 0x200);
   return 1;
}
static int awake(void)
{
   if (!cx_live()) return 0;
   NEED(poll(CM3, 0x3b0, ~0u, 0, 100), 0);
   NEED(poll(CM3, 0x340, 3, 0, 100), 0);
   NEED(poll(GPUCC, 0x05c, 0x80000000, 0x80000000, 100), 0x80000000);
   NEED(poll(AO, 0xc40, ~0u, 0, 100), 0);
   return gmu_well();
}
static int perf_take(void)
{
   if (pin_failed) return 0;
   if (pinned) return 1;
   pin_failed = 1;
   if (!cx_live()) return 0;
   NEED(rd(CM3, 0x648) & 0x40000000, 0);
   wr(CM3, 0x650, 0x10000000);
   NEED(poll(CM3, 0x648, 0x40000000, 0x40000000, 100), 0x40000000);
   wr(CM3, 0x644, 0x40000000);
   NEED(rd(CM3, 0x648) & 0x40000000, 0);
   if (!awake()) return 0;
   pin_failed = 0;
   pinned = 1;
   trace.takes++;
   return 1;
}
void hw_idle_drop(void)
{
   if (!pinned || pin_failed || lost || copying || retired) return;
   wr(CM3, 0x650, 0x20000000);
   pinned = 0;
   trace.drops++;
   trace.state = rd(CM3, 0x3b0);
   trace.clocks = rd(CM3, 0x340);
   trace.entries = rd(CM3, 0x130);
}
#endif
#line 808
/* No fault of any kind, busy or not. */
static int no_faults(void)
{
   for (uint32_t i = 0; i < GATES - 3; i++)
      if (gates[i].want != ANY && !check(__LINE__ * 100 + i, rd(gates[i].map, gates[i].off), gates[i].want))
         return 0;
   return 1;
}
/* KGSL oob_gpu: the GMU keeps GX up between the two. */
static int oob_take(void)
{
   NEED(rd(CM3, 0x648) & 0x80000000, 0);
   wr(CM3, 0x650, 0x40000000);
   NEED(poll(CM3, 0x648, 0x80000000, 0x80000000, 100), 0x80000000);
   wr(CM3, 0x644, 0x80000000);
   NEED(rd(CM3, 0x648) & 0x80000000, 0);
   return gmu_well();
}
static int oob_drop(void)
{
   wr(CM3, 0x650, 0x80000000);
#ifdef GW_IFPC_A
   return 1;
#else
#line 829
   for (int i = 0; i < 20; i++)
      sleep_ms(); /* time for the GMU to do something unexpected */
   return gmu_well();
#endif
#line 832
}
/* GX side of the bus interface. The CX side stays open: the GMU runs from memory. */
static int bus_halt(uint32_t on)
{
   if (on)
      NEED(rd(GPU, 0x05c) & 1, 0);
   wr(GPU, 0x058, on);
   NEED(poll(GPU, 0x05c, 1, on, 100), on);
   return 1;
}
static int reset_gx(struct hw_info *c)
{
   step(3);
   wr(GPU, 0x2020, 3); /* SQE halt: a request without an answer. Bit 1 reads back as 0 (OBSERVED 2026-12-24) */
   trace.sqe_halt = rd(GPU, 0x2020);
   if (!bus_halt(1))
      return 0; /* something is still under way: a reset now could hang the bus */
   step(4);
   wr(GPU, 0x10c, 1); /* write-only: reads deafbead (OBSERVED 2026-12-24) */
   barrier(NULL); /* no GPU register is read while the reset is held, as in KGSL */
   KeStallExecutionProcessor(200); /* at least 100 us */
   wr(GPU, 0x10c, 0);
   barrier(NULL);
   KeStallExecutionProcessor(100);
   step(5);
   if (!gmu_well())
      return 0;
   snap(1);
   NEED(rd(GPU, 0x201c), 0); /* proof that it was a reset: these were not 0 */
   NEED(rd(GPU, 0x2018), 0);
   NEED(rd(GPU, 0x2020) & 1, 0); /* the SQE does not run: nothing old can start when the bus opens */
#ifdef HW_MINIPORT
   /* The dropped job may have left a fault at any address; any other kind stops us. Its pages are out of reach before the bus opens. */
   if (!cb4_fault(1) || !no_faults() || !root(0))
      return 0;
#else
   if (!no_faults())
      return 0;
   NEED(tlb_flush(CB4), 1);
#endif
   if (!bus_halt(0))
      return 0;

   step(6);
   for (uint32_t i = 0; i < GG_RING_DWORDS; i++)
      c->ring[i] = 0xaaaaaaaa;
   c->wptr = 0;
   *scratch(0) = *scratch(4) = *scratch(FENCE_AT) = *scratch(SECURE_AT) = *scratch(TEST_AT) = 0;
   barrier(NULL);
   if (!gpu_regs_on(1))
      return 0;
   step(7);
   if (!me_init(c))
      return 0;
   step(8);
   if (!cp_test(c))
      return 0;
   step(9);
   if (!secure_exit(c))
      return 0;
   uint32_t cold[ARRAYSIZE(trace.probe)];
   for (uint32_t i = 0; i < ARRAYSIZE(cold); i++)
      cold[i] = trace.probe[i];
   probe();
   for (uint32_t i = 0; i < ARRAYSIZE(cold); i++)
      if (!check(__LINE__ * 100 + i, trace.probe[i], cold[i]))
         return 0;
   return 1; /* the zap shader stays loaded: KGSL does not load it again either */
}
#ifdef HW_MINIPORT
static int phys_read(uint64_t pa, void *to, uint32_t bytes)
{
   if (pa - KEEP_PA < K_PAGES * PG) { /* not RAM for Windows: MmCopyMemory refuses it */
      RtlCopyMemory(to, keep_mem + (pa - KEEP_PA), min(bytes, (uint32_t)(KEEP_PA + K_PAGES * PG - pa)));
      return 1;
   }
   MM_COPY_ADDRESS from = {.PhysicalAddress.QuadPart = (LONGLONG)pa};
   SIZE_T n;
   return NT_SUCCESS(MmCopyMemory(to, from, bytes, MM_COPY_MEMORY_PHYSICAL, &n)) && n == bytes;
}
/* Physical address of va in the tables of a root, 0 = not mapped. */
static uint64_t walk_to(uint64_t table, uint32_t va)
{
   for (int shift = 30; shift >= 12; shift -= 9) {
      uint64_t e;
      if (!phys_read(table + (va >> shift & 511) * 8, &e, 8) || (e & 3) != 3)
         return 0;
      table = e & 0xfffffff000ull;
   }
   return table + (va & 4095);
}
int hw_peek(uint32_t va, void *to, uint32_t bytes)
{
   if (!up || lost || !gmu_well())
      return 0;
   uint64_t root = rd(CB4, 0x20) | (uint64_t)rd(CB4, 0x24) << 32;
   for (uint32_t n; bytes; va += n, to = (char *)to + n, bytes -= n) {
      n = min(bytes, 4096 - (va & 4095));
      uint64_t pa = walk_to(root, va);
      if (!pa || !phys_read(pa, to, n))
         return 0;
   }
   return 1;
}
/* Read only. The job still owns its pages; if Windows gave up waiting, the words may be newer than the hang. */
static void hang_look(struct hang_sample *s, uint32_t ms)
{
   static const struct { uint32_t va, size, left; } at[2] = {{0x24a0, 0x250c, 0x24a8}, {0x24ac, 0x2510, 0x24b4}};
   RtlZeroMemory(s, sizeof(*s));
   s->ms = ms;
   s->rptr = rd(GPU, 0x2018);
   s->wptr = rd(GPU, 0x201c);
   /* Mesa a6xx.xml; msm adreno_gen7_0_0_snapshot.h: 928..93e, 942..94d (register indices). */
   for (uint32_t i = 0; i < 4; i++) {
      s->status[i] = rd(GPU, (0x939 + i) * 4);
      s->avail[i] = rd(GPU, (0x948 + i) * 4);
   }
   /* msm a7xx_get_cp_roq_size: SQE_UCODE_DBG only; direct THRESHOLDS_2 is inaccessible. */
   wr(GPU, 0x2440, 0x70d3);
   s->thresholds = rd(GPU, 0x2444);
   uint32_t count = 4 * (s->thresholds >> 20);
   if (count && count <= ARRAYSIZE(s->roq)) {
      s->count = count;
      wr(GPU, 0x2430, 0); /* a7xx_indexed_reglist: CP_ROQ_DBG, auto-increment */
      for (uint32_t i = 0; i < count; i++)
         s->roq[i] = rd(GPU, 0x2434);
   }
   wr(GPU, 0x2420, 0); /* CP_SQE_STAT_ADDR, counts up with every read of DATA; a debug window, as msm uses it */
   for (uint32_t i = 0; i < ARRAYSIZE(s->sqe); i++)
      s->sqe[i] = rd(GPU, 0x2424);
   for (uint32_t b = 0; b < 2; b++) {
      uint32_t va = rd(GPU, at[b].va), size = rd(GPU, at[b].size) & 0xfffff, left = rd(GPU, at[b].left) & 0xfffff;
      uint32_t stop = size - min(left, size), from = stop > HANG_WORDS / 2 ? stop - HANG_WORDS / 2 : 0;
      from = size > HANG_WORDS ? min(from, size - HANG_WORDS) : 0;
      s->left[b] = left;
      s->ib[b].va = va;
      s->ib[b].dwords = size;
      s->ib[b].from = from; /* the stop position is in the middle, or as near as the ends allow */
      for (uint32_t i = 0; i < HANG_WORDS && from + i < size;) {
         uint32_t p = va + (from + i) * 4, n = min(min(HANG_WORDS - i, size - from - i), (4096 - (p & 4095)) / 4);
         uint64_t pa = p & 3 || p < va ? 0 : walk_to(rd(CB4, 0x20) | (uint64_t)rd(CB4, 0x24) << 32, p);
         if (!n || !pa || !phys_read(pa, &s->ib[b].words[i], n * 4))
            break;
         i += n;
         s->copied[b] = i;
      }
   }
}
#ifdef GW_DISPLAY
uint64_t hw_now(void) { return KeQueryInterruptTime(); }
void hw_early(struct hw_info *c)
{
#ifdef GW_DDR_VOTE
   HANG_WRITE();
#endif
   hang.early.ms = 0;
   if (up && !lost && !copying && gmu_well())
      hang_look(&hang.early, (uint32_t)((hw_now() - c->job.started) / 10000));
#ifdef GW_DDR_VOTE
   HANG_WRITE();
#endif
}
#endif
#endif
#ifdef HW_MINIPORT
uint32_t hw_dump(void *to, uint32_t bytes)
{
   uint32_t head[2] = {sizeof(trace), 0}, n = min(bytes, (uint32_t)sizeof(head));
#if defined(GG_RESET) && defined(GW_DISPLAY)
   head[1] = sizeof(hang.early);
#endif
   RtlCopyMemory(to, head, n);
   uint32_t part = min(bytes - n, head[0]);
   RtlCopyMemory((char *)to + n, &trace, part);
   n += part;
#if defined(GG_RESET) && defined(GW_DISPLAY)
   part = min(bytes - n, head[1]);
   RtlCopyMemory((char *)to + n, &hang.early, part);
   n += part;
#endif
   return n;
}
#endif
static int hw_reset(struct hw_info *c, uint32_t op)
{
   trace.reset_op = op;
   step(1);
#ifdef GW_IFPC_A
   if (!perf_take()) return 0;
   pin_failed = 1; /* failed reset must not issue a second GPU_SET */
   if (!oob_take() || !awake()) return 0;
#endif
#line 994
   if (!gmu_well())
      return 0;
#ifndef HW_MINIPORT /* there a faulting job is one more reason to reset; faults are judged after it */
   if (!(op == GG_RESET_HUNG ? no_faults() : gate()))
      return 0;
#endif
   snap(0);
   static const uint32_t cp[ARRAYSIZE(trace.cp)] = {0x24a0, 0x24a4, 0x24a8, 0x24ac, 0x24b0, 0x24b4, 0x84c}; /* as msm reads them after a hang */
   for (uint32_t i = 0; i < ARRAYSIZE(cp); i++)
      trace.cp[i] = rd(GPU, cp[i]);
#ifdef HW_MINIPORT
   if (op == GG_RESET_HUNG) {
#ifdef GW_DDR_VOTE
      HANG_WRITE();
#endif
      uint32_t ms = 0;
#ifdef GW_DISPLAY
      const struct hw_job *j = &c->job;
      if (!copying && j->ibs) {
         ms = (uint32_t)((hw_now() - j->started) / 10000);
         hang.fence = j->fence;
         hang.slot = j->slot;
         hang.token = j->token;
         hang.count = min(j->count, GG_MAX_IBS);
         RtlZeroMemory(hang.ib, sizeof(hang.ib));
         for (uint32_t i = 0; i < hang.count; i++) {
            hang.ib[i].lo = (uint32_t)j->ibs[i].iova;
            hang.ib[i].hi = (uint32_t)(j->ibs[i].iova >> 32);
            hang.ib[i].dwords = j->ibs[i].dwords;
         }
         if (!j->looked || !hang.early.ms)
            RtlZeroMemory(&hang.early, sizeof(hang.early));
#endif
         hang.version = 28;
         hang_look(&hang.late, ms);
         hang_unsaved = 1;
#ifdef GW_DISPLAY
      }
#endif
#ifdef GW_DDR_VOTE
      HANG_WRITE();
#endif
   }
#endif
   if (!trace.first[0]) { /* GPUCC05c, never 0 with the GPU up */
      for (uint32_t i = 0; i < SNAPS; i++)
         trace.first[i] = trace.snap[0][i];
      for (uint32_t i = 0; i < ARRAYSIZE(cp); i++)
         trace.first[SNAPS + i] = trace.cp[i];
   }
#ifndef GW_IFPC_A
#line 1038
   if (!oob_take())
      return 0;
#endif
#line 1040
   step(2);
   if (op == GG_RESET_HALT && (!bus_halt(1) || !gmu_well() || !bus_halt(0)))
      return 0;
   if (op >= GG_RESET_IDLE && !reset_gx(c))
      return 0;
   step(10);
#ifdef GW_IFPC_A
   if (!gate()) return 0;
   snap(2);
   if (!oob_drop()) return 0;
   pin_failed = 0;
#else
#line 1046
   if (!oob_drop() || !gate())
      return 0;
   snap(2);
#endif
#line 1049
   trace.resets++;
   step(11);
   return 1;
}
#endif

/* ---- seam ---- */

static void enter(struct hw_info *out, uint32_t next)
{
   out->stage = next - 1; /* last completed */
   trace.entered = next;
   persist();
}

enum hw_result hw_start(struct hw_info *out, int (*stopping)(void))
{
   int ok = 0;

   KeEnterCriticalRegion(); /* a suspended client must not stop the bring-up halfway */
   RtlZeroMemory(&trace, sizeof(trace));
   RtlZeroMemory(out, sizeof(*out));
   enter(out, S_FIRMWARE);
   struct fw *fw = load_firmware();
   if (!check(__LINE__, fw != NULL, 1))
      goto out;
   enter(out, S_PREFLIGHT);
   if (!map_all() || !preflight())
      goto out;
   if (!check(__LINE__, stopping(), 0))
      goto out;
#ifdef HW_MINIPORT
   if (!map_keep())
      goto out;
   ((volatile struct keep *)keep_mem)->magic = 0; /* also after a warm reset, which may leave the RAM as it was */
   barrier(NULL);
#endif
   out->wrote_hw = 1;
#define RUN(s, call) do { enter(out, s); if (!check(__LINE__, stopping(), 0) || !(call)) goto out; } while (0)
   RUN(S_CLOCKS, clocks());
   RUN(S_GMU_SMMU, gmu_smmu(fw));
   RUN(S_GMU_LOAD, gmu_load(fw));
   RUN(S_GMU_RUN, gmu_run());
   RUN(S_HFI, gmu_config());
   RUN(S_GX, gx_start());
   RUN(S_GPU_SMMU, gpu_smmu(out, fw));
   RUN(S_GPU_REGS, gpu_regs_on(0));
   RUN(S_ME_INIT, me_init(out));
   RUN(S_CP_TEST, cp_test(out));
   RUN(S_ZAP, zap(fw));
   RUN(S_SECURE_EXIT, secure_exit(out));
   enter(out, S_PROBE);
   probe();
#ifdef GW_IFPC_A
   if (!root(0) || !gate() || !perf_take()) goto out;
   wr(CM3, 0x108, (rd(CM3, 0x108) & ~255u) | 4);
   wr(CM3, 0x100, 1);
   trace.baseline = rd(CM3, 0x130);
   if (!oob_drop()) goto out;
#endif
#line 1102
   ok = 1;
#ifdef HW_MINIPORT
   up = 1;
#endif
out:
   persist();
#ifdef GW_DDR_VOTE
   live = ok;
#endif
   if (fw)
      ExFreePoolWithTag(fw, GG_TAG);
   KeLeaveCriticalRegion();
   return ok ? HW_OK : out->wrote_hw ? HW_LOST : HW_NOT_STARTED;
}

#ifdef HW_MINIPORT
static enum hw_result lose(void)
{
   lost = 1;
   persist();
   return HW_LOST;
}
/* Two samples: the CP may be between two packets in the first one. */
static int idle(void)
{
   for (int i = 0; i < 2; i++) {
      if (rd(GPU, 0x2018) != rd(GPU, 0x201c) || rd(GPU, 0x840) != 1)
         return 0;
      KeStallExecutionProcessor(10);
   }
   return 1;
}
/* The GPU block may only be read with the vote held and GX on. */
static int powered(void)
{
#ifdef GW_IFPC_A
   if (!perf_take()) return 0;
#endif
#line 1134
   NEED(rd(SMMUV, 0) & 0x80000001, 1);
   NEED(gx_on(), 1);
   return 1;
}
/* Every root shares one page, so TTBR0[63:32] never changes. */
static int root(uint32_t slot)
{
   NEED_WR(CB4, 0x20, (uint32_t)ctx_pa + slot * 64);
   NEED(tlb_flush(CB4), 1);
   return 1;
}
C_ASSERT(HW_SLOTS * 64 == PG && T_L1 == 0);

int hw_root_entry(uint32_t slot, uint32_t index, uint64_t table_pa)
{
   if (!up || !slot || slot >= HW_SLOTS || index >= HW_USER_VA_END >> 30 || table_pa & (PG - 1) || table_pa >> 36)
      return 0;
   if (retired)
      return 1; /* VidMm still tidies up after the stop: no root reaches those tables any more */
   ((volatile uint64_t *)(ctx_mem + slot * 64))[index] = table_pa ? table_pa | 3 : 0;
   barrier(NULL);
   return 1;
}

void hw_tables_written(const void *va, uint32_t bytes)
{
#ifndef GG_HOST_TEST
   for (uintptr_t a = (uintptr_t)va & ~63ull; a < (uintptr_t)va + bytes; a += 64) /* 64-byte lines on every core of this SoC */
      __asm__ volatile("dc cvac, %0" : : "r"(a) : "memory");
#else
   UNREFERENCED_PARAMETER(va);
   UNREFERENCED_PARAMETER(bytes);
#endif
   barrier(NULL);
}

enum hw_result hw_install(uint32_t slot)
{
   if (!up || lost || slot >= HW_SLOTS)
      return HW_LOST;
   if (!powered())
      return lose();
   if (!idle())
      return HW_BUSY;
   if (lost) /* contained meanwhile by the reset path */
      return HW_LOST;
   return root(slot) ? HW_OK : lose();
}

#ifdef GW_DDR_VOTE
/* The real clock: cycles of the GPU against its 19.2 MHz counter, from the doorbell of a job to the look that finds it idle. Only above level 2. */
struct hw_clock hw_clock;
int hw_meter;
static struct { int on; uint32_t cycles, ticks; uint64_t sum_cycles; uint32_t sum_ticks; } meter;
static int meter_read(uint32_t *cycles, uint32_t *ticks)
{
   for (int i = 0; i < 3; i++) {
      uint32_t from = rd(GPU, 0x2600);
      *cycles = rd(GPU, 0xc00);
      uint32_t width = rd(GPU, 0x2600) - from;
      *ticks = from + width / 2;
      if (width <= 38) /* 2 us; more: something ran in between */
         return 1;
   }
   return 0;
}
static void meter_begin(void)
{
   meter.on = 0;
   if (!hw_meter || hw_ddr.set <= 2 || !powered())
      return;
   wr(GPU, 0x1400, 1); /* RBBM_PERFCTR_CNTL */
   wr(GPU, 0x2340, 0); /* CP_PERFCTR_CP_SEL_0: ALWAYS_COUNT */
   meter.on = meter_read(&meter.cycles, &meter.ticks);
}
static void meter_end(void)
{
   uint32_t cycles, ticks;
   if (!meter.on)
      return;
   meter.on = 0;
   if (!meter_read(&cycles, &ticks) || (ticks -= meter.ticks) < 1920 || ticks >= 19200000 * 2) /* 0.1 ms: 1 us at each end is 2 % */
      return;
   meter.sum_cycles += (uint32_t)(cycles - meter.cycles);
   if ((meter.sum_ticks += ticks) < 19200) /* a sample is 1 ms or more of busy time */
      return;
   uint32_t mhz = (uint32_t)min(meter.sum_cycles * 192 / (meter.sum_ticks * 10ull), 65535);
   meter.sum_cycles = meter.sum_ticks = 0;
   hw_clock.last = mhz;
   if (!hw_clock.samples || mhz < hw_clock.low)
      hw_clock.low = mhz;
   if (mhz > hw_clock.high)
      hw_clock.high = mhz;
   hw_clock.samples++;
}
#endif
#line 1183
enum hw_result hw_publish(uint32_t wptr)
{
   if (!up || lost)
      return HW_LOST;
#ifdef GW_DDR_VOTE
   meter_begin();
#endif
#line 1187
   barrier(NULL);
   wr(GPU, 0x201c, wptr);
   return HW_OK;
}

uint32_t hw_marker(void) { return up ? *scratch(FENCE_AT) : 0; }

struct hw_fault hw_fault;
#ifdef GW_DISPLAY
C_ASSERT(HW_COPY_SRC == WINDOW + GG_VA_START && HW_COPY_DST == HW_COPY_SRC + 0x4000000);
static uint32_t src_pages, dst_pages;
int hw_copy_map(const uint64_t *pfn, uint32_t count, uint64_t fb, uint32_t bytes)
{
   if (!up || lost || src_pages || !count || count > 0x4000000 / PG ||
       HW_FB_BAD(fb) || !bytes || (bytes & 65535) || bytes > 0x2b00000)
      return 0;
   for (uint32_t i = 0; i < count; i++)
      if (!pfn[i] || pfn[i] >> 24)
         return 0;
   volatile uint64_t *pte = (volatile uint64_t *)(ctx_mem + T_CLIENT * PG);
   src_pages = count;
   dst_pages = bytes / PG;
   copying = 1;
   for (uint32_t i = 0; i < count; i++)
      pte[i] = pfn[i] << 12 | 0x4c3; /* RO, normal NC. Open to unprivileged reads: APRIV covers the CP, not the blitter, and no client root links these tables */
   for (uint32_t i = 0; i < dst_pages; i++)
      pte[0x4000000 / PG + i] = (fb + i * PG) | GG_PTE_ATTR;
   barrier(NULL); /* hw_park does TLBIALL before the doorbell */
   return 1;
}

/* Unlinked heap pages 80..95. Executor only, after hw_copy_map, before park + TLBI. */
C_ASSERT(HW_COLOUR == WINDOW + (80u << 21));
void hw_colour(const void *code, uint32_t size, const void *data)
{
   uint8_t *base=ctx_mem+(T_CLIENT+80)*PG;
   uint64_t pa=ctx_pa+(T_CLIENT+80)*PG;
   volatile uint64_t *pte=(volatile uint64_t *)(ctx_mem+(T_CLIENT+71)*PG);
   RtlCopyMemory(base,code,size);
   RtlCopyMemory(base+PG,data,15*PG);
   for (unsigned j=0;j<16;j++) pte[j]=(pa+j*PG)|0x4c3;
   barrier(NULL);
}

int hw_copy_unmap(void)
{
   volatile uint64_t *pte = (volatile uint64_t *)(ctx_mem + T_CLIENT * PG);
   for (uint32_t i = 0; i < src_pages; i++)
      pte[i] = 0;
   for (uint32_t i = 0; i < dst_pages; i++)
      pte[0x4000000 / PG + i] = 0;
   for (unsigned j=0;j<16;j++) pte[71*512+j]=0;
   src_pages = dst_pages = 0;
   barrier(NULL);
   return !lost && powered() && tlb_flush(CB4);
}

void hw_copy_end(void)
{
   copying = 0;
   if (trace_deferred) {
      trace_deferred = 0;
      persist();
   }
}
#endif
/* FSR: 0x2 translation, 0x8 permission, bit 31 more than one (FAR names the first; page permissions still stop the rest); write 1 to clear.
 * 1 = no fault, or a client's own: counted and cleared. dropped: the job is gone and the GPU held in reset, so any address may be left over. */
static int cb4_fault(int dropped)
{
   uint32_t fsr = rd(CB4, 0x58), va = rd(CB4, 0x60);

   if (fsr == 0x200)
      return 1;
   int allowed = va < HW_USER_VA_END;
#ifdef GW_DISPLAY
   /* Only the executor's copy has these translations. A fault invalidates its result. */
   if (src_pages)
      allowed = va - HW_COPY_SRC < src_pages * PG || va - HW_COPY_DST < dst_pages * PG || va - HW_COLOUR < 16 * PG;
#endif
   if (dropped)
      allowed = 1;
   if (!(fsr & 0xa) || fsr & ~0x8000020au || (!dropped && rd(CB4, 0x64)) || !allowed)
      return check(__LINE__, fsr, 0x200);
   hw_fault = (struct hw_fault){hw_fault.count + 1, fsr, va, rd(CB4, 0x68), rd(CB4, 0x6c), rd(GPU, 0x3864) /* UCHE_CLIENT_PF */};
   wr(CB4, 0x58, fsr | 1u << 31); /* a second fault may have set it since the read */
   return 1;
}
static int user_fault(void) { return cb4_fault(0); }

enum hw_result hw_gate(void)
{
   if (!up || lost)
      return HW_LOST;
   if (!powered())
      return lose();
   if (!user_fault()) /* before the idle check: the CP may never go idle after it, do not take it for a slow job */
      return lose();
   if (!idle())
      return HW_BUSY;
#ifdef GW_DDR_VOTE
   meter_end();
#endif
#line 1287
   return user_fault() && gate() ? HW_OK : lose(); /* again: the job may have faulted since the first look */
}

#ifdef GW_DDR_VOTE
/* Level of the GMU at run time: 2 to 4 = bandwidth index at 345 MHz, 5 = 500 MHz with bandwidth 4, HW_295 and HW_345 = that clock with bandwidth 2; one message changes one of the two (0xff). hfi() has no lock: only on the executor thread, or with it stopped or acknowledged.
 * hfi_mem NULL = no more votes in this image: a queue with anything left in it can no longer pair a message with its answer. */
struct hw_ddr hw_ddr = {.set = 2};
static int ddr_send(uint32_t index) /* one step. 0: the level is unknown, or stays high with no way down */
{
   const int harmless = !hw_ddr_high() && (index == 2 || index > 5); /* whatever the answer, the clock is 295 or 345 MHz */
   hw_ddr.asked = index;
   hw_ddr.line = 0;
   hw_ddr.result = HW_DDR_REFUSED;
   volatile uint32_t *cq = hfi_mem ? hfi_mem + 6 : NULL, *mq = cq ? cq + 12 : NULL;
   if (!cq || cq[10] != cq[11] || mq[10] != mq[11] || rd(CM3, 0x648) & 1) {
      hfi_mem = NULL;
      hw_ddr.n++;
      return !hw_ddr_high();
   }
   /* Sequence number from the queue position: never one of the bring-up, and an old answer cannot match. */
   const uint32_t clock = index == 5 ? 3 : index == HW_295 ? 1 : index == HW_345 || hw_ddr.set >= 5 ? 2 : 0xff;
   const uint32_t msg[] = {0x1000041eu | (cq[11] / 4 & 0xff) << 20, 1, clock, clock == 0xff ? index : 0xff};
   hfi_fast = 1;
   int ok = hfi(msg, 4);
   hw_ddr.result = ok ? HW_DDR_ACK : HW_DDR_FAILED;
   hw_ddr.set = ok ? index : harmless ? HW_295 : 0;
   if (!ok) {
      hw_ddr.line = trace.line;
      hfi_mem = NULL;
      if (harmless)
         trace.line = 0; /* the GPU goes on: the next failure is a new one */
   }
   barrier(NULL); /* the executor may be reading for the log */
   hw_ddr.n++;
   return ok || harmless;
}
/* The bus rises before the clock and falls after it. */
static int ddr_go(uint32_t index)
{
   if ((index > 5) != (hw_ddr.set > 5) && index != 2 && hw_ddr.set != 2 && !ddr_go(2)) /* the 295 MHz trial starts and ends at 2 */
      return 0;
   if ((hw_ddr.set == 5) != (index == 5) && hw_ddr.set != 4 && !ddr_send(4))
      return 0;
   return index == hw_ddr.set || ddr_send(index);
}
enum hw_result hw_ddr_vote(uint32_t index)
{
   if (!up || lost)
      return HW_LOST;
   if ((index < 2 || index > 5) && index != HW_295 && index != HW_345)
      index = 2;
   if (index == hw_ddr.set)
      return HW_OK;
   if (!gmu_well())
      return lose();
   if (!idle())
      return HW_BUSY;
   RtlZeroMemory(&meter, sizeof(meter));
   RtlZeroMemory(&hw_clock, sizeof(hw_clock));
   return ddr_go(index) && !lost ? HW_OK : lose();
}

/* The GPU without power, and no answer of the GMU needed: gen7_gmu_pwrctrl_suspend() of KGSL, then gdsc_disable() of gdsc-regulator.c.
 * Differences: every wait is short; the RSCC is not mapped here, 1 ms replaces the look at its last votes; the switch is thrown also when the GX
 * clock is off. As in KGSL a halt without an answer does not end the sequence: a GPU that stays hot is worse than a bus error.
 * The rail and memory votes of the GMU stay as they are until a restart. */
struct hw_stopped hw_stopped;
static int stop_begun, contained; /* contained: no page of a client is in reach of the GPU, whatever it does */
static void stop_step(int test, uint32_t n)
{
   hw_stopped.step = n;
   if (test) { /* on disk before the step, to name the one that stopped the phone */
      trace.reset_step = 100 + n;
      persist_now();
   }
}
int hw_stop(int test)
{
   struct hw_stopped *s = &hw_stopped;
   if (!up)
      return 0;
   lost = 1;
   if (stop_begun) /* one try: the bits stay set, a second one would find nothing new */
      return s->result == HW_STOP_OFF;
   stop_begun = 1;
   stop_step(test, 1);
   s->gdsc[0] = rd(GPUCC, 0x05c);
   uint32_t was = 0; /* what was proven, HW_STOP_* bits */
   if ((rd(GPUCC, 0x108) & 0x80000001) == 0x80000000 && (rd(GPUCC, 0x13c) & 0x80000001) == 1 && !(rd(GPUCC, 0x11c) & 0x80000000))
      was |= HW_STOP_CX; /* only then CM3, AO and GPU may be touched */
   if (s->gdsc[0] & 0x80000000)
      was |= HW_STOP_WAS_ON;
   if (was & HW_STOP_CX) {
      for (int i = 0; i < 100; i++) /* the last votes of the GMU leave its queue */
         KeStallExecutionProcessor(10);
      stop_step(test, 2);
      wr(AO, 0xc50, 7); /* fence: forget dropped writes, let ours through */
      wr(AO, 0xc40, 0);
      barrier(NULL);
      wr(CM3, 0x000, 1); /* the GMU in reset: nobody else throws the switch from here on */
      barrier(NULL);
      if (rd(CM3, 0x000) == 1)
         was |= HW_STOP_HELD;
      if (was & HW_STOP_HELD && gx_on()) /* a GMU that still runs could take GX away under our accesses */
         was |= HW_STOP_CLOCKED;
      if (was & HW_STOP_CLOCKED) {
         stop_step(test, 3);
         s->busy = rd(GPU, 0x840);
         wr(GPU, 0x058, 1);
         if (poll_us(GPU, 0x05c, 1, 1, 20000))
            was |= HW_STOP_GX_HALT;
      }
      stop_step(test, 4);
      wr(GPU, 0xf114, 2);
      if (poll_us(GPU, 0xf118, 2, 2, 20000))
         was |= HW_STOP_CX_HALT;
      stop_step(test, 5);
      if (was & HW_STOP_CLOCKED && gx_on()) {
         wr(GPU, 0x10c, 1); /* stays in reset */
         barrier(NULL);
         KeStallExecutionProcessor(50);
         KeStallExecutionProcessor(50);
      }
   }
   s->was = was;
   if (was & HW_STOP_WAS_ON) { /* no GX register from here on */
      stop_step(test, 6);
      wr(GPUCC, 0x05c, rd(GPUCC, 0x05c) | 1); /* SW_COLLAPSE */
      barrier(NULL);
      KeStallExecutionProcessor(1);
      poll_us(GPUCC, 0x05c, 0x80000000, 0, 5000);
      wr(GPUCC, 0x504, rd(GPUCC, 0x504) | 1); /* CLAMP_IO */
      barrier(NULL);
   }
   stop_step(test, 7);
   int off = 1;
   for (int i = 0; i < 100; i++) { /* it must stay off: 10 ms, in the test 0.1 to 1.6 s */
      if (test)
         sleep_ms();
      else
         for (int k = 0; k < 10; k++)
            KeStallExecutionProcessor(10);
      off &= !(rd(GPUCC, 0x05c) & 0x80000000);
   }
   s->gdsc[1] = rd(GPUCC, 0x05c);
   off = off && was & HW_STOP_HELD && rd(CM3, 0x000) == 1;
   if (off)
      s->was |= HW_STOP_STAYED;
   stop_step(test, 8);
   barrier(NULL);
   s->result = off ? HW_STOP_OFF : HW_STOP_UNPROVEN; /* last: the log takes it as complete */
   if (!off && !contained) /* the GPU may still write to pages that Windows is about to give away */
      KeBugCheckEx(0xe0475702, s->was, s->gdsc[0], s->gdsc[1], s->step);
   return s->result == HW_STOP_OFF;
}
int hw_hang(struct hw_info *c)
{
   static const uint32_t w[] = {
      0x703d8003, SCRATCH_IOVA + TEST_AT, 0, 1,                               /* CP_MEM_WRITE */
      0x70bc8006, 0x13, SCRATCH_IOVA + TEST_AT + 4, 0, 1, 0xffffffff, 16,     /* CP_WAIT_REG_MEM: memory == 1, which nobody writes */
   };
   uint32_t at;
   if (hw_park() != HW_OK || gg_ring_reserve(c->ring, c->wptr, &c->wptr, ARRAYSIZE(w), &at))
      return 0;
   *scratch(TEST_AT) = *scratch(TEST_AT + 4) = 0;
   for (uint32_t i = 0; i < ARRAYSIZE(w); i++)
      c->ring[at + i] = w[i];
   if (hw_publish(c->wptr) != HW_OK)
      return 0;
   for (int i = 0; i < 100 && *scratch(TEST_AT) != 1; i++)
      sleep_ms();
   for (int i = 0; i < 10; i++) /* it stays */
      sleep_ms();
   return *scratch(TEST_AT) == 1 && hw_gate() == HW_BUSY;
}
#define GIVE_UP() (hw_contain(), (void)hw_stop(0))
#else
#define GIVE_UP() hw_contain()
#endif
#line 1290
enum hw_result hw_recover(struct hw_info *c)
{
   if (!up)
      return HW_LOST;
   lost = 1; /* until proven otherwise */
#ifdef GW_DDR_VOTE
   meter.on = 0;
   if (hw_ddr.set != 2 && (!gmu_well() || !ddr_go(2))) /* first: the level may be what hung it. No reset at a level nobody can lower: the caller ends it with hw_stop */
      return lose();
   recover_until = KeQueryInterruptTime() + 12000000; /* 1.2 s; it takes 0.4 */
   int reset = hw_reset(c, GG_RESET_HUNG);
   recover_until = 0;
   if (!reset)
#else
   if (!hw_reset(c, GG_RESET_HUNG))
#endif
      return lose();
   trace.line = 0; /* the next failure is a new one */
#line 1298
   persist();
   lost = 0;
   return HW_OK;
}

const int hw_keeps_state = 0;

void hw_contain(void)
{
   lost = 1; /* first: the executor may still be on its way to a root change or the doorbell */
#ifdef GW_DDR_VOTE
   contained = up && (rd(SMMUV, 0) & 0x80000001) == 1 && root(0);
#ifdef GW_DISPLAY
   contained = contained && !src_pages; /* a frame copy maps its source in the parked root */
#endif
   if (up && !contained) /* the caller gives the pages back next */
      hw_stop(0);
#else
   if (up && (rd(SMMUV, 0) & 0x80000001) == 1) /* context banks fault without the vote */
      root(0);
#endif
   lose();
}

/* Tables and SQE code: what must not have changed while nobody was in charge. */
static uint32_t keep_sum(void)
{
   static const uint32_t part[][2] = {{K_GMU, 6}, {K_CTX + T_L1, 3}, {K_CTX + P_SQE, 9}};
   uint32_t sum = 0;
   for (uint32_t p = 0; p < ARRAYSIZE(part); p++) {
      volatile const uint32_t *w = (volatile const uint32_t *)(keep_mem + part[p][0] * PG);
      for (uint32_t i = 0; i < part[p][1] * PG / 4; i++)
         sum = sum * 31 + w[i];
   }
   return sum;
}
void hw_retire(struct hw_info *c)
{
   enum hw_result r = HW_LOST;
#ifdef GW_DDR_VOTE
   int looks = hw_ddr_high() ? 30 : 500; /* nobody watches the temperature any more */
#else
   enum { looks = 500 };
#endif
   for (int i = 0; i < looks && (r = hw_gate()) == HW_BUSY; i++) /* the last job may still run */
      sleep_ms();
   if (r != HW_OK)
      r = hw_recover(c); /* hung or lost: Windows takes the pages back after this call, so end the job for sure */
#ifdef GW_DISPLAY
   if (src_pages)
      r = HW_LOST;
#endif
#ifdef GW_DDR_VOTE
   if (r == HW_OK)
      r = hw_ddr_vote(2);
#endif
#line 1336
   if (r != HW_OK) {
      GIVE_UP();
      return;
   }
   retired = 1;
   for (uint32_t slot = 1; slot < HW_SLOTS; slot++)
      for (uint32_t i = 0; i < HW_USER_VA_END >> 30; i++)
         ((volatile uint64_t *)(ctx_mem + slot * 64))[i] = 0;
   if (!root(0) || !gate()) {
      GIVE_UP();
      return;
   }
   volatile struct keep *k = (volatile struct keep *)keep_mem;
   for (uint32_t i = 0; i < ARRAYSIZE(trace.probe); i++)
      k->probe[i] = trace.probe[i];
#ifdef GW_IFPC_A
   k->perf = pinned && !pin_failed;
#endif
#line 1348
   k->sum = keep_sum();
   barrier(NULL);
   k->magic = KEEP_MAGIC;
   barrier(NULL);
   lose(); /* only for this image: nothing below touches the GPU again */
}

/* Is this the GPU an earlier image of this boot parked? Reads only, each block after the gate that makes it readable. */
static int survived(void)
{
   NEED(rd(GCC, 0x004) & 0x80000001, 1);
   NEED(rd(GPUCC, 0x108) & 0x80000001, 0x80000000);
   NEED(rd(GPUCC, 0x13c) & 0x80000001, 1);
   NEED(rd(GPUCC, 0x11c) & 0x80000000, 0);
   NEED(rd(CM3, 0x000), 0);
   NEED(rd(GCCVOTE, 0) & 1u << 16, 1u << 16);
#ifdef GW_IFPC_A
   if (!cx_live()) return 0;
#else
   if (!gmu_well()) return 0;
#endif
#line 1366
   /* Our memory under both banks: rules out the RAM of an earlier boot and builds that kept it elsewhere. */
   NEED(rd(CB3, 0x20), (uint32_t)(KEEP_PA + K_GMU * PG));
   NEED(rd(CB3, 0x24) & 0xff, 0);
   NEED(rd(CB4, 0x20), (uint32_t)(KEEP_PA + K_CTX * PG));
   NEED(rd(CB4, 0x24) & 0xff, 0);
   volatile struct keep *k = (volatile struct keep *)keep_mem;
   NEED(k->magic, KEEP_MAGIC);
   NEED(k->sum, keep_sum());
#ifdef GW_IFPC_A
   NEED(k->perf, 1);
   if (!awake()) return 0;
   pinned = 1;
   trace.adopts++;
#endif
#line 1374
   return gate();
}
enum hw_result hw_fresh(void)
{
   RtlZeroMemory(&trace, sizeof(trace));
   if (!map_all() || !map_keep())
      return HW_NOT_STARTED;
   if (preflight())
      return HW_OK;
   trace.line = 0; /* what matters now is where the second look stops */
   trace.second = survived() ? 1 : 2;
   persist();
   return trace.second == 1 ? HW_BUSY : HW_LOST;
}

enum hw_result hw_resume(struct hw_info *c)
{
   volatile struct keep *k = (volatile struct keep *)keep_mem;
   int ok;

   RtlZeroMemory(c, sizeof(*c));
   if (trace.second != 1)
      return HW_LOST;
   KeEnterCriticalRegion();
#ifdef GW_IFPC_A
   k->perf = 0;
#endif
#line 1398
   k->magic = 0; /* one image per mark: if this one fails, nobody tries again */
   barrier(NULL);
   ctx_mem = keep_mem + K_CTX * PG;
   ctx_pa = KEEP_PA + K_CTX * PG;
   for (uint32_t i = 0; i < ARRAYSIZE(trace.probe); i++)
      trace.probe[i] = k->probe[i]; /* the reset compares with the cold start */
   c->ring = (volatile uint32_t *)(ctx_mem + P_RING * PG);
   c->marker_iova = SCRATCH_IOVA + FENCE_AT;
   c->stamps = (volatile const uint64_t *)scratch(FENCE_AT + 16);
#ifdef GW_DDR_VOTE
   hfi_mem = (volatile uint32_t *)(keep_mem + HFI_PAGE * PG);
#endif
#line 1407
   c->stage = S_SECURE_EXIT;
   c->wrote_hw = up = lost = 1; /* until proven otherwise */
   ok = hw_reset(c, GG_RESET_IDLE);
   if (ok)
      lost = 0;
   else
      GIVE_UP();
   persist();
#ifdef GW_DDR_VOTE
   live = ok;
#endif
   KeLeaveCriticalRegion();
   return ok ? HW_OK : HW_LOST;
}
void hw_release(void)
{
   up = 0;
#ifdef GW_DDR_VOTE
   live = 0;
#endif
   for (int i = 0; i < MAPS; i++)
      if (m[i]) {
         MmUnmapIoSpace((PVOID)m[i], maps[i].size);
         m[i] = NULL;
      }
   if (keep_mem)
      MmUnmapIoSpace(keep_mem, K_PAGES * PG);
   keep_mem = NULL;
}
#else
/* KMDF driver: gg_core over the same bring-up. */
uint32_t gg_hw_start(struct gg_core *c, uint32_t *stage, int *wrote_hw, uint32_t *wptr)
{
   struct hw_info h;
   enum hw_result r = hw_start(&h, gg_shell_stopping);

   c->ring = h.ring;
   c->marker_iova = h.marker_iova;
   *stage = h.stage;
   *wrote_hw = h.wrote_hw;
   *wptr = h.wptr;
   return r == HW_OK ? GG_R_NONE : GG_R_START;
}

#ifdef GG_RESET
int gg_hw_reset(struct gg_core *c, struct gg_reset_out *out, uint32_t op)
{
   struct hw_info h = {.ring = c->ring, .wptr = c->wptr};

   KeEnterCriticalRegion();
   int ok = hw_reset(&h, op);
   persist();
   KeLeaveCriticalRegion();
   c->wptr = h.wptr;
   out->line = trace.line;
   out->got = trace.got;
   out->want = trace.want;
   return ok;
}
#endif

static void set_pte(void *ctx, uint32_t page, uint64_t pte)
{
   UNREFERENCED_PARAMETER(ctx);
   ((volatile uint64_t *)(ctx_mem + T_CLIENT * PG))[page] = pte;
}
static int tlb_sync(void *ctx) { UNREFERENCED_PARAMETER(ctx); return tlb_flush(CB4) ? 0 : -1; }
static int healthy(void *ctx)
{
   UNREFERENCED_PARAMETER(ctx);
   if (gate())
      return 1;
   persist();
   return 0;
}
static uint32_t marker(void *ctx) { UNREFERENCED_PARAMETER(ctx); return *scratch(FENCE_AT); }
static void publish(void *ctx, uint32_t wptr)
{
   barrier(ctx);
   wr(GPU, 0x201c, wptr);
}

const struct gg_ops gg_hw_ops = { set_pte, barrier, tlb_sync, healthy, marker, publish, gg_shell_release };
const uint32_t gg_hw_caps = 0;
#endif
