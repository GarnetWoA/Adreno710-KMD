/* Differential test of the bring-up: the driver that PASSED on the phone (garnet-gmuboot, -DREFERENCE, driven like compute-run.py)
 * and hw_a710.c run against the same register model. Output = every register write and all memory both SMMU banks can reach.
 * argv[1] = n flips bit argv[2] of the n-th register read (0 = none). Exit: 0 READY, 3 IDLE, 4 LOST, 5 wrote after a failed check. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#ifdef REFERENCE
#include <ntddk.h>
#define GPU_RD(r) ((uintptr_t)(r) < 0x200000000ull ? READ_REGISTER_ULONG(r) : *(r)) /* RAM is identity mapped above */
#define GPU_WR(r, v) ((uintptr_t)(r) < 0x200000000ull ? WRITE_REGISTER_ULONG(r, v) : (void)(*(r) = (v)))
#include "gmuboot.c"
#else
#ifdef GW_DISPLAY
#include <ntddk.h>
#undef ZwCreateKey
#undef ZwSetValueKey
static int first_writes, last_writes, registry_calls;
static uint32_t first_ms, last_ms;
#define ZwCreateKey(...) (++registry_calls, 0)
#define ZwSetValueKey(k, name, z, type, data, size) save_value(name, data, size)
static int save_value(PUNICODE_STRING name, const void *data, size_t bytes);
#endif
static unsigned long long clock_now = 24000000, clock_tick; /* tick: what one sleep takes, 0 = the clock stands */
#define KeQueryInterruptTime() clock_now
#undef KeDelayExecutionThread
#define KeDelayExecutionThread(a, b, c) ((void)(c), clock_now += clock_tick)
static int bugs;
#define KeBugCheckEx(code, ...) (bugs += (code) == 0xe0475702)
#include "../hw_a710.c"
#ifdef GW_DISPLAY
#ifdef GW_DDR_VOTE
static int hang_again; static uint32_t saved_token;
#endif
static int save_value(PUNICODE_STRING name, const void *data, size_t bytes)
{
   if (bytes == sizeof(hang)) {
#ifdef GW_DDR_VOTE
      if (data != &hang_out) abort();
      if (hang_again) hang_again = 0, HANG_WRITE(), hang.token = 77, hang_unsaved = trace_deferred = 1, HANG_WRITE(); /* the next hang, while the disk is slow */
      saved_token = ((const struct hang *)data)->token;
#else
      if (data != &hang) abort();
#endif
      if (name->Buffer[4] == 'F') first_writes++, first_ms = hang.early.ms;
      if (name->Buffer[4] == 'L') last_writes++, last_ms = hang.early.ms;
   }
   return 0;
}
#endif
void gg_shell_release(void *ctx, struct gg_bo *bo) { (void)ctx; (void)bo; }
static int stop_at, stop_seen;
int gg_shell_stopping(void) { return ++stop_seen == stop_at; }
#endif
#include "a710_tables.h"

/* ---- model ---- */
#define MMIO_BASE 0x100000000ull /* host address = MMIO_BASE + physical address; RAM is identity mapped */
static uint64_t ram = 0x900000000ull;
static uint32_t scm_calls, tlb_flushes, flushes_at_root;
static int hold; /* CP stopped */
static int keeps_sqe; /* the reset leaves the SQE as it is */
static int stuck; /* the bus never answers a halt */
static long writes, reads, flip_at, flip_bit;
static uint64_t fault_after; /* a client page fault right after the next read of this register */
static int gx_stuck, gx_deaf, cx_deaf, gmu_free; /* hw_stop: the switch, a halt or the hold of the GMU does nothing */
static int gx_back; /* the power returns after so many looks */
static int cuts, no_power, cp_dead;
static uint32_t *phys(uint64_t pa) { return (uint32_t *)(uintptr_t)(MMIO_BASE + pa); }
#define R(pa) (*phys(pa))

static void *map(uint64_t at, size_t n)
{
   void *p = mmap((void *)(uintptr_t)at, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE | MAP_NORESERVE, -1, 0);
   if (p == MAP_FAILED) { perror("mmap"); exit(9); }
   return p;
}
/* Who accesses: an SMMU stage 1 leaf has AP[1] = bit 6 (unprivileged too) and AP[2] = bit 7 (read-only). */
enum { READ = 0, WRITE = 1, PRIV = 2 };
/* SMMU walk through bank cb; NULL = translation or permission fault. */
static uint32_t *access_as(uint64_t cb, uint32_t iova, int how)
{
   uint64_t *t = (uint64_t *)(uintptr_t)(R(cb + 0x20) | (uint64_t)R(cb + 0x24) << 32);
   if (!(R(cb) & 1) || !t) return NULL;
   uint64_t e = t[iova >> 30];
   if ((e & 3) != 3) return NULL;
   e = ((uint64_t *)(uintptr_t)(e & 0xfffffff000ull))[iova >> 21 & 511];
   if ((e & 3) != 3) return NULL;
   e = ((uint64_t *)(uintptr_t)(e & 0xfffffff000ull))[iova >> 12 & 511];
   if ((e & 0xf3f) != 0x403) return NULL;
   if ((!(how & PRIV) && !(e & 0x40)) || (how & WRITE && e & 0x80)) return NULL;
   return (uint32_t *)(uintptr_t)((e & 0xfffffff000ull) + (iova & 0xfff));
}
static uint32_t *walk(uint64_t cb, uint32_t iova) { return access_as(cb, iova, PRIV); }
static uint32_t *need_as(uint64_t cb, uint32_t iova, int how)
{
   uint32_t *p = access_as(cb, iova, how);
   if (!p) { printf("TRANSLATION FAULT %x\n", iova); exit(9); }
   return p;
}
static uint32_t *need(uint64_t cb, uint32_t iova) { return need_as(cb, iova, READ | WRITE); } /* GMU: ordinary mapping */
/* CP accesses of the ring path, privileged as CP_APRIV_CNTL says. */
static uint32_t *cp(uint32_t iova, int write, uint32_t bit) { return need_as(0x3dc4000, iova, write | (R(0x3d02110) & bit ? PRIV : 0)); }
static uint32_t hfis, hfi_last[4];
static int mute; /* 1: the GMU is deaf, 2: takes the message and does not answer */
static uint32_t ack_type = 1, reset_level, gmu_level[2]; /* perf, bus: what the GMU really holds */
#ifdef GW_DDR_VOTE
static uint64_t gx_ticks; static uint32_t gx_mhz = 345, gx_steal; /* counters of the GPU; ticks lost between two reads */
#endif
static void gmu_doorbell(void)
{
   static uint32_t seq;
   uint32_t *h = need(0x3dc3000, 0x60006000), *c = h + 6, *q = h + 18;
   uint32_t r = c[10], head = *need(0x3dc3000, c[1] + r * 4), n = (head >> 8 & 0xff);
   printf("HFI");
   for (uint32_t i = 0; i < ((n + 3) & ~3u); i++) printf(" %x", *need(0x3dc3000, c[1] + (r + i) % 0x400 * 4));
   puts("");
   hfis++;
   for (uint32_t i = 0; i < 4; i++) hfi_last[i] = *need(0x3dc3000, c[1] + (r + i) % 0x400 * 4);
   if (mute == 1) return;
   c[10] = (r + ((n + 3) & ~3u)) % 0x400;
   if (mute) return;
   if (c[10] != c[11]) puts("HFI WRITE INDEX WRONG");
   if ((head & 0xff) == 0x1e && ack_type == 1) {
      for (int i = 0; i < 2; i++) if (hfi_last[2 + i] != 0xff) gmu_level[i] = hfi_last[2 + i];
      if (gmu_level[0] > 2 && gmu_level[1] < 4) { puts("500 MHZ WITHOUT ITS BUS LEVEL"); exit(9); }
   }
   *need(0x3dc3000, q[1] + q[11] * 4) = ack_type << 16 | 0x300 | (head & 0xff) | seq++ << 20;
   *need(0x3dc3000, q[1] + q[11] * 4 + 4) = head;
   *need(0x3dc3000, q[1] + q[11] * 4 + 8) = 0;
   q[11] = (q[11] + 4) % 0x400;
   R(0x3d7e648) |= 1;
}
static void cp_run(uint32_t wptr)
{
   uint32_t r = R(0x3d02018), ring = R(0x3d02000);
   if (R(0x3d02020) != 1) { puts("CP NOT STARTED"); exit(9); }
   cp(R(0x3d020c0), READ, 1); /* SQE fetch */
   while (r != wptr) {
      uint32_t h = *cp(ring + r * 4, READ, 2), n = h & 0x3fff, op = h >> 16 & 0x7f, p[8] = {0};
      for (uint32_t i = 0; i < n && i < 8; i++) p[i] = *cp(ring + (r + 1 + i) * 4, READ, 2);
      printf("CP %02x", op);
      for (uint32_t i = 0; i < n && i < 8; i++) printf(" %x", p[i]);
      puts("");
      if (op == 0x3d) *cp(p[0], WRITE, 4) = p[2];
      if (op == 0x46) *cp(p[1], WRITE, 4) = p[3];
      if (op == 0x3c && *cp(p[1], READ, 4) != p[3]) { R(0x3d00840) = 0x80000005; hold = 1; break; } /* CP_WAIT_REG_MEM: stays here */
      r += n + 1;
   }
   R(0x3d02018) = r;
   *cp(R(0x3d02010), WRITE, 8) = r;
}
uint32_t READ_REGISTER_ULONG(volatile ULONG *p)
{
   uint32_t v = *p;
#ifdef GW_DDR_VOTE
   uint64_t at = (uintptr_t)p - MMIO_BASE;
   if (at >= 0x3d00000 && at < 0x3d40000 && at != 0x3d0f118 && !(R(0x3d9905c) >> 31)) { printf("GX READ WITHOUT POWER %llx\n", (unsigned long long)at); exit(9); }
   if (no_power && at >= 0x3d00000 && at < 0x3d99000 && at != 0x3d97000) { puts("CX READ WITHOUT CLOCK"); exit(9); }
   if (at == 0x3d02600) v = (uint32_t)(gx_ticks += gx_steal);
   if (at == 0x3d00c00) v = R(0x3d01400) == 1 && !R(0x3d02340) ? (uint32_t)(gx_ticks * gx_mhz * 10 / 192) : 0;
   if (cuts && at == 0x3d9905c && gx_back && !--gx_back) R(0x3d9905c) |= 1u << 31, v = *p;
#endif
   if (fault_after && (uintptr_t)p - MMIO_BASE == fault_after) fault_after = 0, R(0x3dc4058) = R(0x3dc4058) == 0x200 ? 0x202 : R(0x3dc4058) | 1u << 31, R(0x3dc4060) = 0x1850000;
   return ++reads == flip_at ? v ^ 1u << flip_bit : v;
}
static int failed(void);
void WRITE_REGISTER_ULONG(volatile ULONG *p, uint32_t v)
{
   uint64_t pa = (uintptr_t)p - MMIO_BASE;
   writes++;
   if (failed()) { printf("WRITE AFTER FAILURE %llx\n", (unsigned long long)pa); exit(5); }
   printf("W %07llx %08x\n", (unsigned long long)pa, v);
   if (pa >= 0x3d3d000 && pa < 0x3d40000) { puts("SECURE WRITE"); exit(9); }
   if (pa == 0x3d99318 || pa == 0x3d993ec) v &= ~1u;                              /* clock update done */
   if (pa == 0x3d97000) v = v & 1 ? v & 0x7fffffff : v | 0x80000000;              /* SMMU vote */
   if (pa == 0x3dc4058) { R(pa) &= ~(v & ~0x200u); return; }                      /* W1C */
   if (pa == 0x3d7e644) { R(0x3d7e648) &= ~v; return; }                           /* W1C */
   if (pa == 0x3d7e000 && !v) R(0x3d7e070) = 0x100;                               /* GMU released */
#ifdef GW_DDR_VOTE
   if (pa >= 0x3d00000 && pa < 0x3d40000 && pa != 0x3d0f114 && !(R(0x3d9905c) >> 31)) { puts("GX WRITE WITHOUT POWER"); exit(9); }
   if (no_power && pa >= 0x3d00000 && pa < 0x3d99000) { puts("CX WRITE WITHOUT CLOCK"); exit(9); }
   if (pa == 0x3d7e000 && v == 1) { if (!gmu_free) { *p = 1; R(0x3d7e070) = 0; } return; }
   if (pa == 0x3d0f114) { if (!cx_deaf) R(0x3d0f118) = v; *p = v; return; }
   if (pa == 0x3d9905c) { cuts++; if (!(v & 1) || R(0x3d7e000) != 1 && !gmu_free && hw_stopped.was & HW_STOP_CX) { puts("SWITCH WITH THE GMU RUNNING"); exit(9); } *p = gx_stuck ? v : v & 0x7fffffff; return; }
   if ((R(0x3d7e000) == 1 || gmu_free) && pa == 0x3d00058) { if (!gx_deaf) R(0x3d0005c) = v; *p = v; return; }
   if ((R(0x3d7e000) == 1 || gmu_free) && pa == 0x3d0010c) { if (v != 1 || !(R(0x3d00058) & 1) || !(R(0x3d0f114) & 2)) { puts("STOP: RESET WITHOUT HALT"); exit(9); } return; }
#endif
#ifdef GG_RESET
   static int taken, resets, fresh;
   if (pa == 0x3d00058 && !v) { if (fresh && R(0x3d02020) & 1) { puts("BUS OPENED WITH THE SQE RUNNING"); exit(9); } fresh = 0; }
   if (pa == 0x3d7e650 && v & 0xc0000000) taken = !!(v & 0x40000000);
   if (pa == 0x3d00058) { if (!(stuck && v)) R(0x3d0005c) = v; }
   static int halted;
   if (pa == 0x3d02020) halted = v == 3;
   if (pa == 0x3d02020 && v == 3) { hold = 1; *p = 1; return; } /* the request does not read back */
   if (pa == 0x3d0010c && v == 1) {
      reset_level = gmu_level[0];
      if (!taken || !halted || !(R(0x3d0005c) & 1)) { puts("RESET WITHOUT HALT OR OOB"); exit(9); }
      for (uint32_t i = 0; i < sizeof(gpu_regs) / sizeof(gpu_regs[0]); i++) if (!(keeps_sqe && gpu_regs[i][0] == 0x2020)) R(0x3d00000 + gpu_regs[i][0]) = 0;
      R(0x3d00058) = R(0x3d0005c) = 0, fresh = 1; /* the reset also ends the bus halt (OBSERVED) */
      R(0x3d238a0) = resets++ & 1 ? 0x4800 : 0x4000; /* unknown on the hardware: both */
      R(0x3d02018) = R(0x3d0201c) = 0, R(0x3d00840) = 1, hold = cp_dead;
   }
#endif
   if (pa == 0x3d0010c) { *p = 0xdeafbead; return; }
   if (pa == 0x3d7e650) {
      if (v & 1) gmu_doorbell();
      if (v & 0x40000000) R(0x3d7e648) |= 0x80000000, R(0x3d9905c) = 0xf8222800, R(0x3d7e340) = 0;
      return;
   }
   if (pa >= 0x3d00000 && pa < 0x3d40000)
      for (uint32_t i = 0; i < sizeof(gpu_regs) / sizeof(gpu_regs[0]); i++) /* readback of the reference boot */
         if (gpu_regs[i][0] == pa - 0x3d00000 && (gpu_regs[i][1] == v || gpu_regs[i][1] + 0xc0000000 == v) && pa != 0x3d02020 && gpu_regs[i][1] != gpu_regs[i][2]) v = gpu_regs[i][2];
   *p = v;
   if (pa == 0x3dc4618) tlb_flushes++;
   if (pa == 0x3dc4020) flushes_at_root = tlb_flushes + 1; /* the flush that must follow */
   if (pa == 0x3d0201c && !hold) cp_run(v);
}
void *MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot)
{
   printf("MAP %llx %llx %x\n", (unsigned long long)pa.QuadPart, (unsigned long long)n, prot);
#ifdef HW_MINIPORT
   if (pa.QuadPart == KEEP_PA) { /* RAM: identity mapped, keeps its contents between images */
      static void *kept;
      if (prot != (PAGE_READWRITE | PAGE_WRITECOMBINE) || n != K_PAGES * PG) { puts("KEEP MAPPED WRONG"); exit(9); }
      if (!kept) memset(kept = map(KEEP_PA, n), 0x5a, n);
      return kept;
   }
#endif
   return phys(pa.QuadPart);
}
void MmUnmapIoSpace(void *p, SIZE_T n) { (void)p; (void)n; }
void *MmAllocateContiguousMemorySpecifyCache(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS b, int cache)
{
   (void)lo; (void)b; (void)cache;
   uint64_t at = hi.QuadPart < 0x100000000ll ? 0xf0000000ull : ram;
   if (at == ram) ram += n;
   memset(map(at, n), 0x5a, n);
   return (void *)(uintptr_t)at;
}
PHYSICAL_ADDRESS MmGetPhysicalAddress(void *p) { return (PHYSICAL_ADDRESS){ .QuadPart = (intptr_t)p }; }
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void)
{
   PPHYSICAL_MEMORY_RANGE r = calloc(3, sizeof(*r));
   r[0].BaseAddress.QuadPart = 0xa8000000; r[0].NumberOfBytes.QuadPart = 0x1000000;
   return r;
}
void *ExAllocatePool2(ULONG64 f, SIZE_T n, ULONG tag) { (void)f; (void)tag; return calloc(1, n); }
void ExFreePool(void *p) { free(p); }
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n) { return memcmp(a, b, n) ? 0 : n; }

static void model_reset(void)
{
   map(MMIO_BASE + 0x162000, 0x1000); map(MMIO_BASE + 0x181000, 0x1000); map(MMIO_BASE + 0x3d00000, 0x100000); map(MMIO_BASE + 0x89e1a000, 0x2000);
   R(0x162000) = 0x0060257f; R(0x181004) = 1; R(0x3d99108) = 0xf822f000; R(0x3d9913c) = 1; R(0x3d7e000) = 1; R(0x3d97000) = 0x80000000;
   R(0x3da0c00) = R(0x3da0c04) = 0x20000; R(0x3dc3058) = R(0x3dc4058) = 0x200; R(0x3d7e340) = 3; R(0x3d00840) = 1; R(0x3d238a0) = 0x4000;
}
static void dump(uint64_t cb, uint32_t from, uint32_t to)
{
   for (uint32_t a = from; a < to; a += 4096) {
      uint32_t *p = walk(cb, a), h = 2166136261u;
      if (!p) continue;
      for (int i = 0; i < 1024; i++) h = (h ^ p[i]) * 16777619u;
      printf("PAGE %llx %x %08x\n", (unsigned long long)cb, a, h);
   }
}

#ifdef REFERENCE
static int failed(void) { return 0; }
static uint32_t *call(ULONG code, const uint32_t *in, uint32_t n, uint32_t out)
{
   static uint32_t buf[20000];
   IRP irp = { .AssociatedIrp.SystemBuffer = buf, .sp.Parameters.DeviceIoControl = { code, n * 4, out } };
   memcpy(buf, in, n * 4);
   if (ioctl(NULL, &irp)) { printf("ioctl %x failed\n", code); exit(9); }
   return buf;
}
static void rw(ULONG code, const uint32_t (*e)[2], int n)
{
   for (int i = 0; i < n; i++) call(code, (uint32_t[]){1, 2, e[i][0], e[i][1], 0, 0}, 6, 516);
}
static void ring(const uint32_t *w, uint32_t *at, uint32_t n)
{
   for (uint32_t i = 0; i < n; i++) rw(IOC_MEM, (const uint32_t[][2]){{0x01020000 + (*at + i) * 4, w[i]}}, 1);
   *at += n;
   rw(IOC_GPURW, (const uint32_t[][2]){{0x201c, *at}}, 1);
}
static int run(void)
{
   uint32_t at = 0, none = 0;
   if (call(IOC_BOOT, &none, 0, sizeof(REPLY))[2]) return 4;
   call(IOC_HFI, perf_table, 59, sizeof(HFI_REPLY));
   call(IOC_HFI, bw_table, 160, sizeof(HFI_REPLY));
   call(IOC_HFI, (uint32_t[]){0x0040020e, 0}, 2, sizeof(HFI_REPLY));
   call(IOC_HFI, (uint32_t[]){0x0050041e, 1, 2, 0xff}, 4, sizeof(HFI_REPLY));
   call(IOC_HFI, (uint32_t[]){0x0060041e, 1, 0xff, 2}, 4, sizeof(HFI_REPLY));
   call(IOC_OOB, (uint32_t[]){0x40000000, 0x80000000}, 2, sizeof(OOB_REPLY));
   call(IOC_HFI, (uint32_t[]){0x0070010a}, 1, sizeof(HFI_REPLY));
   call(IOC_OOB, (uint32_t[]){0x80000000, 0}, 2, sizeof(OOB_REPLY));
   if (call(IOC_GPUCTX, &none, 0, 64)[0]) return 4;
   for (uint32_t i = 0; i < sizeof(gpu_regs) / sizeof(gpu_regs[0]); i++) rw(IOC_GPURW, (const uint32_t[][2]){{gpu_regs[i][0], gpu_regs[i][1]}}, 1);
   ring((uint32_t[]){0x70970001, 0x08000000, 0x70c80007, 0x84b, 3, 0x20000000, 2, 0, 0, 0}, &at, 10);
   ring((uint32_t[]){0x703d8003, 0x01010f00, 0, 0xcafe0001, 0x70100001, 0}, &at, 6);
   ring((uint32_t[]){0x70e60001, 0, 0x70460004, 0x08000031, 0x01010300, 0, 0x5ec0}, &at, 7);
   return 0;
}
#else
static int contain;
#include <sys/uio.h>
#include <unistd.h>
/* A bad physical address is an error, not a crash. */
NTSTATUS MmCopyMemory(void *to, MM_COPY_ADDRESS from, SIZE_T n, ULONG flags, SIZE_T *done)
{
   struct iovec l = {to, n}, r = {(void *)(uintptr_t)from.PhysicalAddress.QuadPart, n};
   (void)flags;
   *done = process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)n ? n : 0;
   return *done ? 0 : -1;
}
static int failed(void) { return trace.line != 0 && !contain; }
NTSTATUS read_fw(IO_STATUS_BLOCK *io, void *p, ULONG n)
{
   FILE *f = fopen(FW, "rb");
   io->Information = f ? fread(p, 1, n, f) : 0;
   if (f) fclose(f);
   return 0;
}
/* The real hash is pinned by gen.py; here only the comparison path runs. */
int BCryptHash(int a, void *s, uint32_t sn, uint8_t *in, uint32_t n, uint8_t *out, uint32_t on) { (void)a; (void)s; (void)sn; (void)in; (void)n; memcpy(out, fw_sha256, on); return 0; }
void smc(uint64_t a[8])
{
   static const uint64_t fn[] = {0x42000201, 0x42000202, 0x42000205};
   static int busy = 200; /* a start with many interrupts */
   if (busy) {
      if (a[0] != (busy == 200 ? fn[0] : 1) || a[2] != 13 || (busy != 200 && a[6] != 0x77)) { puts("BAD SMC RESUME"); exit(9); }
      busy--; a[0] = 1; a[6] = 0x77; a[1] = a[2] = 0; return;
   }
   static int refused; /* the second call: interrupted, then the secure world is busy 20 times */
   if (scm_calls == 1 && refused < 21) {
      if (a[0] != (refused == 1 ? 1 : fn[1]) || a[1] != 3 || a[2] != 13 || a[6] != (refused == 1 ? 0x55 : 0)) { puts("BAD SMC RETRY"); exit(9); }
      a[0] = refused++ ? (uint64_t)-12 : 1; a[6] = 0x55; a[1] = a[2] = a[3] = 0; return;
   }
   uint64_t want = scm_calls || a[0] != 1 ? fn[scm_calls] : 1;
   fprintf(stderr, "SMC %llx %llx %llx %llx %llx x6=%llx\n", (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)a[2], (unsigned long long)a[3], (unsigned long long)a[4], (unsigned long long)a[6]);
   if (a[0] != want || a[2] != 13 || (a[0] == 1 && a[6] != 0x77)) { puts("BAD SMC"); exit(9); }
   scm_calls++;
   a[0] = a[1] = a[2] = a[3] = 0;
}
/* What an IB can reach in the driver window of the current root. Returns the line of the first wrong page, 0 = as intended. */
static int window_closed(void)
{
#define W(x) do { if (!(x)) return __LINE__; } while (0)
#define IB(at, how) access_as(0x3dc4000, at, how)
   for (uint32_t i = 0; i < 9; i++) {
      W(!IB(SQE_IOVA + i * PG, WRITE) == (GG_PRIV >= 1) && !IB(SQE_IOVA + i * PG, WRITE | PRIV) == (GG_PRIV >= 1));
      W(IB(SQE_IOVA + i * PG, READ) && IB(SQE_IOVA + i * PG, READ | PRIV));
   }
   for (uint32_t i = 0; i < 8; i++) {
      W(!IB(RING_IOVA + i * PG, WRITE) == (GG_PRIV >= 2) && !IB(RING_IOVA + i * PG, WRITE | PRIV) == (GG_PRIV >= 2));
      W(!IB(RING_IOVA + i * PG, READ) == (GG_PRIV >= 2) && IB(RING_IOVA + i * PG, READ | PRIV));
   }
   W(!IB(SCRATCH_IOVA, WRITE) == (GG_PRIV >= 3) && !IB(SCRATCH_IOVA, READ) == (GG_PRIV >= 3) && IB(SCRATCH_IOVA, WRITE | PRIV));
   return 0;
}
#ifdef HW_MINIPORT
/* Roots, gate and containment of hw.h on the same model. */
#define USER_VA 0u
#define T(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); return 9; } } while (0)
/* A corrupted read may turn any expected result into LOST (exit 4) or BUSY (6), never into a better one. */
#define GET(call, want) do { enum hw_result g = (call); if (g != (want)) { \
   if (g == HW_LOST) { T(hw_install(0) == HW_LOST && hw_gate() == HW_LOST); return 4; } \
   T(g == HW_BUSY); return 6; } } while (0)
/* A job hangs, faults and leaves the client root in place; hw_recover ends it. */
static int recovery(struct hw_info *h)
{
   uint32_t at;
   PHYSICAL_ADDRESS any = { .QuadPart = (1ll << 40) - 1 };
   uint64_t (*t)[512] = MmAllocateContiguousMemorySpecifyCache(3 * PG, any, any, any, MmNonCached); /* L2, L3, the job */
   uint32_t *job = (uint32_t *)t[2];
   memset(t, 0, 2 * PG);
   t[0][0] = (uintptr_t)t[1] | 3;
   t[1][0] = (uintptr_t)job | GG_PTE_ATTR;
   T(hw_root_entry(2, 0, (uintptr_t)t[0]));

   for (uint32_t i = 0; i < 1024; i++) job[i] = 0xab0000 + i;
   for (int round = 0; round < 5; round++) {
      R(0x3d024a0) = USER_VA + 0x80; R(0x3d0250c) = 900; R(0x3d024a8) = 100; /* IB1: stopped at 800 */
      R(0x3d024ac) = USER_VA + 0x800; R(0x3d02510) = 2000; R(0x3d024b4) = 0; /* IB2: runs into an unmapped page */
      GET(hw_install(2), HW_OK);
      T(walk(0x3dc4000, USER_VA));
      hold = 1;
      h->wptr += 5;
      T(hw_publish(h->wptr) == HW_OK);
      R(0x3d00840) = 0x80000005;
      GET(hw_gate(), HW_BUSY);
      if (round & 1) R(0x3dc4058) = 0x202, R(0x3dc4060) = 0x1850000; /* a loop that reads a bad address */
      if (round == 4) R(0x3dc4058) = 0x202, R(0x3dc4060) = 0xd1e9d0c0; /* wild address in the driver window: bugcheck 0x116 of 2026-12-27 */
      if (round == 2) contain = 1, hw_contain();
      if (round == 3) fault_after = 0x3dc4060; /* and once more while the first is handled */
      if (!flip_at) {
         R(0x3d02444) = round ? 0xffffffff : 3u << 20;
         R(0x3d02434) = 0xabcdef;
         R(0x3d024e8) = 17;
         R(0x3d02524) = 18;
      }
#ifdef GW_DISPLAY
      struct gg_ib ib = {0x100000080ull, 900, 0};
      h->job = (struct hw_job){14000000, &ib, 1, 42, 2, 17, !round};
      if (!round) {
         int calls = registry_calls;
         hw_early(h);
         T(calls == registry_calls && !hang_unsaved && hang.early.ms == 1000 && hang.early.ib[0].words[0] == 0xab0020);
         job[32]++;
         h->job.started = 0;
      }
#endif
      GET(hw_recover(h), HW_OK);
#ifdef GW_DDR_VOTE
      T(last_writes == round); hw_save(); /* the owner of the GPU waits for no disk */
#endif
#ifdef GW_DISPLAY
      T(first_writes == 1 && first_ms == 1000 && last_writes == round + 1 && last_ms == (round ? 0 : 1000));
      if (!round) {
         T(hang.early.ib[0].words[0] == 0xab0020 && hang.late.ib[0].words[0] == 0xab0021);
         T(hang.late.ms == 2400 && hang.token == 17 && hang.slot == 2 && hang.fence == 42);
         T(hang.count == 1 && hang.ib[0].lo == 128 && hang.ib[0].hi == 1 && hang.ib[0].dwords == 900);
      } else T(!hang.early.ms && !hang.early.ib[0].words[0]);
#endif
      if (!flip_at) T(R(0x3d02440) == 0x70d3);
      T(!walk(0x3dc4000, USER_VA) && h->wptr == 23 && R(0x3d0201c) == 23 && !R(0x3d00058) && R(0x3dc4058) == 0x200 && hw_marker() == 0);
      T(tlb_flushes == flushes_at_root);
      if (!flip_at && round != 2) { /* contained: the parked root no longer reaches the job */
         T(hang.late.status[1] == 17 && hang.late.avail[1] == 18);
         T(round ? !hang.late.count : hang.late.count == 12 && hang.late.roq[11] == 0xabcdef);
         T(hang.late.ib[0].va == USER_VA + 0x80 && hang.late.ib[0].dwords == 900 && !hang.late.ib[0].from);
         for (uint32_t i = 0; i < 900; i++) T(hang.late.ib[0].words[i] == job[32+i]);
         job[32] = 0xab0020;
         T(hang.late.ib[1].from == 2000 - HANG_WORDS && !hang.late.copied[1]);
      }
      contain = 0;
      GET(hw_install(1), HW_OK);
      T(!gg_ring_reserve(h->ring, h->wptr, &h->wptr, 5, &at));
      const uint32_t w[] = {0x70460004, 0x08000031, (uint32_t)h->marker_iova, 0, 0x90 + round};
      for (int i = 0; i < 5; i++) h->ring[at + i] = w[i];
      T(hw_publish(h->wptr) == HW_OK);
      GET(hw_gate(), HW_OK);
      T(flip_at || hw_marker() == 0x90 + round);
   }
   if (flip_at) return 0;
   stuck = 1; /* the bus does not answer: no reset, LOST */
   T(hw_recover(h) == HW_LOST && trace.reset_step == 3 && hw_gate() == HW_LOST && hw_publish(1) == HW_LOST);
   return 0;
}
/* The next image of the same boot: every static of the driver starts again, hardware and hidden RAM stay. */
static enum hw_result next_image(void)
{
   up = lost = retired = 0;
   memset((void *)m, 0, sizeof(m));
   keep_mem = ctx_mem = NULL, hfi_mem = NULL, ctx_pa = 0;
   long before = writes;
   enum hw_result r = hw_fresh();
   if (writes != before) { puts("hw_fresh WROTE A REGISTER"); exit(9); }
   return r;
}
/* A job of client root 1, as the executor sends it. */
static int one_job(struct hw_info *h, uint32_t token)
{
   uint32_t at;
   GET(hw_install(1), HW_OK);
   T(!gg_ring_reserve(h->ring, h->wptr, &h->wptr, 5, &at));
   const uint32_t w[] = {0x70460004, 0x08000031, (uint32_t)h->marker_iova, 0, token};
   for (int i = 0; i < 5; i++) h->ring[at + i] = w[i];
   T(hw_publish(h->wptr) == HW_OK);
   GET(hw_gate(), HW_OK);
   T(flip_at || hw_marker() == token);
   return 0;
}
static int second(struct hw_info *h)
{
   uint64_t table = ((uint64_t *)ctx_mem)[8] & ~4095ull;
   GET(hw_install(1), HW_OK);
   T(walk(0x3dc4000, USER_VA));
   const char *mode = getenv("SECOND");
   if (*mode != 'o') { /* a job that never ends */
      hold = 1;
      h->wptr += 5;
      T(hw_publish(h->wptr) == HW_OK);
      R(0x3d00840) = 0x80000005, contain = 1;
      stuck = *mode == 's'; /* and a bus that does not answer: contained, nothing promised */
      hw_retire(h);
      T(lost && !walk(0x3dc4000, USER_VA) && retired == !stuck);
      R(0x3d00840) = 1;
      T(next_image() == (stuck ? HW_LOST : HW_BUSY));
      return 0;
   }
   contain = 1; /* after a failed check it still writes the park root */
   hw_retire(h);
   if (flip_at && !retired) { T(lost && hw_gate() == HW_LOST); return 4; }
   T(retired && lost && !walk(0x3dc4000, USER_VA) && walk(0x3dc4000, 0xc1020000) == h->ring);
   for (uint32_t s = 0; s < HW_SLOTS; s++) T(!((uint64_t *)ctx_mem)[s * 8] && !((uint64_t *)ctx_mem)[s * 8 + 1]);
   T(tlb_flushes == flushes_at_root && hw_install(0) == HW_LOST && hw_publish(1) == HW_LOST);
   T(hw_root_entry(1, 0, 0x1000) && !((uint64_t *)ctx_mem)[8]); /* late VidMm calls change nothing */
   contain = 0;
   enum hw_result r = next_image();
   T(r == HW_LOST || r == HW_BUSY); /* never a second cold start, whatever a read says */
   if (r == HW_LOST) { T(flip_at); return 4; }
   T(!trace.line);
   for (int round = 0; round < 3; round++) { /* stop and start again, three times */
      struct hw_info g;
      contain = flip_at != 0;
      if (hw_resume(&g) != HW_OK) { T(flip_at && lost); return 4; }
      T(g.ring == h->ring && g.marker_iova == h->marker_iova && g.stamps == h->stamps && g.wptr == 23 && up && !lost && !((struct keep *)keep_mem)->magic);
      T(!walk(0x3dc4000, USER_VA) && hw_root_entry(1, 0, table));
      int bad = one_job(&g, 0x50 + round);
      if (bad) return bad;
      contain = 1;
      hw_retire(h);
      if (!retired) { T(flip_at && lost); return 4; }
      contain = 0;
      r = next_image();
      if (r != HW_BUSY) { T(flip_at && r == HW_LOST); return 4; }
   }
   if (flip_at) return 0;
   struct { uint32_t *at, v; } bad[] = {
      {(uint32_t *)(KEEP_PA + K_CTX * PG + P_SQE * PG + 64), 1}, {(uint32_t *)(KEEP_PA + PG), 1}, {(uint32_t *)KEEP_PA, 0},
      {phys(0x3dc4020), 0x1000}, {phys(0x3dc3020), 0x1000}, {phys(0x3d7e070), 0}, {phys(0x3dc4058), 0x202}, {phys(0x3d0201c), 1}, {phys(0x162000), 0} };
   for (uint32_t i = 0; i < ARRAYSIZE(bad); i++) {
      uint32_t old = *bad[i].at;
      *bad[i].at = bad[i].v;
      T(next_image() == HW_LOST && trace.second == 2 && trace.line);
      *bad[i].at = old;
   }
   T(next_image() == HW_BUSY);
   stuck = contain = 1; /* the reset fails: LOST, and the next image does not try */
   struct hw_info g;
   T(hw_resume(&g) == HW_LOST && lost && hw_publish(1) == HW_LOST);
   stuck = 0, R(0x3d02020) = 1, hold = 0;
   T(next_image() == HW_LOST && trace.second == 2);
   hw_release();
   T(!keep_mem && !m[0] && !up && hw_marker() == 0);
   contain = 0;
   /* A warm reset: the RAM still holds the mark, the hardware is cold. */
   R(0x3d7e000) = 1; R(0x3d7e070) = 0; R(0x3d7e340) = 3; R(0x3d97000) = 0x80000000; R(0x162000) &= ~(1u << 16);
   R(0x3d99318) = R(0x3d9931c) = R(0x3d993ec) = R(0x3d993f0) = R(0x3d9e0e4) = 0;
   T(next_image() == HW_OK);
   return 0;
}
#ifdef GW_DDR_VOTE
static int voted(uint32_t before, uint32_t index) { return hfis == before + 1 && (hfi_last[0] & 0xfffff) == 0x41e && hfi_last[0] >> 28 == 1 && hfi_last[1] == 1 && hfi_last[2] == 0xff && hfi_last[3] == index && hw_ddr.set == index && !hw_ddr.result; }
static int at_level(uint32_t perf, uint32_t bus, uint32_t set) { return gmu_level[0] == perf && gmu_level[1] == bus && hw_ddr.set == set && !hw_ddr.result; }
static int timed_job(struct hw_info *h, uint32_t ticks) { int bad = hw_publish(h->wptr) != HW_OK; gx_ticks += ticks; return !bad && hw_gate() == HW_OK; }
static int clock_test(struct hw_info *h)
{
   GET(hw_park(), HW_OK);
   T(!hw_clock.samples); /* a new level begins a new measurement */
   gx_mhz = 500; gx_ticks = 0xffffff00u; /* the low word wraps */
   T(timed_job(h, 19200) && hw_clock.samples == 1 && hw_clock.last >= 499 && hw_clock.last <= 501);
   T(hw_gate() == HW_OK && hw_clock.samples == 1); /* once per job */
   for (int i = 0; i < 4; i++) T(timed_job(h, 4800)); /* short jobs add up */
   T(hw_clock.samples == 2 && timed_job(h, 1000) && hw_clock.samples == 2); /* too short to say anything */
   gx_mhz = 345; T(timed_job(h, 38400) && hw_clock.samples == 3 && hw_clock.low >= 344 && hw_clock.low <= 346 && hw_clock.high >= 499 && hw_clock.high <= 501);
   gx_steal = 600; T(timed_job(h, 38400) && hw_clock.samples == 3); gx_steal = 0; /* interrupted between the two counters: dropped */
   uint32_t w = writes;
   T(hw_ddr_vote(2) == HW_OK); w = writes; T(timed_job(h, 38400) && writes == w + 1 && hw_ddr.set == 2); /* at 2 only the doorbell */
   T(hw_ddr_vote(5) == HW_OK && !hw_clock.samples);
   return 0;
}
/* The fixed 295 MHz trial: one message per step, the bus never above 2 on the way. */
static int trial_295(struct hw_info *h)
{
   volatile uint32_t *q = hfi_mem, *mq = q + 18;
   T(hw_ddr_vote(2) == HW_OK && at_level(2, 2, 2));
   uint32_t n = hfis;
   T(hw_ddr_vote(HW_345) == HW_OK && hfis == n + 1 && at_level(2, 2, HW_345) && hfi_last[2] == 2 && hfi_last[3] == 0xff && !hw_clock.samples);
   gx_mhz = 345; T(timed_job(h, 19200) && hw_clock.samples == 1 && hw_clock.last >= 344 && hw_clock.last <= 346);
   n = hfis; T(hw_ddr_vote(2) == HW_OK && hfis == n + 1 && at_level(2, 2, 2) && hfi_last[2] == 2);
   n = hfis; T(hw_ddr_vote(HW_295) == HW_OK && hfis == n + 1 && at_level(1, 2, HW_295) && hfi_last[2] == 1 && hfi_last[3] == 0xff && !hw_clock.samples);
   T(hw_ddr_vote(HW_295) == HW_OK && hfis == n + 1);
   gx_mhz = 295; T(timed_job(h, 19200) && hw_clock.samples == 1 && hw_clock.last >= 294 && hw_clock.last <= 296);
   n = hfis; T(hw_ddr_vote(HW_345) == HW_OK && hfis == n + 1 && at_level(2, 2, HW_345));
   T(hw_ddr_vote(HW_295) == HW_OK && at_level(1, 2, HW_295));
   n = hfis; T(hw_ddr_vote(2) == HW_OK && hfis == n + 1 && at_level(2, 2, 2));
   T(hw_ddr_vote(HW_295 + 1) == HW_OK && hw_ddr_vote(HW_345 - 1) == HW_OK && hfis == n + 1); /* only these two */
   /* mixed with the older levels: always through 2 */
   T(hw_ddr_vote(5) == HW_OK); n = hfis; T(hw_ddr_vote(HW_295) == HW_OK && hfis == n + 3 && at_level(1, 2, HW_295));
   n = hfis; T(hw_ddr_vote(4) == HW_OK && hfis == n + 2 && at_level(2, 4, 4));
   n = hfis; T(hw_ddr_vote(HW_295) == HW_OK && hfis == n + 2 && at_level(1, 2, HW_295));
   n = hfis; T(hw_ddr_vote(5) == HW_OK && hfis == n + 3 && at_level(3, 4, 5));
   T(hw_ddr_vote(HW_295) == HW_OK);
   /* no way back from 295: LOST, not taken for 345 */
   uint32_t w = mq[11]; mq[11] = (w + 4) % 0x400; n = hfis;
   T(hw_ddr_vote(HW_345) == HW_OK && !lost && hfis == n && hw_ddr.set == HW_295 && hw_ddr.result == HW_DDR_REFUSED); /* no harm: it stays there */
   T(hw_ddr_vote(4) == HW_OK && hw_ddr_vote(5) == HW_OK && !lost && hfis == n && hw_ddr.set == HW_295); /* and never goes up from there */
   mq[11] = w, hfi_mem = q, trace.line = 0;
   /* the GMU says nothing: 295 or 345, the GPU goes on, nothing is sent again, and a reset still works */
   uint32_t c10 = q[16], c11 = q[17];
   mute = 2; n = hfis; T(hw_ddr_vote(HW_345) == HW_OK && !lost && hfis == n + 1 && hw_ddr.set == HW_295 && hw_ddr.result == HW_DDR_FAILED && hw_ddr.line && !trace.line);
   T(hw_ddr_vote(HW_345) == HW_OK && hw_ddr_vote(2) == HW_OK && !lost && hfis == n + 1); mute = 0;
   { int bad = one_job(h, 0x25); if (bad) return bad; }
   GET(hw_recover(h), HW_OK); T(hfis == n + 1 && !lost);
   { int bad = one_job(h, 0x26); if (bad) return bad; }
   GET(hw_park(), HW_OK);
   q[16] = c10, q[17] = c11, hfi_mem = q, mq[10] = mq[11], trace.line = 0; R(0x3d7e648) &= ~1u;
   T(hw_ddr_vote(2) == HW_OK && at_level(2, 2, 2) && hw_ddr_vote(HW_295) == HW_OK && at_level(1, 2, HW_295));
   hw_meter = 0; T(timed_job(h, 19200) && !hw_clock.samples); hw_meter = 1; /* the normal state is not measured */
   /* a hung job at 295: back at 345 before the reset touches the GPU */
   GET(hw_install(1), HW_OK);
   hold = 1; h->wptr += 5;
   T(hw_publish(h->wptr) == HW_OK);
   R(0x3d00840) = 0x80000005;
   n = hfis; T(hw_ddr_vote(2) == HW_BUSY && hfis == n && hw_ddr.set == HW_295);
   reset_level = 0;
   GET(hw_recover(h), HW_OK);
   T(hfis == n + 1 && at_level(2, 2, 2) && reset_level == 2);
   int bad = one_job(h, 0x24); if (bad) return bad;
   GET(hw_park(), HW_OK);
   gx_mhz = 345;
   return 0;
}
static int votes(struct hw_info *h)
{
   volatile uint32_t *q = hfi_mem;
   uint32_t n = hfis, tries;
   static const uint32_t none[] = {2, 0, 1, 7, 6, 8, 0xff, 0xffffffff};
   hw_meter = 1;
   for (int i = 0; i < 8; i++) T(hw_ddr_vote(none[i]) == HW_OK && hfis == n && !hw_ddr.n); /* already at 2 */
   for (int i = 0; i < 300; i++) { /* the queue wraps */
      n = hfis; T(hw_ddr_vote(3 + (i & 1)) == HW_OK && voted(n, 3 + (i & 1)));
   }
   n = hfis; T(hw_ddr_vote(7) == HW_OK && voted(n, 2)); /* refused values go back to normal */
   n = hfis; T(hw_ddr_vote(4) == HW_OK && voted(n, 4));
   /* 500 MHz: the bus first on the way up and last on the way down, one message each */
   n = hfis; T(hw_ddr_vote(2) == HW_OK && voted(n, 2));
   n = hfis; T(hw_ddr_vote(5) == HW_OK && hfis == n + 2 && at_level(3, 4, 5) && hfi_last[2] == 3 && hfi_last[3] == 0xff);
   T(hw_ddr_vote(5) == HW_OK && hfis == n + 2);
   n = hfis; T(hw_ddr_vote(2) == HW_OK && hfis == n + 2 && at_level(2, 2, 2) && hfi_last[3] == 2);
   T(hw_ddr_vote(3) == HW_OK); n = hfis; T(hw_ddr_vote(5) == HW_OK && hfis == n + 2 && at_level(3, 4, 5));
   n = hfis; T(hw_ddr_vote(4) == HW_OK && hfis == n + 1 && at_level(2, 4, 4) && hfi_last[2] == 2);
   n = hfis; T(hw_ddr_vote(5) == HW_OK && hfis == n + 1 && at_level(3, 4, 5));
   n = hfis; T(hw_ddr_vote(3) == HW_OK && hfis == n + 2 && at_level(2, 3, 3));
   int bad = trial_295(h); if (bad) return bad;
   T(hw_ddr_vote(5) == HW_OK);
   bad = clock_test(h); if (bad) return bad;
   /* a hung job at 500 MHz: down before the reset touches the GPU */
   GET(hw_install(1), HW_OK);
   hold = 1; h->wptr += 5;
   T(hw_publish(h->wptr) == HW_OK);
   R(0x3d00840) = 0x80000005;
   n = hfis; T(hw_ddr_vote(2) == HW_BUSY && hfis == n && hw_ddr.set == 5);
   reset_level = 0;
   GET(hw_recover(h), HW_OK);
   T(hfis == n + 2 && at_level(2, 2, 2) && reset_level == 2);
   bad = one_job(h, 0x20); if (bad) return bad;
   GET(hw_park(), HW_OK);
   T(hw_ddr_vote(4) == HW_OK);
   /* a job runs: nothing is sent, also not back; the reset that ends it puts 2 back */
   GET(hw_install(1), HW_OK);
   hold = 1; h->wptr += 5;
   T(hw_publish(h->wptr) == HW_OK);
   R(0x3d00840) = 0x80000005;
   n = hfis; T(hw_ddr_vote(3) == HW_BUSY && hw_ddr_vote(2) == HW_BUSY && hfis == n && hw_ddr.set == 4 && !lost);
   GET(hw_recover(h), HW_OK);
   T(voted(n, 2));
   bad = one_job(h, 0x21); if (bad) return bad;
   GET(hw_park(), HW_OK);
   n = hfis; GET(hw_recover(h), HW_OK); T(hfis == n); /* at 2: a reset sends nothing */
   /* stop, then the next image of the same boot */
   T(hw_ddr_vote(4) == HW_OK); n = hfis;
   contain = 1; hw_retire(h); contain = 0;
   T(retired && voted(n, 2));
   T(next_image() == HW_BUSY && !hfi_mem);
   struct hw_info g;
   T(hw_resume(&g) == HW_OK && hfi_mem == q);
   n = hfis; T(hw_ddr_vote(4) == HW_OK && voted(n, 4) && hw_ddr_vote(2) == HW_OK);
   /* something unexpected waits in the queue: nothing is sent any more, the GPU goes on */
   volatile uint32_t *mq = q + 18; uint32_t w = mq[11];
   mq[11] = (w + 4) % 0x400; n = hfis; tries = hw_ddr.n;
   T(hw_ddr_vote(4) == HW_OK && hfis == n && hw_ddr.n == tries + 1 && hw_ddr.result == HW_DDR_REFUSED && hw_ddr.set == 2 && !lost);
   mq[11] = w; T(hw_ddr_vote(4) == HW_OK && hfis == n);
   hfi_mem = q; R(0x3d7e648) |= 1; T(hw_ddr_vote(4) == HW_OK && hfis == n && !lost);
   R(0x3d7e648) &= ~1u; hfi_mem = q;
   bad = one_job(&g, 0x22); if (bad) return bad;
   /* the reset cannot put it back: the GPU still comes back, and nothing is ever sent again */
   GET(hw_park(), HW_OK);
   T(hw_ddr_vote(4) == HW_OK); n = hfis;
   uint32_t c10 = q[16], c11 = q[17];
   mute = contain = 1;
   T(hw_recover(&g) == HW_LOST && hfis == n + 1 && hw_ddr.result == HW_DDR_FAILED && !hw_ddr.set && hw_ddr.line && lost);
   T(hw_ddr_vote(2) == HW_LOST && hfis == n + 1);
   /* above 2 with a message nobody asked for: no way down, so LOST */
   q[16] = c10, q[17] = c11, hfi_mem = q, hw_ddr.set = 4, lost = 0, trace.line = 0, mute = 0;
   w = mq[11], mq[11] = (w + 4) % 0x400; n = hfis;
   T(hw_ddr_vote(2) == HW_LOST && lost && hfis == n && hw_ddr.result == HW_DDR_REFUSED && hw_ddr.set == 4);
   mq[11] = w, lost = 0, hw_ddr.set = 2, hfi_mem = q;
   bad = one_job(&g, 0x23); if (bad) return bad;
   GET(hw_park(), HW_OK);
   /* no answer to a vote: LOST */
   q[16] = c10, q[17] = c11, hfi_mem = q, hw_ddr.set = 2, mute = 2;
   n = hfis; T(hw_ddr_vote(4) == HW_LOST && lost && hfis == n + 1 && hw_ddr.result == HW_DDR_FAILED && hw_ddr.line && !hw_ddr.set);
   T(hw_ddr_vote(2) == HW_LOST && hw_publish(1) == HW_LOST);
   T(hw_recover(&g) == HW_LOST && hfis == n + 1 && lost); /* the reset works, the level stays unknown */
   /* an answer that is no acknowledgement proves nothing, and no job follows */
   q[16] = c10, q[17] = c11, hfi_mem = q, hw_ddr.set = 2, mute = 0, lost = 0, trace.line = 0; mq[10] = mq[11]; R(0x3d7e648) &= ~1u; ack_type = 2;
   n = hfis; T(hw_ddr_vote(4) == HW_LOST && lost && hfis == n + 1 && !hw_ddr.set);
   ack_type = 1;
   /* a GMU that is really gone: the reset says LOST */
   R(0x3d7e070) = 0; T(hw_recover(&g) == HW_LOST && hfis == n + 1);
   return 0;
}
#endif
#ifdef GW_DDR_VOTE
/* hw_stop on a GPU with an endless job. The GMU answers nothing from the start. */
static int stops(struct hw_info *h)
{
   const char *how = getenv("STOP");
#define is(s) (!strcmp(how, s))
   if (is("raised")) { /* driver stop at level 4, endless job, slow clock tick: the job and the level end soon */
      GET(hw_install(1), HW_OK);
      T(hw_ddr_vote(4) == HW_OK);
      hold = 1; h->wptr += 5;
      T(hw_publish(h->wptr) == HW_OK);
      R(0x3d00840) = 0x80000005, contain = 1, clock_tick = 156250;
      unsigned long long from = clock_now;
      hw_retire(h);
      T(hw_ddr.set == 2 && retired && clock_now - from < 20000000);
      return 0;
   }
   if (is("late")) { /* the CP is dead after the reset: hw_recover ends in time, however slow the clock tick */
      GET(hw_install(1), HW_OK);
      R(0x3d00840) = 0x80000005, hold = 1, contain = 1, cp_dead = 1, clock_tick = 156250;
      unsigned long long from = clock_now;
      T(hw_recover(h) == HW_LOST && trace.reset_step >= 7 && clock_now - from < 13000000 && !recover_until);
      return 0;
   }
   GET(hw_install(1), HW_OK);
   if (is("unborn")) { /* the CP never takes the job */
      hold = 1;
      T(!hw_hang(h));
      return 0;
   }
   if (is("live")) { /* the driver's own endless job: runs from the park root, without a client */
      T(hw_hang(h) && hold && hw_gate() == HW_BUSY && R(0x3dc4020) == (uint32_t)ctx_pa);
      T(!hw_hang(h)); /* not on top of a job */
   } else {
      hold = 1; h->wptr += 5;
      T(hw_publish(h->wptr) == HW_OK);
      R(0x3d00840) = 0x80000005;
   }
   mute = contain = stuck = 1;
   uint32_t n = hfis, want = HW_STOP_CX | HW_STOP_HELD | HW_STOP_WAS_ON | HW_STOP_CLOCKED | HW_STOP_GX_HALT | HW_STOP_CX_HALT | HW_STOP_STAYED;
   int off = 1;
   if (is("gxhalt")) gx_deaf = 1, want &= ~HW_STOP_GX_HALT;
   if (is("cxhalt")) cx_deaf = 1, want &= ~HW_STOP_CX_HALT;
   if (is("switch")) gx_stuck = 1, off = 0;
   if (is("back")) gx_back = 40, off = 0;
   if (is("gmu")) gmu_free = 1, want &= ~(HW_STOP_HELD | HW_STOP_CLOCKED | HW_STOP_GX_HALT), off = 0;
   if (is("clock")) R(0x3d7e340) = 2, want &= ~(HW_STOP_CLOCKED | HW_STOP_GX_HALT);
   if (is("cx")) no_power = 1, R(0x3d9913c) = 0, want = HW_STOP_WAS_ON, off = 0;
   if (is("already")) R(0x3d9905c) = 0x0022f001, want &= ~(HW_STOP_WAS_ON | HW_STOP_CLOCKED | HW_STOP_GX_HALT);
   if (!off) want &= ~HW_STOP_STAYED;
   fprintf(stderr, "before stop %ld\n", reads);
   if (is("retire")) hw_retire(h);
   else if (is("recover")) { T(hw_recover(h) == HW_LOST); hw_contain(); hw_stop(0); }
   else if (is("open")) { gx_stuck = 1, off = 0, want &= ~HW_STOP_STAYED, R(0x3d97000) = 0x80000000; hw_contain(); T(bugs == 1); bugs = 0; } /* root not switched */
   else { hw_contain(); lost = 0; hw_stop(is("test") || is("live")); }
   T(!bugs);
   if (!flip_at) {
      T(hw_stopped.result == (off ? HW_STOP_OFF : HW_STOP_UNPROVEN) && hw_stopped.was == want && hw_stopped.step == 8 && hfis == n);
      T(is("already") || is("cx") || is("clock") || is("gmu") || hw_stopped.busy == 0x80000005);
      T(cuts == !is("already") && (is("already") || R(0x3d99504) & 1));
   }
   if (hw_stopped.result == HW_STOP_OFF) T(!(R(0x3d9905c) >> 31) && R(0x3d7e000) == 1); /* never a false "off", also with a corrupted read */
   T(lost && !retired);
   long w = writes;
   T(hw_stop(0) == (hw_stopped.result == HW_STOP_OFF) && writes == w); /* once */
   no_power = 0;
   T(hw_gate() == HW_LOST && hw_install(0) == HW_LOST && hw_publish(1) == HW_LOST && hw_ddr_vote(2) == HW_LOST && hw_recover(h) == HW_LOST);
   hw_contain(); hw_retire(h);
   T(!retired && next_image() == HW_LOST && hfis == n && (flip_at || cuts == !is("already")));
   return 0;
}
#endif
static int run(void)
{
   uint64_t (*tables)[512]; /* two processes: L2, L3 */
   struct hw_info h;
   uint32_t at;

   T(hw_install(0) == HW_LOST && hw_gate() == HW_LOST && hw_marker() == 0 && hw_publish(1) == HW_LOST && !hw_root_entry(1, 0, 0x1000)); /* before start: no MMIO through NULL maps */
   if (hw_fresh() != HW_OK) return 3;
   enum hw_result r = hw_start(&h, gg_shell_stopping);
   fprintf(stderr, "result %d stage %u line %u got %x want %x wptr %x scm %u\n", r, h.stage, trace.line, trace.got, trace.want, h.wptr, scm_calls);
   if (r != HW_OK) return r == HW_LOST ? 4 : 3;
   T(h.stage == S_SECURE_EXIT && h.wptr == 0x17 && h.ring && h.marker_iova == 0xc1010200);
#ifdef GW_DISPLAY
   uint64_t pages[] = {0x900000, 0x1000000};
   T(!hw_copy_map(pages, 2, 0xb8000000, 65536) && !walk(0x3dc4000, HW_COPY_SRC));
   pages[1] = 0x901000;
   T(hw_copy_map(pages, 2, 0xb8000000, 0xca0000));
   static uint32_t data[15360]={99}, code[1]={42};
   hw_colour(code,4,data);
   GET(hw_park(), HW_OK);
   T(*need_as(0x3dc4000, HW_COLOUR, READ)==42 && *need_as(0x3dc4000, HW_COLOUR+4096, READ)==99);
   T(!access_as(0x3dc4000, HW_COLOUR, WRITE) && !access_as(0x3dc4000, HW_COLOUR+65535, PRIV|WRITE));
   T(walk(0x3dc4000, HW_COPY_SRC + 4096) == (void *)0x901000000ull);
   T(access_as(0x3dc4000, HW_COPY_SRC, READ) && !access_as(0x3dc4000, HW_COPY_SRC, PRIV | WRITE)); /* the blitter need not be privileged */
   T(access_as(0x3dc4000, HW_COPY_DST + 0xc9ffff, WRITE) == (void *)0xb8c9ffff);
   T(!walk(0x3dc4000, HW_COPY_DST + 0xca0000));
   GET(hw_install(1), HW_OK);
   T(!walk(0x3dc4000, HW_COPY_SRC) && !walk(0x3dc4000, HW_COPY_DST) && !walk(0x3dc4000, HW_COLOUR));
   GET(hw_park(), HW_OK);
   h.job.ibs = &(struct gg_ib){0};
   GET(hw_recover(&h), HW_OK);
   T(!hang_unsaved && !hang.version && !first_writes && !last_writes);
   h.job.ibs = NULL;
   T(hw_copy_unmap() && !walk(0x3dc4000, HW_COPY_SRC) && !walk(0x3dc4000, HW_COPY_DST) && !walk(0x3dc4000, HW_COLOUR));
   T(!hw_copy_map(pages, 2, 0xb8ca1000, 0xca0000));
#ifdef GW_FLIP_SWAP
   for (uint64_t slot = 0xb8ca0000; slot <= 0xb99e0000; slot += 0xd40000) {
      T(hw_copy_map(pages, 2, slot, 0xca0000));
      GET(hw_park(), HW_OK);
      T(walk(0x3dc4000, HW_COPY_DST) == (void *)slot && walk(0x3dc4000, HW_COPY_DST + 0xc9ffff) == (void *)(slot + 0xc9ffff) && !walk(0x3dc4000, HW_COPY_DST + 0xca0000));
      T(hw_copy_unmap() && !walk(0x3dc4000, HW_COPY_DST));
   }
#else
   T(!hw_copy_map(pages, 2, 0xb8ca0000, 0xca0000));
#endif
   persist();
   T(trace_deferred);
   hw_copy_end();
#ifdef GW_DDR_VOTE
   T(trace_deferred); hw_save(); /* not on the thread that owns the GPU */
   {
      int l = last_writes, f = first_writes;
      hang.token = 76; hang_unsaved = trace_deferred = 1;
      HANG_WRITE(); hw_save(); T(last_writes == l && first_writes == f && hang_unsaved && trace_deferred); /* half written */
      HANG_WRITE(); hang_again = 1; hw_save(); T(last_writes == l + 1 && saved_token == 76 && hang_unsaved && trace_deferred);
      hw_save(); T(last_writes == l + 2 && saved_token == 77 && !hang_unsaved && !trace_deferred);
      saving = 1; trace_deferred = 1; hw_save(); T(trace_deferred); saving = 0; hw_save();
      first_writes = last_writes = hang_saved = 0; memset(&hang, 0, sizeof(hang)); /* the rounds below count from here */
   }
#endif
   T(!trace_deferred);
#endif
   PHYSICAL_ADDRESS any = { .QuadPart = (1ll << 40) - 1 };
   tables = MmAllocateContiguousMemorySpecifyCache(4 * PG, any, any, any, MmNonCached);
   memset(tables, 0, 4 * PG);
   for (int p = 0; p < 2; p++) {
      tables[p * 2][0] = (uintptr_t)tables[p * 2 + 1] | 3;
      tables[p * 2 + 1][0] = 0x900000000ull + p * PG | GG_PTE_ATTR;
      hw_tables_written(tables, 4 * PG);
      T(hw_root_entry(p + 1, 0, (uintptr_t)tables[p * 2]));
   }
   T(!hw_root_entry(0, 1, 0x1000) && !hw_root_entry(HW_SLOTS, 1, 0x1000) && !hw_root_entry(1, 2, 0x1000) && !hw_root_entry(1, 3, 0x1000));
   T(!hw_root_entry(1, 1, 0x1001) && !hw_root_entry(1, 1, 1ull << 36));
   GET(hw_install(HW_SLOTS - 1), HW_OK); /* a process without any table can still fetch the ring */
   T(walk(0x3dc4000, 0xc1020000) == h.ring);
   T(!walk(0x3dc4000, USER_VA));
   T(!window_closed());
   for (uint32_t p = 0; p < 2; p++) {
      GET(hw_install(p + 1), HW_OK);
      T(access_as(0x3dc4000, USER_VA, WRITE) == (void *)(0x900000000ull + p * PG));
      T(!window_closed());
      T(walk(0x3dc4000, 0xc1020000) == h.ring);
      T(tlb_flushes == flushes_at_root); /* flushed after the last root change */
      T(!gg_ring_reserve(h.ring, h.wptr, &h.wptr, 5, &at));
      const uint32_t w[] = {0x70460004, 0x08000031, (uint32_t)h.marker_iova, 0, 0x77 + p};
      for (int i = 0; i < 5; i++) h.ring[at + i] = w[i];
      hold = 1; /* the CP is slow: marker forged, job not done */
      *scratch(FENCE_AT) = 0x77 + p;
      T(hw_publish(h.wptr) == HW_OK);
      T(hw_marker() == 0x77 + p);
      GET(hw_gate(), HW_BUSY);
      GET(hw_install(0), HW_BUSY);
      T(walk(0x3dc4000, USER_VA));
      hold = 0;
      cp_run(h.wptr);
      GET(hw_gate(), HW_OK);
      GET(hw_park(), HW_OK);
      T(!walk(0x3dc4000, USER_VA) && walk(0x3dc4000, 0xc1020000) == h.ring);
   }
   if (getenv("RECOVER")) return recovery(&h);
   if (getenv("SECOND")) return second(&h);
#ifdef GW_DDR_VOTE
   if (getenv("VOTE")) return votes(&h);
   if (getenv("STOP")) return stops(&h);
#endif
   T(hw_root_entry(1, 0, 0));
   R(0x3d00804) = 1u << 20; /* raised by a client: ignored */
   GET(hw_gate(), HW_OK);
   GET(hw_install(1), HW_OK);
   T(!walk(0x3dc4000, USER_VA));
   GET(hw_install(2), HW_OK);
   R(0x3dc4058) = 0x202, R(0x3dc4060) = 0x2530000; /* a client reads a page it has freed: the job is done, the GPU goes on */
   GET(hw_gate(), HW_OK);
   T(hw_fault.count == 1 && (flip_at || hw_fault.va == 0x2530000) && R(0x3dc4058) == 0x200);
   R(0x3d02018) ^= 1;
   R(0x3dc4058) = 0x80000208;
   GET(hw_gate(), HW_BUSY);
   T(hw_fault.count == 2 && R(0x3dc4058) == 0x200);
   /* HUPCF: the job runs on after a fault, so the next one can come at any point of the gate. */
   T((R(0x3dc4000) & 0x180) == 0x100);
   fault_after = 0x3dc4058; /* CP busy: after the fault check, before the idle check */
   GET(hw_gate(), HW_BUSY);
   GET(hw_gate(), HW_BUSY);
   T(flip_at || (hw_fault.count == 3 && R(0x3dc4058) == 0x200));
   R(0x3d02018) ^= 1;
   fault_after = 0x3dc4058; /* the last fault of the job, then idle */
   GET(hw_gate(), HW_OK);
   T(flip_at || (hw_fault.count == 4 && R(0x3dc4058) == 0x200));
   R(0x3dc4058) = 0x202, fault_after = 0x3dc4068; /* a second fault between reading the first and clearing it: MULTI must not stay */
   GET(hw_gate(), HW_OK);
   T(flip_at || (hw_fault.count == 5 && R(0x3dc4058) == 0x200));
   R(0x3d02018) ^= 1;
   fault_after = 0;
   R(0x3dc4058) = 0x202, R(0x3dc4060) = 0xc1020000; /* fault in the driver window and the CP stuck: not a slow job */
   GET(hw_gate(), HW_LOST);
   T(hw_install(1) == HW_LOST && hw_park() == HW_LOST);
   uint32_t wptr = R(0x3d0201c);
   T(hw_publish(1) == HW_LOST);
   T(R(0x3d0201c) == wptr && walk(0x3dc4000, USER_VA));
   contain = 1;
   hw_contain();
   T(hw_install(0) == HW_LOST);
   return walk(0x3dc4000, USER_VA) ? 4 : 0; /* best effort: refuses when the vote does not read as held */
}
#else
static int run(void)
{
   struct gg_core c = { .ops = &gg_hw_ops };
   uint32_t stage = 0, wptr = 0;
   int wrote = 0;
   uint32_t reason = gg_hw_start(&c, &stage, &wrote, &wptr);
   fprintf(stderr, "reason %u stage %u line %u got %x want %x wptr %x scm %u\n", reason, stage, trace.line, trace.got, trace.want, wptr, scm_calls);
   if (reason) return wrote ? 4 : 3;
   if (stage != S_SECURE_EXIT || wptr != 0x17 || scm_calls != 3 ) return 9;
   static struct fw fw; IO_STATUS_BLOCK io;
   read_fw(&io, &fw, sizeof(fw));
   if (memcmp(phys(ZAP_PA), fw.zap_image, ZAP_SIZE) || memcmp((void *)0xf0000000, fw.zap_meta, PG)) return 9;
   /* Client heap: the core's PTE hook must translate the first and last page. */
   gg_hw_ops.set_pte(NULL, 0, 0x900000000ull | GG_PTE_ATTR);
   gg_hw_ops.set_pte(NULL, GG_HEAP_PAGES - 1, 0x900001000ull | GG_PTE_ATTR);
   if (window_closed()) return 9;
   if (access_as(0x3dc4000, GG_VA_START, WRITE) != (void *)0x900000000ull || walk(0x3dc4000, GG_VA_START + GG_VA_SIZE - PG) != (void *)0x900001000ull) return 9;
   if (walk(0x3dc4000, RING_IOVA) != c.ring || (WINDOW && walk(0x3dc4000, RING_IOVA - WINDOW))) return 9; /* E3: nothing left at the old address */
   if (!flip_at && (trace.probe[2] != 0x80800000 || trace.probe[3] != 0x27)) return 9; /* recorded only: a corrupted read is no failure */
   gg_hw_ops.set_pte(NULL, 0, 0);
   gg_hw_ops.set_pte(NULL, GG_HEAP_PAGES - 1, 0);
#ifdef GG_RESET
   struct gg_reset_out o = {0};
   c.wptr = wptr;
   for (int round = 0; round < 2; round++)
      for (uint32_t op = GG_RESET_OOB; op <= GG_RESET_HUNG; op++) {
         if (op == GG_RESET_HUNG) { /* the CP sits in a job */
            hold = 1;
            c.wptr += 5;
            gg_hw_ops.publish(NULL, c.wptr);
            R(0x3d00840) = 0x80000005;
         }
         if (!gg_hw_reset(&c, &o, op)) { fprintf(stderr, "reset op %u line %u got %x want %x\n", op, o.line, o.got, o.want); return 4; }
         if (R(0x3d00058) || (op >= GG_RESET_IDLE && c.wptr != 23) || R(0x3d0201c) != c.wptr || R(0x3dc4058) != 0x200) return 9;
         const uint32_t w[] = {0x70460004, 0x08000031, (uint32_t)c.marker_iova, 0, 0x90 + op}; /* the next job runs */
         for (int i = 0; i < 5; i++) c.ring[c.wptr + i] = w[i];
         c.wptr += 5;
         gg_hw_ops.publish(NULL, c.wptr);
         if (!flip_at && (gg_hw_ops.marker(NULL) != 0x90 + op || !gg_hw_ops.healthy(NULL))) return 9;
      }
   if (trace.resets != 8 || trace.snap[0][15] == 0 || trace.snap[1][15]) return flip_at ? 0 : 9;
   if (!flip_at) { /* the bus does not answer: stop there, no reset */
      const char *bad = getenv("BAD");
      if (bad) { /* each must stop at step 5 or before, with the bus closed */
         uint32_t op = GG_RESET_IDLE;
         if (*bad == 's') keeps_sqe = 1;
         if (*bad == 'f') R(0x3dc4058) = 0x202, op = GG_RESET_HUNG;
         int ok = gg_hw_reset(&c, &o, op);
         return !ok && trace.reset_step == (*bad == 's' ? 5 : 1) && !R(0x3d0005c) ? 0 : 9;
      }
      stuck = 1;
      if (gg_hw_reset(&c, &o, GG_RESET_IDLE) || trace.reset_step != 3 || !trace.line) return 9;
   }
   return 0;
#endif
   return walk(0x3dc4000, GG_VA_START) ? 9 : 0;
}
#endif
#endif

int main(int argc, char **argv)
{
   flip_at = argc > 1 ? atol(argv[1]) : 0;
   flip_bit = argc > 2 ? atol(argv[2]) : 0;
#ifndef REFERENCE
   stop_at = argc > 3 ? atoi(argv[3]) : 0; /* suspend seen at the n-th check */
#endif
   model_reset();
   int r = run();
   if (!r) {
      dump(0x3dc3000, 0, 0x00400000);
      dump(0x3dc3000, 0x60000000, 0x60010000);
      dump(0x3dc4000, 0x01000000, 0x01200000);
   }
   fprintf(stderr, "reads %ld exit %d\n", reads, r);
   return r;
}
