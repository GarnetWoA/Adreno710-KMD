/* Runs the display DDIs of the full variant on the host (test_kmd.sh) against a small dxgkrnl. Returns 0 or the failing line. */
#include <ntddk.h>
#include <dispmprt.h>
static ULONGLONG now;
#undef KeRaiseIrql
#undef KeLowerIrql
#undef KeGetCurrentIrql
#undef KeQueryInterruptTime
#undef KeMemoryBarrier
#define KeRaiseIrql(n, o) (*(o) = PASSIVE_LEVEL)
#define KeLowerIrql(o) (void)(o)
#define KeGetCurrentIrql() DISPATCH_LEVEL /* the journal stays in memory */
#define KeQueryInterruptTime() now
#ifdef GW_VSYNC_IRQ
static ULONGLONG irq_clock(void);
#endif
static LARGE_INTEGER counter(PLARGE_INTEGER freq)
{
#ifdef GW_VSYNC_IRQ
   if (freq) freq->QuadPart = 10000000;
   return (LARGE_INTEGER){.QuadPart = irq_clock()};
#endif
   static LONGLONG ticks;
   if (freq) freq->QuadPart = 10000000;
   return (LARGE_INTEGER){.QuadPart = ++ticks};
}
#define KeQueryPerformanceCounter counter
#undef KeGetCurrentThread
#define KeGetCurrentThread() ((PKTHREAD)0)
static KPRIORITY prio = 9, prio_low = 99; /* now, lowest set */
static KPRIORITY set_prio(KPRIORITY p) { KPRIORITY was = prio; prio = p; if (p < prio_low) prio_low = p; return was; }
#define KeSetPriorityThread(t, p) set_prio(p)
static int critical, holding;
#define KeEnterCriticalRegion() (++critical)
#define KeLeaveCriticalRegion() (--critical)
#define ExAcquireFastMutexUnsafe(m) (holding = critical)
#define ExReleaseFastMutexUnsafe(m) (holding = 0)
#define KeMemoryBarrier() (void)0
static NTSTATUS policy_status;
#ifdef GW_VSYNC_IRQ
static NTSTATUS irq_switch(PCWSTR path, PRTL_QUERY_REGISTRY_TABLE q);
#endif
static ULONG policy_value;
#ifdef GW_DDR_VOTE
static int in_read; static void reset_now(void);
static ULONG ddr_value;
static NTSTATUS ddr_key = STATUS_OBJECT_NAME_NOT_FOUND, stop_key = STATUS_OBJECT_NAME_NOT_FOUND;
static ULONG stop_value;
#endif
static NTSTATUS read_policy(ULONG base, PCWSTR path, PRTL_QUERY_REGISTRY_TABLE q, PVOID ctx, PVOID env)
{
   UNREFERENCED_PARAMETER(base); UNREFERENCED_PARAMETER(path); UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(env);
#ifdef GW_VSYNC_IRQ
   if (q->Name[0]=='V') return irq_switch(path, q);
#endif
#ifdef GW_DDR_VOTE
   if (q->Name[1]=='d') {
      if (path[38]!='D' || path[41] || q->Name[7] || q->Flags != (RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK) ||
          q->DefaultType != REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) return STATUS_INVALID_PARAMETER;
      if (in_read) in_read = 0, reset_now();
      if (!ddr_key) *(ULONG *)q->EntryContext=ddr_value;
      return ddr_key;
   }
   if (q->Name[0]=='S') {
      if (path[38]!='D' || path[41] || q->Name[8] || q->Name[4]!='T') return STATUS_INVALID_PARAMETER;
      if (!stop_key) *(ULONG *)q->EntryContext=stop_value;
      return stop_key;
   }
#endif
   if (q->Name[0]!='D' || !(q->Flags & RTL_QUERY_REGISTRY_TYPECHECK)) return STATUS_INVALID_PARAMETER;
   if (q->DefaultType >> RTL_QUERY_REGISTRY_TYPECHECK_SHIFT != REG_DWORD || q->Flags >> 24) return STATUS_OBJECT_TYPE_MISMATCH; /* as Windows, OBSERVED 0.0.33.0 */
   *(ULONG *)q->EntryContext=policy_value;
   return policy_status;
}
#undef RtlQueryRegistryValues
#define RtlQueryRegistryValues read_policy
static NTSTATUS journal_key(PHANDLE key) { *key=(HANDLE)7; return STATUS_SUCCESS; }
#define ZwCreateKey(k,...) journal_key(k)
#ifdef GW_REFRESH_TEST
static int panel_locked, lock_error, contend;
static unsigned flushed;
#ifdef GW_FLIP_TRIAL
static ULONG arm, state, saved, bands[1220*2712];
static unsigned scenario, multi_log, trial_writes, old_log, home_copies, hold_ticks;
#define KeBugCheckEx(...) (lock_error=1)
static ULONGLONG shown_at, duration;
static NTSTATUS trial_query(PUNICODE_STRING name,PKEY_VALUE_PARTIAL_INFORMATION v) {
   v->Type=REG_DWORD; v->DataLength=4;
   *(ULONG *)v->Data=name->Buffer[4]=='A' ? arm : state;
   return STATUS_SUCCESS;
}
#define ZwQueryValueKey(k,n,c,v,l,r) ((void)(k),(void)(r),trial_query(n,(PKEY_VALUE_PARTIAL_INFORMATION)(v)))
#define MmMapIoSpaceEx(p,n,f) ((p).QuadPart==0xb8ca0000 && (n)==sizeof(bands) && (f)==(PAGE_READWRITE|PAGE_WRITECOMBINE) ? (void *)bands : NULL)
#define __dsb(x) ((void)0)
#endif
#define KeReleaseMutex(m,w) do { if ((m)!=rf_mutex() || --panel_locked) lock_error=1; } while (0)
#endif
static DRIVER_INITIALIZATION_DATA slots;
#ifdef GW_TSENS
static ULONG tm[PAGE_SIZE/4], reads, maps, unmaps, retry;
static void *tm_map(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG flags)
{
   if (pa.QuadPart != 0xc263000 || n != PAGE_SIZE || flags != (PAGE_READONLY | PAGE_NOCACHE)) return NULL;
   maps++;
   return tm;
}
static ULONG tm_read(volatile ULONG *p)
{
   reads++;
   if (retry) { retry--; return 0; }
   return *p;
}
#define MmMapIoSpaceEx tm_map
#undef READ_REGISTER_ULONG
#define READ_REGISTER_ULONG tm_read
#undef KeAcquireSpinLock
#define KeAcquireSpinLock(l,q) (*(q)=PASSIVE_LEVEL)
#undef KeReleaseSpinLock
#define KeReleaseSpinLock(l,q) ((void)(q))
#endif
#ifdef GW_FLIP_SWAP
#define PHYS_PAGES 14200
static ULONG tail_px[2][4880*2712/4];
static int map_fails;
static void *tail_map(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG flags)
{
   if (map_fails || n != 4880*2712 || flags != (PAGE_READWRITE | PAGE_WRITECOMBINE)) return NULL;
   return pa.QuadPart == 0xb8ca0000 ? tail_px[0] : pa.QuadPart == 0xb99e0000 ? tail_px[1] : NULL;
}
#ifdef GW_VSYNC_IRQ /* test_irq.h */
static void *irq_map(PHYSICAL_ADDRESS pa, ULONG flags);
static int irq_unmap(void *p);
static ULONG irq_read(volatile ULONG *p);
static void irq_write(volatile ULONG *p, ULONG v);
static NTSTATUS irq_property(PDEVICE_OBJECT pdo, DEVICE_REGISTRY_PROPERTY what, ULONG n, PVOID to, PULONG got);
static void irq_bug(ULONG code, ULONG_PTR reason, ULONG_PTR count, ULONG_PTR run, ULONG_PTR last);
static LONG irq_event(PRKEVENT e, int set);
static NTSTATUS irq_wait(PVOID *o);
static BOOLEAN irq_queue(void);
static void irq_sleep(unsigned left);
#define MmMapIoSpaceEx(p, n, f) ((n) == 4096 ? irq_map(p, f) : tail_map(p, n, f))
#undef READ_REGISTER_ULONG
#define READ_REGISTER_ULONG irq_read
#undef WRITE_REGISTER_ULONG
#define WRITE_REGISTER_ULONG irq_write
#define IoGetDeviceProperty irq_property
#define KeBugCheckEx irq_bug
#define KeSetEvent(e, i, w) irq_event(e, 1)
#define KeClearEvent(e) irq_event(e, 0)
#define KeWaitForMultipleObjects(n, o, ...) irq_wait(o)
#define KeInsertQueueDpc(d, a, b) irq_queue()
#define KeInitializeDpc(d, f, c) ((void)(f))
#define KeFlushQueuedDpcs() ((void)0)
#undef KeInitializeMutex
#define KeInitializeMutex(m, l) ((void)(m))
static ULONG irq_saved; /* VsyncIrq as published when the log went to disk */
#else
#define MmMapIoSpaceEx tail_map
#endif
#ifdef GW_RAM_SCAN /* ordinary RAM at an address that is not a multiple of 64 KiB */
static UCHAR ram_px[0xcb0000]; /* before stdint.h */
static int ram_fails, ram_held, ram_dirty;
static void *ram_alloc(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS edge, MEMORY_CACHING_TYPE type)
{
   if (ram_fails || n != sizeof(ram_px) || lo.QuadPart || hi.QuadPart != 0xffffffff || edge.QuadPart || type != MmWriteCombined) return NULL;
   ram_held = 1;
   return ram_px;
}
static void ram_free(void *p, SIZE_T n, MEMORY_CACHING_TYPE type)
{
   if (p == ram_px && n == sizeof(ram_px) && type == MmWriteCombined) ram_held = 0;
   for (SIZE_T i = 0; i < n; i++) ram_dirty |= ram_px[i];
}
static PHYSICAL_ADDRESS ram_pa(void *p) { PHYSICAL_ADDRESS a = {.QuadPart = p == ram_px ? 0x90001000 : 0}; return a; }
#define MmAllocateContiguousMemorySpecifyCache ram_alloc
#define MmFreeContiguousMemorySpecifyCache ram_free
#define MmGetPhysicalAddress ram_pa
#endif
#ifdef GW_REDIRECT /* three buffers, the last one can be missing */
static UCHAR rd_px[3][0xd50000];
static int rd_held[3], rd_missing;
static void *rd_alloc(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS edge, MEMORY_CACHING_TYPE type)
{
   if (n != sizeof(rd_px[0]) || lo.QuadPart || hi.QuadPart != 0xffffffff || edge.QuadPart || type != MmWriteCombined) return NULL;
   for (int i = 0; i < 3 - rd_missing; i++)
      if (!rd_held[i]) { rd_held[i] = 1; return rd_px[i]; }
   return NULL;
}
static void rd_free(void *p, SIZE_T n, MEMORY_CACHING_TYPE type)
{
   for (int i = 0; i < 3; i++)
      if (p == rd_px[i] && n == sizeof(rd_px[0]) && type == MmWriteCombined) rd_held[i]--;
}
static PHYSICAL_ADDRESS rd_pa(void *p)
{
   PHYSICAL_ADDRESS a = {0};
   for (int i = 0; i < 3; i++) if (p == rd_px[i]) a.QuadPart = 0x90001000 + i * 0x1000000;
   return a;
}
#define MmAllocateContiguousMemorySpecifyCache rd_alloc
#define MmFreeContiguousMemorySpecifyCache rd_free
#define MmGetPhysicalAddress rd_pa
#endif
#else
#define PHYS_PAGES 64
#endif
#include "kmd.c"
#include "test_stubs.h"

const int hw_keeps_state = 0;
static int quiet;
static enum hw_result fresh, resumed; /* HW_BUSY, HW_LOST: an earlier image left the GPU running */
enum hw_result hw_fresh(void) { return fresh; }
enum hw_result hw_resume(struct hw_info *c) { UNREFERENCED_PARAMETER(c); return fresh == HW_BUSY ? resumed : HW_NOT_STARTED; }
void hw_release(void) { }
void hw_retire(struct hw_info *c) { UNREFERENCED_PARAMETER(c); quiet = quiet * 10 + 3; } /* the GPU ends */
void hw_contain(void) { quiet = quiet * 10 + 9; }
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
#define W 60u
#define H 20u
#define PITCH 256u /* of a surface; the framebuffer has none to spare */

/* ---- kernel ---- */
static uint8_t phys[PHYS_PAGES * PAGE_SIZE], screen[W * 4 * H + 8];
static int mapped;
static int race, waits, gpu_runs, slow, late_copy, hide;
static DXGKARG_SETTARGETGAMMA *before_copy;
struct hw_fault hw_fault;
uint32_t hw_marker(void) { return 0; }
static uint32_t dump_room;
uint32_t hw_dump(void *to, uint32_t bytes) { dump_room = bytes; if (bytes) *(uint8_t *)to = 0xee; return bytes; }
void hw_copy_end(void) { if (holding || critical) gpu_runs = -1; }
enum hw_result hw_gate(void) { return HW_OK; }
enum hw_result hw_install(uint32_t slot) { return slot ? HW_BUSY : HW_OK; }
PEX_TIMER stub_notimer(PEXT_CALLBACK c, PVOID x, ULONG a) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(a); return NULL; }
NTSTATUS stub_delay(KPROCESSOR_MODE m, BOOLEAN a, PLARGE_INTEGER t) /* the executor answers the reset */
{
   UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(t);
   A.ex.acked = 1;
   return STATUS_SUCCESS;
}
#ifdef GW_SCALED
#define SIZES 3 /* 60x20, 30x12, 20x8: DP_SIZES in test_kmd.sh */
#define NOT_OURS D3DKMDT_VPPS_CENTERED
static int scaled_runs, scaled_colour;
#else
#define SIZES 1
#define NOT_OURS D3DKMDT_VPPS_STRETCHED
#endif
#ifdef GW_FLIP_SWAP
static unsigned playing;
static int swap_copy(const struct dp_fb *fb, uint64_t pa, const uint64_t *pfn, uint32_t pitch, int colour, int scale);
static void swap_told(void);
static int not_black;
static uint64_t event_us;
static void submit_due(void);
static void (*event)(void);
#endif
int ex_request(struct ex *x) { x->copy = 1; return 1; }
int ex_cancel_copy(struct ex *x) { int pending = x->copy; x->copy = 0; return pending; }
int gpu_copy(struct ex *x, const struct dp_fb *fb, uint64_t pa, const uint64_t *pfn, uint32_t pitch, int (*wait)(void), const struct colour_tables *colour
#ifdef GW_SCALED
   , const struct dp_scale *scale
#endif
   )
{
   if (late_copy) { /* this thread did not run for 60 ms before the doorbell */
      now += 600000;
      if (late_copy == 1) return 0; /* refused before the doorbell */
      int more = wait();
      now += 600000;
      return more && !wait() && late_copy == 2;
   }
#ifdef GW_FLIP_SWAP
   if (playing) return swap_copy(fb, pa, pfn, pitch, D.colour.active, scale != NULL);
#endif
#ifdef GW_SCALED
   if (scale) {
      if (!colour || !holding || pitch != PITCH || scale->pitch != PITCH || scale->height != 12 || pfn[0] != 40) return 0;
      scaled_runs++;
      scaled_colour = scale->colour;
      return 1;
   }
#endif
   if (colour) return 0;
   if (!holding || !critical || x != &A.ex || fb != &D.fb || pa != 0xb8000000 || pitch != PITCH || pfn[0] != 8 || pfn[1] != 9)
      return 0;
   gpu_runs++;
   now += slow;
   return 1;
}
static MEMORY_CACHING_TYPE cache;
/* Waiting for a worker: it must have been told to stop. */
NTSTATUS stub_wait(PVOID o, KWAIT_REASON r, KPROCESSOR_MODE k, BOOLEAN a, PLARGE_INTEGER t)
{
   UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(k); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(t);
#ifdef GW_REFRESH_TEST
   if (o==&B.mutex) {
      if (panel_locked || ((rf_busy || contend) && (!t || t->QuadPart))) lock_error=1; /* a try cannot deadlock */
      if (contend) return STATUS_TIMEOUT;
      panel_locked=1;
      return STATUS_SUCCESS;
   }
#endif
   if (o == &D.copied) {
      waits++;
      if (hide) { /* Windows hides the source while the copy waits for the executor */
         hide = 0;
         DXGKARG_SETVIDPNSOURCEVISIBILITY off = {0};
         if (SetVidPnSourceVisibility(&A, &off)) waits = 1000;
      }
#ifdef GW_REFRESH
      if (t && t->QuadPart!=-83333) waits=1000;
#else
      if (t && (t->QuadPart > -160000 || t->QuadPart < -170000)) waits = 1000; /* one tick, relative */
#endif
      if (race == 1) return STATUS_TIMEOUT; /* pending, still cancellable */
      A.ex.copy = 0;
      if (t) return STATUS_TIMEOUT; /* executor claimed it just before timeout */
      if (before_copy && !NT_SUCCESS(SetTargetGamma(&A,before_copy))) gpu_runs=-1;
      display_copy();
      return STATUS_SUCCESS;
   }
   if (o && o == D.thread && D.fb.map) { /* the display thread ends: its last copy, then 60 Hz */
      memset(D.fb.map, 0x55, D.fb.pitch * D.fb.height);
#ifdef GW_REFRESH_TEST
      rf_loop((PEX_TIMER)1);
#endif
   }
   quiet = quiet * 10 + (o == (PVOID)1 && !D.dp.running ? 1 : o == (PVOID)2 && A.stop ? 2 : 9);
   return STATUS_SUCCESS;
}
PVOID stub_map(PMDL m, KPROCESSOR_MODE k, MEMORY_CACHING_TYPE c, PVOID at, ULONG bug, ULONG prio)
{
   UNREFERENCED_PARAMETER(k); UNREFERENCED_PARAMETER(at); UNREFERENCED_PARAMETER(prio);
   PPFN_NUMBER p = MmGetMdlPfnArray(m);
   cache = c;
   if (bug || !(m->MdlFlags & MDL_PAGES_LOCKED) || p[0] + m->ByteCount / PAGE_SIZE > PHYS_PAGES)
      return NULL;
   mapped++;
   return phys + p[0] * PAGE_SIZE;
}
VOID stub_unmap(PVOID p, PMDL m) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(m); mapped--; }

static int black_unmap; /* the framebuffer was all black when its map went away */
VOID stub_unmap_io(PVOID p, SIZE_T n)
{
#ifdef GW_TSENS
   if (p == tm && n == PAGE_SIZE) { unmaps++; return; }
#endif
#ifdef GW_FLIP_TRIAL
   if (p==bands) return;
#endif
#ifdef GW_VSYNC_IRQ
   if (irq_unmap(p)) return;
#endif
   black_unmap = 1;
   for (SIZE_T i = 0; i < n; i++)
      if (((uint8_t *)p)[i]) black_unmap = 0;
#ifdef GW_FLIP_SWAP
   not_black += !black_unmap;
#endif
}
/* 0, or the failing line: BasicDisplay gets the target it named, a black picture and a stopped driver. */
static int release(void)
{
   DXGK_DISPLAY_INFORMATION back = {0};
   dp_run(&D.dp, 1);
   D.thread = (PETHREAD)1;
   journal.n = journal_next + 1;
   CHECK(StopAndRelease(&A, 7, &back) == STATUS_SUCCESS && !D.thread && !D.fb.map);
   CHECK(back.TargetId == 7 && back.Width == W && back.Height == H && back.Pitch == W * 4 && back.PhysicAddress.QuadPart == 0xb8000000);
   CHECK(black_unmap);
   return 0;
}

#ifdef GW_DDR_VOTE
struct hw_ddr hw_ddr = {.set = 2};
struct hw_stopped hw_stopped;
struct hw_clock hw_clock;
int hw_meter;
static uint32_t ex_stops, hw_stops;
void ex_unvote(struct ex *x) { if (x->vote > 2 && x->vote <= 5) x->vote = 0; }
void ex_stop(struct ex *x) { UNREFERENCED_PARAMETER(x); ex_stops++; }
void hw_save(void) { }
int hw_stop(int test) { hw_stops += test ? 1 : 100; return 1; }
void ex_vote(struct ex *x, uint32_t index) { x->vote = index; }
void ex_raise(struct ex *x, uint32_t index, uint32_t seen) { x->vote = seen == x->votes_over ? index : 2; }
uint32_t ex_vote_seen(struct ex *x) { return x->votes_over; }
void ex_vote_over(struct ex *x) { x->votes_over++; x->vote = 2; }
static uint32_t hangs;
int hw_hang(struct hw_info *c) { UNREFERENCED_PARAMETER(c); if (hw_stops) return 0; hangs++; return 1; }
static int ddr_line(uint32_t code, uint64_t b, uint64_t c)
{
   LONG i = journal_next - 1;
   return i >= 0 && journal.e[i].what == L_DISPLAY && journal.e[i].a == code && journal.e[i].b == b && journal.e[i].c == c;
}
#define TEMP(t) (T.at = (LONG64)now, T.current = (t))
static void reset_now(void) { ddr.until = 0; ex_vote_over(&A.ex); }
static int ddr_test(void)
{
   ULONGLONG was = now;
   LONG lines = journal_next;
   now = 50000000; /* 5000 ms */
   TEMP(400);
   ddr_key = 0; ddr_value = 4 | 60 << 16;
   CHECK(!ddr_poll() && !ddr_poll() && journal_next == lines); /* left from before the start */
   ddr_value = 2; CHECK(ddr_poll() == 2 && ddr_line(57, 1ull << 32 | 2, 5000ull << 32 | 2));
   static const ULONG bad[] = {0, 1, 1 | 60 << 16, 5 | 61 << 16, 5, 6 | 60 << 16, 8 | 60 << 16, 0xff | 60 << 16, 4, 3, 4 | 601 << 16, 0x104 | 60 << 16, 0xffffffff, 60 << 16};
   for (unsigned i = 0; i < ARRAYSIZE(bad); i++) { ddr_value = bad[i]; CHECK(ddr_poll() == 2 && ddr.index == 2 && !ddr_poll()); }
   ddr_value = 5 | 60 << 16; CHECK(ddr_poll() == 5); ddr_value = 2; CHECK(ddr_poll() == 2);
   ddr_value = 5 | 60 << 16; CHECK(ddr_poll() == 5); ddr_value = 5 | 59 << 16; CHECK(ddr_poll() == 2 && !ddr_ok()); /* not renewed */
   ddr_value = 5 | 60 << 16; CHECK(ddr_poll() == 5); ddr_value = 4 | 600 << 16; CHECK(ddr_poll() == 2);
   hw_ddr.set = 5; ddr_value = 4 | 599 << 16; CHECK(ddr_poll() == 2); hw_ddr.set = 2; /* the way back is not proven yet */
   /* the 295 MHz trial: 10 s, no more and no less, not renewed and not replaced by a higher level */
   static const ULONG odd[] = {HW_295, HW_345, HW_295 | 9 << 16, HW_295 | 11 << 16, HW_345 | 60 << 16, (HW_295 - 1) | 10 << 16, (HW_345 + 1) | 10 << 16};
   for (unsigned i = 0; i < ARRAYSIZE(odd); i++) { ddr_value = odd[i]; CHECK(ddr_poll() == 2 && ddr.index == 2 && !ddr_poll()); }
   for (unsigned i = 0; i < 2; i++) {
      const uint32_t mhz = i ? HW_345 : HW_295;
      ddr_value = mhz | 10 << 16; CHECK(ddr_poll() == mhz && ddr_ok());
      now += 99999999; TEMP(400); CHECK(!ddr_poll() && ddr_ok());
      now++; CHECK(!ddr_ok() && ddr_poll() == 2);
      now -= 100000000; TEMP(400); ddr_value = 2; CHECK(ddr_poll() == 2);
      ddr_value = mhz | 10 << 16; CHECK(ddr_poll() == mhz); ddr_value = 5 | 10 << 16; CHECK(ddr_poll() == 2 && !ddr_ok());
      hw_ddr.set = mhz; A.ex.vote = 0; TEMP(0); now += 600000000; ddr_guard(); CHECK(!A.ex.vote && !ex_stops && !ddr.due); /* the normal state: hot, dark or late, nothing to guard */
      A.ex.vote = EX_AUTO; ddr_guard(); CHECK(A.ex.vote == EX_AUTO); A.ex.vote = 0;
      now -= 600000000; TEMP(400); hw_ddr.set = 2;
      ddr_value = mhz | 10 << 16; CHECK(ddr_poll() == mhz); TEMP(700); CHECK(ddr_poll() == 2); TEMP(400); ddr_value = 2; ddr_poll();
   }
   /* the dynamic clock: 1 to 60 s, not renewed, ended by heat */
   static const ULONG never[] = {EX_AUTO, EX_AUTO | 61 << 16, (EX_AUTO + 1) | 10 << 16, (EX_AUTO - 1) | 10 << 16};
   for (unsigned i = 0; i < ARRAYSIZE(never); i++) { ddr_value = never[i]; CHECK(ddr_poll() == 2 && ddr.index == 2 && !ddr_poll()); }
   ddr_value = EX_AUTO | 1 << 16; CHECK(ddr_poll() == EX_AUTO && ddr_ok()); ddr_value = 2; CHECK(ddr_poll() == 2);
   ddr_value = EX_AUTO | 60 << 16; CHECK(ddr_poll() == EX_AUTO && ddr_ok());
   hw_ddr.set = HW_295; ddr_value = EX_AUTO | 59 << 16; CHECK(ddr_poll() == 2 && !ddr_ok());
   ddr_value = 4 | 10 << 16; CHECK(ddr_poll() == 4 && hw_meter); ddr_value = 2; CHECK(ddr_poll() == 2 && !hw_meter); hw_ddr.set = 2; /* from the normal state a trial can start */
   ddr_value = EX_AUTO | 60 << 16; CHECK(ddr_poll() == EX_AUTO); TEMP(700); CHECK(ddr_poll() == 2); TEMP(400); ddr_value = 2; ddr_poll();
   ddr_value = 4 | 2 << 16; CHECK(ddr_poll() == 4 && ddr_line(57, 1ull << 32 | ddr_value, 5000ull << 32 | 4));
   now += 19999999; CHECK(!ddr_poll());
   now++; CHECK(ddr_poll() == 2 && ddr_line(57, 2ull << 32 | ddr_value, 7000ull << 32 | 2));
   now += 600000000; CHECK(!ddr_poll()); /* the value still there asks for nothing */
   ddr_value = 3 | 600 << 16; CHECK(ddr_poll() == 3);
   ddr_key = STATUS_OBJECT_NAME_NOT_FOUND; CHECK(ddr_poll() == 2 && !ddr_poll()); /* key deleted */
   ddr_key = 0; CHECK(ddr_poll() == 3);
   ddr_key = STATUS_OBJECT_TYPE_MISMATCH; CHECK(ddr_poll() == 2);
   ddr_key = 0; CHECK(ddr_poll() == 3);
   TEMP(699); CHECK(!ddr_poll());
   TEMP(700); CHECK(ddr_poll() == 2 && (uint32_t)(journal.e[journal_next - 1].b >> 32) == 3 && !ddr_poll());
   ddr_value = 4 | 9 << 16; CHECK(ddr_poll() == 2); /* asked while hot */
   TEMP(400); CHECK(!ddr_poll());
   ddr_value = 4 | 60 << 16; CHECK(ddr_poll() == 4);
   TEMP(0); CHECK(ddr_poll() == 2 && (uint32_t)(journal.e[journal_next - 1].b >> 32) == 4 && !ddr_poll()); /* panel off: no temperature, no high level */
   ddr_value = 3 | 60 << 16; CHECK(ddr_poll() == 2);
   /* the guard: nothing at 2, whatever the temperature */
   TEMP(900); ddr_guard(); now += 600000000; ddr_guard(); CHECK(!ex_stops);
   TEMP(400); CHECK(!ddr_poll()); hw_ddr.set = 4; ddr_guard(); CHECK(!ex_stops);
   TEMP(799); ddr_guard(); CHECK(!ex_stops);
   now += 50000000; ddr_guard(); CHECK(!ex_stops);
   now++; ddr_guard(); CHECK(ex_stops == 1 && ddr_line(57, 6ull << 32 | 799, now / 10000 << 32));
   ddr_guard(); CHECK(ex_stops == 1);
   ddr.guarded = 0; ddr.due = 0; CHECK(!ddr_poll()); T.at = (LONG64)now; ddr_guard(); CHECK(ex_stops == 1);
   TEMP(800); ddr_guard(); CHECK(ex_stops == 2 && ddr_line(57, 5ull << 32 | 800, now / 10000 << 32));
   ddr.guarded = 0; TEMP(0); hw_ddr.set = 0; ddr_guard(); CHECK(ex_stops == 2); /* unknown level: the same clock runs */
   now += 50000001; ddr_guard(); CHECK(ex_stops == 3);
   ddr.guarded = 0; TEMP(0);
   /* a raise that waited, or a level that is due: the executor alone drops it */
   hw_ddr.set = 2; TEMP(400); ddr_value = 2; ddr_poll(); ddr_value = 4 | 10 << 16; CHECK(ddr_poll() == 4 && ddr_ok());
   A.ex.vote = 4; ddr_guard(); CHECK(A.ex.vote == 4);
   CHECK(ddr.polled == ex_vote_seen(&A.ex)); in_read = 1; ddr_value = 3 | 10 << 16; CHECK(ddr_poll() == 3 && ddr_ok() && ddr.polled != ex_vote_seen(&A.ex)); /* a reset while the registry is read */
   A.ex.vote = 0; ddr_ask(3); CHECK(A.ex.vote == 2);
   ddr.polled = ex_vote_seen(&A.ex); ddr_ask(3); CHECK(A.ex.vote == 3);
   A.ex.vote = 4;
   TEMP(700); CHECK(!ddr_ok()); ddr_guard(); CHECK(!A.ex.vote);
   A.ex.vote = 4; TEMP(0); ddr_guard(); CHECK(!A.ex.vote);
   TEMP(400); now += 30000000; CHECK(ddr_ok()); now++; CHECK(!ddr_ok()); /* logger stuck for 3 s */
   hw_ddr.set = 4; ddr_guard(); CHECK(A.ex.vote == 2 && ex_stops == 3);
   A.ex.vote = 0; T.at = (LONG64)now; ddr_guard(); CHECK(!A.ex.vote);
   ddr.due = 0; now += 70000000; T.at = (LONG64)now; CHECK(!ddr_ok()); ddr_guard(); CHECK(A.ex.vote == 2 && ex_stops == 3); /* time over */
   /* an endless job holds the vote up: cut 5 s after the level was due to end, however cool */
   now += 50000000; T.at = (LONG64)now; ddr_guard(); CHECK(ex_stops == 3);
   now++; T.at = (LONG64)now; ddr_guard(); CHECK(ex_stops == 4 && (uint32_t)(journal.e[journal_next - 1].b >> 32) == 7);
   hw_ddr.set = 2; ddr_guard(); hw_ddr.set = 4; ddr_guard(); CHECK(ex_stops == 4); /* a new level starts again */
   CHECK(!ddr.guarded); ddr.due = 0;
   ddr.until = now + 600000000; TEMP(700); ddr_guard(); TEMP(690); CHECK(ddr_ok()); ddr_guard(); CHECK(ex_stops == 4); /* cooler again, but the job still holds the vote up */
   now += 50000001; TEMP(690); ddr_guard(); CHECK(ex_stops == 5);
   ddr.due = 0; ddr.guarded = 0; ddr.until = 0;
   A.ex.vote = 0; hw_ddr.set = 2; ddr.index = 2; TEMP(0);
   stop_key = STATUS_OBJECT_NAME_NOT_FOUND; CHECK(!stop_test());
   stop_key = 0; stop_value = 0; CHECK(!stop_test()); stop_value = 3; CHECK(!stop_test()); stop_value = 2; CHECK(stop_test() == 2); stop_value = 1; CHECK(stop_test() == 1);
   /* the stop with an endless job of our own, only when asked for */
   static __typeof__(A) before; /* the stop leaves flags that later tests must not see */
   int quiet_was = quiet;
   before = A;
   for (stop_value = 1; stop_value <= 2; stop_value++) {
      A.started = 1; A.thread = A.logger = NULL; quiet = 0; hw_stops = 0; hangs = 0;
      retire_gpu();
      CHECK(hangs == stop_value - 1 && hw_stops == 1 && quiet == 9);
      if (hangs) CHECK(ddr_line(61, 1, now / 10000 << 32));
   }
   A = before; quiet = quiet_was; hw_stops = 0;
   stop_value = 0;
   lines = journal_next; ddr_log(); CHECK(journal_next == lines);
   hw_ddr = (struct hw_ddr){1, 4, 0, HW_DDR_FAILED, 418};
   ddr_log(); CHECK(journal_next == lines + 1 && ddr_line(58, 4ull << 32, now / 10000 << 32 | 418 << 4 | 2));
   ddr_log(); CHECK(journal_next == lines + 1);
   hw_stopped = (struct hw_stopped){HW_STOP_OFF, 8, 127, {0xf8222800, 0x0022f001}, 0x80000005};
   ddr_log(); CHECK(journal_next == lines + 3 && ddr_line(60, 0x80000005, now / 10000 << 32) && journal.e[journal_next-2].b == (1ull << 32 | 0x87f) && journal.e[journal_next-2].c == 0xf82228000022f001ull);
   ddr_log(); CHECK(journal_next == lines + 3);
   /* the measured clock, once per second */
   hw_clock = (struct hw_clock){7, 498, 502, 500}; T.current = 456;
   A.ex.resetting = 1; ddr_log(); CHECK(journal_next == lines + 3); A.ex.resetting = 0;
   ddr_log(); CHECK(journal_next == lines + 4 && ddr_line(62, 7ull << 32 | 498 << 16 | 502, now / 10000 << 32 | 456 << 16 | 500));
   hw_clock.samples = 9; now += 9999999; ddr_log(); CHECK(journal_next == lines + 4);
   now++; ddr_log(); CHECK(journal_next == lines + 5); now += 10000000; ddr_log(); CHECK(journal_next == lines + 5); /* nothing new */
   hw_clock.samples = 0; ddr_log(); CHECK(journal_next == lines + 5);
   /* votes of the normal state are not logged, unless they fail; of a trial they are */
   hw_meter = 0; lines = journal_next; hw_ddr = (struct hw_ddr){2, HW_295, HW_295, HW_DDR_ACK, 0}; ddr_log(); CHECK(journal_next == lines);
   hw_ddr = (struct hw_ddr){3, HW_345, HW_295, HW_DDR_FAILED, 418}; ddr_log(); CHECK(journal_next == lines + 1);
   hw_ddr = (struct hw_ddr){4, 2, 2, HW_DDR_ACK, 0}; ddr_log(); CHECK(journal_next == lines + 2);
   hw_meter = 1; hw_ddr = (struct hw_ddr){5, HW_345, HW_345, HW_DDR_ACK, 0}; ddr_log(); CHECK(journal_next == lines + 3); hw_meter = 0;
   ddr_log(); CHECK(journal_next == lines + 3);
   hw_stopped.result = 0; ddr.stop_logged = 0; hw_ddr.set = 2;
   now = was;
   return 0;
}
#endif

/* ---- dxgkrnl ---- */
static DXGK_DISPLAY_INFORMATION uefi;
static int acquired;
static NTSTATUS acquire(HANDLE h, PDXGK_DISPLAY_INFORMATION i) { acquired++; UNREFERENCED_PARAMETER(h); *i = uefi; return STATUS_SUCCESS; }
static DXGKARGCB_NOTIFY_INTERRUPT_DATA last;
static int notified, dpcs;
static DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 info;
#ifdef GW_VSYNC_IRQ
static void irq_told(void);
static NTSTATUS irq_sync(PKSYNCHRONIZE_ROUTINE f, PVOID c, PBOOLEAN r);
#else
#define irq_told() (void)0
#endif
static VOID notify_cb(HANDLE h, DXGKARGCB_NOTIFY_INTERRUPT_DATA *d) {
   irq_told();
   UNREFERENCED_PARAMETER(h); last = *d; notified++;
   if (d->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 && d->CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount == 1)
      info = *d->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo;
#ifdef GW_FLIP_SWAP
   swap_told();
#endif
}
static int sync_broken;
static BOOLEAN dpc_cb(HANDLE h) { UNREFERENCED_PARAMETER(h); dpcs++; return TRUE; }
static NTSTATUS sync_cb(HANDLE h, PKSYNCHRONIZE_ROUTINE f, PVOID c, ULONG m, PBOOLEAN r)
{
   UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m);
   if (sync_broken == 1)
      return STATUS_UNSUCCESSFUL;
#ifdef GW_VSYNC_IRQ
   return irq_sync(f, c, r);
#else
   *r = f(c);
   return STATUS_SUCCESS;
#endif
}
static HANDLE primary;
static int handles_held;
static PVOID APIENTRY acquire_handle(const DXGKARGCB_GETHANDLEDATA *g, PDXGKARG_RELEASE_HANDLE r)
{
   if (g->hObject != 7 || g->Type != DXGK_HANDLE_ALLOCATION)
      return NULL;
   handles_held++;
   *r = &handles_held;
   return primary;
}
static VOID APIENTRY release_handle(const DXGKARGCB_RELEASEHANDLEDATA r) { handles_held -= r.ReleaseHandle == &handles_held && r.Type == DXGK_HANDLE_ALLOCATION; }

/* One VidPn. Every handed out object is counted. */
static struct {
   SIZE_T paths;
   D3DKMDT_VIDPN_PRESENT_PATH path;
   D3DKMDT_VIDPN_SOURCE_MODE source, new_source;
   D3DKMDT_VIDPN_TARGET_MODE target, new_target;
   D3DKMDT_MONITOR_SOURCE_MODE monitor;
   int source_pinned, target_pinned, held, sources, targets, updates, twice, monitors;
} V;
#define VIDPN ((D3DKMDT_HVIDPN)(ULONG_PTR)0x11)
static NTSTATUS paths_cb(CONST D3DKMDT_HVIDPNTOPOLOGY t, SIZE_T *CONST n) { UNREFERENCED_PARAMETER(t); *n = V.paths; return STATUS_SUCCESS; }
static NTSTATUS first_path(CONST D3DKMDT_HVIDPNTOPOLOGY t, CONST D3DKMDT_VIDPN_PRESENT_PATH **p) { UNREFERENCED_PARAMETER(t); *p = &V.path; V.held++; return STATUS_SUCCESS; }
static NTSTATUS release_path(CONST D3DKMDT_HVIDPNTOPOLOGY t, CONST D3DKMDT_VIDPN_PRESENT_PATH *CONST p) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(p); V.held--; return STATUS_SUCCESS; }
static NTSTATUS update_path(CONST D3DKMDT_HVIDPNTOPOLOGY t, CONST D3DKMDT_VIDPN_PRESENT_PATH *CONST p) { UNREFERENCED_PARAMETER(t); V.path = *p; V.updates++; return STATUS_SUCCESS; }
static const DXGK_VIDPNTOPOLOGY_INTERFACE TI = {.pfnGetNumPaths = paths_cb, .pfnAcquireFirstPathInfo = first_path, .pfnUpdatePathSupportInfo = update_path, .pfnReleasePathInfo = release_path};

static NTSTATUS s_pinned(CONST D3DKMDT_HVIDPNSOURCEMODESET h, CONST D3DKMDT_VIDPN_SOURCE_MODE **m)
{
   UNREFERENCED_PARAMETER(h);
   *m = NULL;
   if (!V.source_pinned) return STATUS_GRAPHICS_MODE_NOT_PINNED;
   *m = &V.source; V.held++;
   return STATUS_SUCCESS;
}
static NTSTATUS s_release(CONST D3DKMDT_HVIDPNSOURCEMODESET h, CONST D3DKMDT_VIDPN_SOURCE_MODE *CONST m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); V.held--; return STATUS_SUCCESS; }
static NTSTATUS s_new(CONST D3DKMDT_HVIDPNSOURCEMODESET h, D3DKMDT_VIDPN_SOURCE_MODE **m) { UNREFERENCED_PARAMETER(h); *m = &V.new_source; V.held++; return STATUS_SUCCESS; }
static NTSTATUS s_add(D3DKMDT_HVIDPNSOURCEMODESET h, D3DKMDT_VIDPN_SOURCE_MODE *CONST m)
{
   UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m);
   if (V.twice) return STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET;
   V.held--; V.sources++;
   return STATUS_SUCCESS;
}
static const DXGK_VIDPNSOURCEMODESET_INTERFACE SI = {.pfnAcquirePinnedModeInfo = s_pinned, .pfnReleaseModeInfo = s_release, .pfnCreateNewModeInfo = s_new, .pfnAddMode = s_add};
static NTSTATUS t_pinned(CONST D3DKMDT_HVIDPNTARGETMODESET h, CONST D3DKMDT_VIDPN_TARGET_MODE **m)
{
   UNREFERENCED_PARAMETER(h);
   *m = NULL;
   if (!V.target_pinned) return STATUS_GRAPHICS_MODE_NOT_PINNED;
   *m = &V.target; V.held++;
   return STATUS_SUCCESS;
}
static NTSTATUS t_release(CONST D3DKMDT_HVIDPNTARGETMODESET h, CONST D3DKMDT_VIDPN_TARGET_MODE *CONST m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); V.held--; return STATUS_SUCCESS; }
static NTSTATUS t_new(CONST D3DKMDT_HVIDPNTARGETMODESET h, D3DKMDT_VIDPN_TARGET_MODE **m) { UNREFERENCED_PARAMETER(h); *m = &V.new_target; V.held++; return STATUS_SUCCESS; }
static NTSTATUS t_add(D3DKMDT_HVIDPNTARGETMODESET h, D3DKMDT_VIDPN_TARGET_MODE *CONST m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); V.held--; V.targets++; return STATUS_SUCCESS; }
static const DXGK_VIDPNTARGETMODESET_INTERFACE GI = {.pfnAcquirePinnedModeInfo = t_pinned, .pfnReleaseModeInfo = t_release, .pfnCreateNewModeInfo = t_new, .pfnAddMode = t_add};

static NTSTATUS get_topology(CONST D3DKMDT_HVIDPN v, D3DKMDT_HVIDPNTOPOLOGY *t, CONST DXGK_VIDPNTOPOLOGY_INTERFACE **i) { UNREFERENCED_PARAMETER(v); *t = (D3DKMDT_HVIDPNTOPOLOGY)(ULONG_PTR)1; *i = &TI; return STATUS_SUCCESS; }
static NTSTATUS s_set(CONST D3DKMDT_HVIDPN v, CONST D3DDDI_VIDEO_PRESENT_SOURCE_ID id, D3DKMDT_HVIDPNSOURCEMODESET *h, CONST DXGK_VIDPNSOURCEMODESET_INTERFACE **i)
{ UNREFERENCED_PARAMETER(v); if (id) return STATUS_INVALID_PARAMETER; *h = (D3DKMDT_HVIDPNSOURCEMODESET)(ULONG_PTR)2; *i = &SI; V.held++; return STATUS_SUCCESS; }
static NTSTATUS s_set_done(CONST D3DKMDT_HVIDPN v, CONST D3DKMDT_HVIDPNSOURCEMODESET h) { UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(h); V.held--; return STATUS_SUCCESS; }
static NTSTATUS s_assign(D3DKMDT_HVIDPN v, CONST D3DDDI_VIDEO_PRESENT_SOURCE_ID id, CONST D3DKMDT_HVIDPNSOURCEMODESET h) { UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(h); V.held--; return STATUS_SUCCESS; }
static NTSTATUS t_set(CONST D3DKMDT_HVIDPN v, CONST D3DDDI_VIDEO_PRESENT_TARGET_ID id, D3DKMDT_HVIDPNTARGETMODESET *h, CONST DXGK_VIDPNTARGETMODESET_INTERFACE **i)
{ UNREFERENCED_PARAMETER(v); if (id) return STATUS_INVALID_PARAMETER; *h = (D3DKMDT_HVIDPNTARGETMODESET)(ULONG_PTR)3; *i = &GI; V.held++; return STATUS_SUCCESS; }
static NTSTATUS t_set_done(CONST D3DKMDT_HVIDPN v, CONST D3DKMDT_HVIDPNTARGETMODESET h) { UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(h); V.held--; return STATUS_SUCCESS; }
static NTSTATUS t_assign(D3DKMDT_HVIDPN v, CONST D3DDDI_VIDEO_PRESENT_TARGET_ID id, CONST D3DKMDT_HVIDPNTARGETMODESET h) { UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(id); UNREFERENCED_PARAMETER(h); V.held--; return STATUS_SUCCESS; }
static const DXGK_VIDPN_INTERFACE VI = {.Version = DXGK_VIDPN_INTERFACE_VERSION_V1, .pfnGetTopology = get_topology,
   .pfnAcquireSourceModeSet = s_set, .pfnReleaseSourceModeSet = s_set_done, .pfnCreateNewSourceModeSet = s_set, .pfnAssignSourceModeSet = s_assign,
   .pfnAcquireTargetModeSet = t_set, .pfnReleaseTargetModeSet = t_set_done, .pfnCreateNewTargetModeSet = t_set, .pfnAssignTargetModeSet = t_assign};
static NTSTATUS vidpn_cb(CONST D3DKMDT_HVIDPN v, CONST DXGK_VIDPN_INTERFACE_VERSION n, CONST DXGK_VIDPN_INTERFACE **i) { UNREFERENCED_PARAMETER(n); *i = &VI; return v == VIDPN ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER; }
static NTSTATUS m_new(CONST D3DKMDT_HMONITORSOURCEMODESET h, D3DKMDT_MONITOR_SOURCE_MODE **m) { UNREFERENCED_PARAMETER(h); *m = &V.monitor; V.held++; return STATUS_SUCCESS; }
static NTSTATUS m_add(CONST D3DKMDT_HMONITORSOURCEMODESET h, D3DKMDT_MONITOR_SOURCE_MODE *CONST m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); if (V.twice) return STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET; V.monitors++; V.held--; return STATUS_SUCCESS; }
static NTSTATUS m_release(CONST D3DKMDT_HMONITORSOURCEMODESET h, CONST D3DKMDT_MONITOR_SOURCE_MODE *CONST m) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(m); V.held--; return STATUS_SUCCESS; }
static const DXGK_MONITORSOURCEMODESET_INTERFACE MI = {.pfnCreateNewModeInfo = m_new, .pfnAddMode = m_add, .pfnReleaseModeInfo = m_release};

static void vidpn_fresh(void)
{
   RtlZeroMemory(&V, sizeof(V));
   V.paths = 1;
   V.path.ContentTransformation.Scaling = D3DKMDT_VPPS_UNPINNED;
   V.path.ContentTransformation.Rotation = D3DKMDT_VPPR_UNPINNED;
}
static NTSTATUS modality(D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE pivot)
{
   DXGKARG_ENUMVIDPNCOFUNCMODALITY a = {.hConstrainingVidPn = VIDPN, .EnumPivotType = pivot};
   return EnumVidPnCofuncModality(&A, &a);
}

static void source_mode(void)
{
   V.source_pinned = 1;
   V.source.Type = D3DKMDT_RMT_GRAPHICS;
   V.source.Format.Graphics.PrimSurfSize.cx = V.source.Format.Graphics.VisibleRegionSize.cx = W;
   V.source.Format.Graphics.PrimSurfSize.cy = V.source.Format.Graphics.VisibleRegionSize.cy = H;
   V.source.Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
}
static void target_mode(void)
{
   V.target_pinned = 1;
   V.target.VideoSignalInfo.ActiveSize.cx = W;
   V.target.VideoSignalInfo.ActiveSize.cy = H;
   V.target.VideoSignalInfo.VSyncFreq.Numerator = 60;
   V.target.VideoSignalInfo.VSyncFreq.Denominator = 1;
}
static void both(void) { vidpn_fresh(); source_mode(); target_mode(); }

/* The same VidPn must get the same answer everywhere. 1 = accepted, 0 = refused, -1 = they disagree or something was not given back. */
static int verdict(void)
{
   DXGKARG_ISSUPPORTEDVIDPN q = {.hDesiredVidPn = VIDPN};
   DXGKARG_COMMITVIDPN c = {.hFunctionalVidPn = VIDPN};
   int asked = IsSupportedVidPn(&A, &q) == STATUS_SUCCESS && q.IsVidPnSupported;
   int listed = NT_SUCCESS(modality(D3DKMDT_EPT_NOPIVOT)), done = NT_SUCCESS(CommitVidPn(&A, &c));
   return V.held || asked != listed || asked != done ? -1 : asked;
}

static int modes(void)
{
   vidpn_fresh();
   CHECK(modality(D3DKMDT_EPT_NOPIVOT) == STATUS_SUCCESS && !V.held && V.sources == SIZES && V.targets == 1 && V.updates == 1);
#ifndef GW_SCALED
   CHECK(V.new_source.Type == D3DKMDT_RMT_GRAPHICS && V.new_source.Format.Graphics.PrimSurfSize.cx == W && V.new_source.Format.Graphics.PrimSurfSize.cy == H);
   CHECK(V.new_source.Format.Graphics.Stride == PITCH && V.new_source.Format.Graphics.PixelFormat == D3DDDIFMT_A8R8G8B8);
#endif
   CHECK(V.new_target.VideoSignalInfo.ActiveSize.cx == W && V.new_target.VideoSignalInfo.VSyncFreq.Numerator == 60 && V.new_target.Preference == D3DKMDT_MP_PREFERRED);
   CHECK(source_ok(&V.new_source) && target_ok(&V.new_target)); /* what we offer passes our own judge */
   CHECK(V.path.ContentTransformation.ScalingSupport.Identity && V.path.ContentTransformation.ScalingSupport.Stretched == (SIZES > 1));
   CHECK(V.path.ContentTransformation.RotationSupport.Identity && !V.path.ContentTransformation.RotationSupport.Rotate90);
   vidpn_fresh();
   CHECK(modality(D3DKMDT_EPT_VIDPNSOURCE) == STATUS_SUCCESS && !V.held && !V.sources && V.targets == 1);
   vidpn_fresh();
   CHECK(modality(D3DKMDT_EPT_VIDPNTARGET) == STATUS_SUCCESS && !V.held && V.sources == SIZES && !V.targets);
   vidpn_fresh();
   V.twice = 1;
   CHECK(modality(D3DKMDT_EPT_NOPIVOT) == STATUS_SUCCESS && !V.held);
   both();
   CHECK(verdict() == 1 && !V.sources && !V.targets);
   both(); V.paths = 0;
   CHECK(verdict() == 1 && !V.sources && !D.dp.active);
   both(); V.paths = 2;
   CHECK(verdict() == 0);
   both(); V.source.Format.Graphics.PrimSurfSize.cy++;
   CHECK(verdict() == 0);
   both(); V.source.Format.Graphics.VisibleRegionSize.cx--;
   CHECK(verdict() == 0);
   both(); V.source.Format.Graphics.PixelFormat = D3DDDIFMT_R5G6B5;
   CHECK(verdict() == 0);
   both(); V.target.VideoSignalInfo.ActiveSize.cx++;
   CHECK(verdict() == 0);
   both(); V.target.VideoSignalInfo.VSyncFreq.Numerator = 120;
   CHECK(verdict() == 0);
   both(); V.path.ContentTransformation.Rotation = D3DKMDT_VPPR_ROTATE90;
   CHECK(verdict() == 0);
   both(); V.path.ContentTransformation.Scaling = NOT_OURS;
   CHECK(verdict() == 0);
   DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH u = {.VidPnPresentPathInfo = V.path};
   CHECK(!NT_SUCCESS(UpdateActiveVidPnPresentPath(&A, &u)));
   u.VidPnPresentPathInfo.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
   CHECK(NT_SUCCESS(UpdateActiveVidPnPresentPath(&A, &u)));
   vidpn_fresh(); target_mode(); /* half pinned: fine as a question, not as an order */
   DXGKARG_COMMITVIDPN c = {.hFunctionalVidPn = VIDPN};
   CHECK(!NT_SUCCESS(CommitVidPn(&A, &c)) && !V.held);
   DXGKARG_ISSUPPORTEDVIDPN q = {.hDesiredVidPn = VIDPN};
   CHECK(IsSupportedVidPn(&A, &q) == STATUS_SUCCESS && q.IsVidPnSupported);
   q.hDesiredVidPn = NULL;
   CHECK(IsSupportedVidPn(&A, &q) == STATUS_SUCCESS && q.IsVidPnSupported);
   both();
   CHECK(CommitVidPn(&A, &c) == STATUS_SUCCESS && D.dp.active);
   c.Flags.PathPoweredOff = 1;
   CHECK(CommitVidPn(&A, &c) == STATUS_SUCCESS && !D.dp.active);
   c.Flags.PathPoweredOff = 0;
   CHECK(CommitVidPn(&A, &c) == STATUS_SUCCESS && D.dp.active);

   DXGKARG_RECOMMENDMONITORMODES m = {.pMonitorSourceModeSetInterface = &MI};
   V.twice = 0;
   CHECK(RecommendMonitorModes(&A, &m) == STATUS_SUCCESS && !V.held && V.monitor.VideoSignalInfo.ActiveSize.cy == H);
   V.twice = 1;
   CHECK(RecommendMonitorModes(&A, &m) == STATUS_SUCCESS && !V.held);
   DXGKARG_UPDATEMONITORLINKINFO l = {0};
   l.MonitorLinkInfo.Capabilities.Value = ~0u;
   CHECK(UpdateMonitorLinkInfo(&A, &l) == STATUS_SUCCESS && !l.MonitorLinkInfo.Capabilities.Value);
   return 0;
}

#ifndef GW_REFRESH
static int child(void)
{
   DXGK_CHILD_DESCRIPTOR c[2] = {0};
   DXGK_CHILD_STATUS s = {.Type = StatusConnection};
   CHECK(QueryChildRelations(&A, c, sizeof(c)) == STATUS_SUCCESS && c[0].ChildDeviceType == TypeVideoOutput && !c[1].ChildDeviceType);
   CHECK(c[0].ChildCapabilities.HpdAwareness == HpdAwarenessAlwaysConnected && c[0].ChildCapabilities.Type.VideoOutput.InterfaceTechnology == D3DKMDT_VOT_INTERNAL);
   CHECK(QueryChildStatus(&A, &s, TRUE) == STATUS_SUCCESS && s.HotPlug.Connected);
   CHECK(QueryDeviceDescriptor(&A, 0, NULL) == STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED);
   struct dp_fb saved = D.fb;
   uint8_t e[129] = {0};
   DXGK_DEVICE_DESCRIPTOR d = {.DescriptorBuffer=e, .DescriptorLength=128};
   CHECK(QueryDeviceDescriptor(&A, 0, &d) == STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED);
   D.fb = (struct dp_fb){NULL,1220,2712,4880};
   CHECK(QueryDeviceDescriptor(&A, 0, &d) == STATUS_SUCCESS && e[1]==255 && e[18]==1 && e[19]==4 && !e[126]);
   unsigned sum=0;
   for (unsigned j=0;j<128;j++) sum+=e[j];
   CHECK(!(sum&255) && !e[128] && e[75]==0xfc && !memcmp(e+77,"TianMa N16\n  ",13));
   D3DKMDT_VIDEO_SIGNAL_INFO v;
   signal_info(&v);
   CHECK(v.TotalSize.cx==1300 && v.TotalSize.cy==2740 && v.PixelRate==213720000 && v.HSyncFreq.Numerator==164400);
   CHECK((e[54]+256*e[55])*10000u==v.PixelRate && e[56]==196 && e[57]==80 && e[58]==0x40 && e[59]==152 && e[60]==28 && e[61]==0xa0);
   CHECK(e[66]==70 && e[67]==154 && !e[68] && e[21]==7 && e[22]==15);
   d.DescriptorOffset=127; d.DescriptorLength=2;
   CHECK(QueryDeviceDescriptor(&A,0,&d)==STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
   d.DescriptorLength=1;
   CHECK(QueryDeviceDescriptor(&A,0,&d)==STATUS_SUCCESS && e[0]==e[127]);
   d.DescriptorOffset=~0u;
   CHECK(QueryDeviceDescriptor(&A,0,&d)==STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
   policy_status=STATUS_ACCESS_DENIED; /* SOFTWARE is not there yet at boot */
   read_edid_policy();
   CHECK(!D.no_edid);
   policy_status=STATUS_SUCCESS; policy_value=1;
   read_edid_policy();
   CHECK(QueryDeviceDescriptor(&A,0,&d)==STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED);
   signal_info(&v);
   CHECK(v.TotalSize.cx==1220 && v.TotalSize.cy==2712 && v.PixelRate==1220*2712*60);
   policy_value=0;
   read_edid_policy();
   CHECK(!D.no_edid);
   d.DescriptorOffset=0; d.DescriptorLength=~0u;
   CHECK(QueryDeviceDescriptor(&A,0,&d)==STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
   d.DescriptorLength=1; d.DescriptorBuffer=NULL;
   CHECK(QueryDeviceDescriptor(&A,0,&d)==STATUS_INVALID_PARAMETER);
   D.fb=saved;
   return 0;
}
#endif

static NTSTATUS map_pages(HANDLE h, UINT at, UINT pfn)
{
   static struct { MDL m; PFN_NUMBER pfn[4]; } mdl;
   DXGKARG_BUILDPAGINGBUFFER b = {.Operation = DXGK_OPERATION_MAP_APERTURE_SEGMENT};
   mdl.pfn[0] = 63; /* not ours: MdlOffset skips it */
   mdl.pfn[1] = pfn;
   mdl.pfn[2] = pfn + 1;
   b.MapApertureSegment.hAllocation = h;
   b.MapApertureSegment.OffsetInPages = at;
   b.MapApertureSegment.NumberOfPages = 2;
   b.MapApertureSegment.pMdl = &mdl.m;
   b.MapApertureSegment.MdlOffset = 1;
   return BuildPagingBuffer(&A, &b);
}
static void unmap_pages(HANDLE h, UINT at)
{
   DXGKARG_BUILDPAGINGBUFFER b = {.Operation = DXGK_OPERATION_UNMAP_APERTURE_SEGMENT};
   b.UnmapApertureSegment.hAllocation = h;
   b.UnmapApertureSegment.OffsetInPages = at;
   b.UnmapApertureSegment.NumberOfPages = 2;
   if (!NT_SUCCESS(BuildPagingBuffer(&A, &b)))
      blocks = -1000;
}

static int colour_tests(void)
{
   static D3DDDI_GAMMA_RAMP_RGB256x3x16 lut;
   static D3DDDI_GAMMA_RAMP_DXGI_1 dx;
   static D3DKMDT_COLORSPACE_TRANSFORM_MATRIX_V2 v;
   static D3DKMDT_3x4_COLORSPACE_TRANSFORM m;
   DXGK_QUERYTARGETGAMMACAPSIN in = {0};
   DXGK_TARGET_GAMMA_CAPS caps;
   DXGKARG_QUERYADAPTERINFO q = {.Type=DXGKQAITYPE_QUERYTARGETGAMMACAPS,.pInputData=&in,.InputDataSize=sizeof(in),.pOutputData=&caps,.OutputDataSize=sizeof(caps)};
   CHECK(!QueryAdapterInfo(&A,&q) && caps.Version==1 && caps.ColorMatrix3x3Cap.MatrixSizeX==3 && caps.LookupTable1DRegammaCap.NumberOfLUTEntries==4096);
   q.OutputDataSize--;
   CHECK(QueryAdapterInfo(&A,&q)==STATUS_BUFFER_TOO_SMALL);
   q.OutputDataSize++;
   in.TargetId=1;
   CHECK(!NT_SUCCESS(QueryAdapterInfo(&A,&q)));
   for (unsigned j=0;j<256;j++) lut.Red[j]=lut.Green[j]=lut.Blue[j]=(USHORT)(257*j);
   DXGKARG_SETTARGETGAMMA a={.GammaRamp={D3DDDI_GAMMARAMP_RGB256x3x16,sizeof(lut),{.pRgb256x3x16=&lut}}};
   CHECK(!SetTargetGamma(&A,&a) && !D.colour.active);
   struct allocation *current=primary_with(D.dp.want.stamp);
   CHECK(current && current->surface.bytes);
   uint64_t saved=current->surface.bytes;
   current->surface.bytes=1;
   struct dp_image bad=D.dp.want;
   bad.epoch=D.dp.epoch;
   CHECK(!copy_frame(&bad,0) && !mapped);
   current->surface.bytes=saved;
   lut.Red[34]=65535;
   before_copy=&a; A.started=1; A.thread=(PETHREAD)2;
   int runs=gpu_runs;
   dp_tick(&D.dp);
   CHECK(gpu_runs==runs && screen[2]==255 && D.dp.dirty);
   before_copy=NULL; A.started=0; A.thread=NULL;
   dp_tick(&D.dp);
   CHECK(!D.dp.dirty);
   DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH u={0};
   u.VidPnPresentPathInfo.GammaRamp=a.GammaRamp;
   CHECK(!UpdateActiveVidPnPresentPath(&A,&u) && D.colour.active && D.dp.dirty);
   u.VidPnPresentPathInfo.ContentTransformation.Rotation=D3DKMDT_VPPR_ROTATE90;
   u.VidPnPresentPathInfo.GammaRamp=(D3DKMDT_GAMMA_RAMP){.Type=D3DDDI_GAMMARAMP_DEFAULT};
   CHECK(!NT_SUCCESS(UpdateActiveVidPnPresentPath(&A,&u)) && D.colour.active);
   lut.Red[34]=0;
   dp_tick(&D.dp);
   CHECK(screen[0]==34 && screen[1]==34 && screen[2]==255 && screen[3]==34 && screen[W*4*H-2]==255 && screen[W*4*H]==0xee);
   struct dp_image queued=D.dp.want;
   queued.epoch=D.dp.epoch;
   both();
   DXGKARG_COMMITVIDPN off={.hFunctionalVidPn=VIDPN,.Flags.PathPoweredOff=1};
   CHECK(!CommitVidPn(&A,&off) && D.colour.active);
   screen[2]=19;
   CHECK(!copy_frame(&queued,0) && screen[2]==19);
   off.Flags.PathPoweredOff=0;
   CHECK(!CommitVidPn(&A,&off) && D.colour.active);
   dp_tick(&D.dp);
   CHECK(screen[2]==255);
   a.GammaRamp.DataSize--;
   CHECK(!NT_SUCCESS(SetTargetGamma(&A,&a)) && D.colour.active);
   /* A ramp we cannot read must never cost the mode: black screen at the first commit. */
   both(); V.path.GammaRamp=a.GammaRamp;
   CHECK(verdict()==1 && D.colour.active);
   u.VidPnPresentPathInfo=V.path;
   u.VidPnPresentPathInfo.ContentTransformation.Scaling=D3DKMDT_VPPS_IDENTITY;
   u.VidPnPresentPathInfo.ContentTransformation.Rotation=D3DKMDT_VPPR_IDENTITY;
   CHECK(UpdateActiveVidPnPresentPath(&A,&u)==STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED && D.colour.active);
   V.path.GammaRamp.Type=D3DDDI_GAMMARAMP_DEFAULT;
   V.path.GammaRamp.DataSize=4; /* DEFAULT means identity, whatever else is there */
   CHECK(verdict()==1 && !D.colour.active);
   dx.Scale=(D3DDDI_DXGI_RGB){1,1,1};
   for (unsigned j=0;j<1025;j++) dx.GammaCurve[j]=(D3DDDI_DXGI_RGB){j/1024.f,j/1024.f,j/1024.f};
   a.GammaRamp=(D3DKMDT_GAMMA_RAMP){D3DDDI_GAMMARAMP_DXGI_1,sizeof(dx),{.pDxgi1=&dx}};
   CHECK(!SetTargetGamma(&A,&a) && !D.colour.active);
   dx.Scale.Blue=0;
   CHECK(!SetTargetGamma(&A,&a)); dp_tick(&D.dp);
   CHECK(!screen[0] && screen[1]==34 && screen[2]==34);
   for (unsigned j=0;j<4096;j++) m.LookupTable1D[j]=(D3DDDI_DXGI_RGB){j/4095.f,j/4095.f,j/4095.f};
   m.ScalarMultiplier=1;
   m.ColorMatrix3x4[0][0]=m.ColorMatrix3x4[1][1]=m.ColorMatrix3x4[2][2]=1;
   a.GammaRamp=(D3DKMDT_GAMMA_RAMP){D3DDDI_GAMMARAMP_MATRIX_3x4,sizeof(m),{.p3x4=&m}};
   CHECK(!SetTargetGamma(&A,&a) && !D.colour.active);
   uint32_t nan=0x7fc00000;
   memcpy(&m.ColorMatrix3x4[1][3],&nan,4);
   CHECK(!NT_SUCCESS(SetTargetGamma(&A,&a)) && !D.colour.active);
   m.ColorMatrix3x4[1][3]=1;
   CHECK(!SetTargetGamma(&A,&a)); dp_tick(&D.dp);
   CHECK(screen[0]==34 && screen[1]==255 && screen[2]==34);
   a.GammaRamp=(D3DKMDT_GAMMA_RAMP){D3DDDI_GAMMARAMP_MATRIX_V2,sizeof(v),{.pMatrixV2=&v}};
   v.StageControlLookupTable1DDegamma=1;
   for (unsigned j=0;j<4096;j++) v.LookupTable1DDegamma[j]=(D3DDDI_DXGI_RGB){0,1,0};
   v.StageControlColorMatrix3x3=1; v.ColorMatrix3x3[0][1]=1;
   CHECK(!SetTargetGamma(&A,&a)); dp_tick(&D.dp);
   CHECK(!screen[0] && !screen[1] && screen[2]==255);
   v.StageControlLookupTable1DDegamma=0; v.StageControlColorMatrix3x3=0;
   v.StageControlLookupTable1DRegamma=1;
   v.LookupTable1DRegamma[4095].Red=0.5f;
   CHECK(!SetTargetGamma(&A,&a)); dp_tick(&D.dp);
   CHECK(screen[2]==128);
   v.StageControlLookupTable1DRegamma=3;
   CHECK(!NT_SUCCESS(SetTargetGamma(&A,&a)));
   v.StageControlLookupTable1DDegamma=v.StageControlColorMatrix3x3=v.StageControlLookupTable1DRegamma=2;
   CHECK(!SetTargetGamma(&A,&a) && !D.colour.active);
   a.GammaRamp.Data.pRaw=NULL;
   CHECK(!NT_SUCCESS(SetTargetGamma(&A,&a)));
   a.GammaRamp.Data.pMatrixV2=&v;
   /* Night light sends ramps all the time: they must not fill the journal. */
   LONG before=journal_next;
   for (unsigned j=0;j<200;j++) CHECK(!SetTargetGamma(&A,&a));
   CHECK(journal_next-before<=64);
   a.TargetId=1;
   CHECK(!NT_SUCCESS(SetTargetGamma(&A,&a)));
   dp_tick(&D.dp);
   CHECK(screen[2]==34);
   return 0;
}

/* The 0x117 dump: the job on the GPU, its look, the end of the log; never past the buffer. */
static int report(void)
{
   static uint8_t to[sizeof(dbg) + 64];
   static struct gg_ib ibs[EX_FIFO][GG_MAX_IBS];
   struct ex ex = A.ex; struct hw_job job = A.hw.job;
   DXGKARG_COLLECTDBGINFO a = {.Reason = 0x117, .pBuffer = to, .BufferSize = sizeof(to)};
   A.ex.ibs = ibs; A.ex.head = 65; A.ex.tail = 67; A.ex.running = 1; A.ex.lost = 0;
   A.ex.fifo[1] = (struct ex_entry){.fence = 77, .kind = EX_RUN, .slot = 5, .count = 40};
   for (uint32_t i = 0; i < 40; i++) ibs[1][i] = (struct gg_ib){.iova = 0x1000 * i, .dwords = i + 1};
   A.hw.job = (struct hw_job){.started = 123, .ibs = ibs[1], .count = 40, .fence = 77, .slot = 5, .looked = 1};
   hw_fault.va = 0xabc000;
   for (int i = 0; i < 70; i++) note(L_TEMP, 0, 0, 0); /* more than the dump takes */
   note(L_LOST, 9, 8, 7);
   memset(to, 0xa5, sizeof(to));
   CHECK(CollectDbgInfo(&A, &a) == STATUS_SUCCESS && to[0] == 'G' && to[1] == 'W' && to[2] == 'D' && to[3] == 'B' && dump_room == 64 && to[sizeof(dbg)] == 0xee);
   CHECK(dbg.reason == 0x117 && dbg.fence == 77 && dbg.slot == 5 && dbg.count == 40 && dbg.looked && dbg.started == 123 && dbg.fault.va == 0xabc000);
   CHECK(dbg.ib[31].iova == 0x1f000 && dbg.ib[31].dwords == 32 && dbg.head == 65 && dbg.tail == 67);
   uint32_t n = min(dbg.journal_end, 64u);
   CHECK(dbg.journal_end == (uint32_t)journal_next && dbg.e[n - 1].what == L_CALL && dbg.e[n - 2].what == L_LOST && dbg.e[n - 2].c == 7);
   A.hw.job.fence = 76; /* the look belongs to an older job */
   CHECK(CollectDbgInfo(&A, &a) == STATUS_SUCCESS && !dbg.looked && !dbg.started && dbg.fence == 77);
   A.ex.running = 0;
   memset(to, 0xa5, sizeof(to));
   a.BufferSize = 100;
   CHECK(CollectDbgInfo(&A, &a) == STATUS_SUCCESS && !dbg.fence && !dbg.ib[1].dwords && !dump_room && to[100] == 0xa5 && to[99] != 0xa5);
   a.pBuffer = NULL;
   CHECK(CollectDbgInfo(&A, &a) == STATUS_SUCCESS);
   A.ex = ex; A.hw.job = job; hw_fault.va = 0;
   return 0;
}

/* From ResetFromTimeout to RestartFromTimeout the primary's pages may be anybody's: neither engine nor CPU reads them. */
static void reset_lock(void) { }
static int timeouts(HANDLE shown)
{
   static const struct ex_os fake = {reset_lock, reset_lock, NULL, NULL, NULL};
   static struct ex saved;
   DXGKARG_SETVIDPNSOURCEADDRESS f = {.PrimarySegment = 1, .PrimaryAddress.QuadPart = 24 * PAGE_SIZE, .hAllocation = shown};
   saved = A.ex;
   A.ex.os = &fake;
   A.ex.hw = &A.hw;
   memset(phys + 8 * PAGE_SIZE, 0x66, 2 * PAGE_SIZE);
   journal.n = journal_next + 1;
   order=0; journal.n=0;
#ifdef GW_DDR_VOTE
   uint32_t over = A.ex.votes_over;
   ddr.until = ~0ull;
#endif
   CHECK(ResetFromTimeout(&A) == STATUS_SUCCESS);
#ifdef GW_DDR_VOTE
   CHECK(!ddr.until && A.ex.votes_over == over + 1 && A.ex.vote == 2); /* a raise from before the reset is over */
#endif
   CHECK(!order); /* flips are held: no registry write or disk flush, the logger saves within a second */
   int told = notified;
   CHECK(SetVidPnSourceAddress(&A, &f) == STATUS_SUCCESS);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33 && screen[W * 4 * H - 1] == 0x33);
   f.PrimaryAddress.QuadPart = 16 * PAGE_SIZE;
   f.hAllocation = NULL;
   CHECK(SetVidPnSourceAddress(&A, &f) == STATUS_SUCCESS); /* another address: VSync goes on */
   dp_tick(&D.dp);
   CHECK(notified == told + 1 && D.dp.shown == 24 * PAGE_SIZE);
   f.PrimaryAddress.QuadPart = 24 * PAGE_SIZE;
   f.hAllocation = shown;
   CHECK(SetVidPnSourceAddress(&A, &f) == STATUS_SUCCESS);
   CHECK(RestartFromTimeout(&A) == STATUS_SUCCESS);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x66 && D.dp.wanted == D.dp.done);
   memset(phys + 8 * PAGE_SIZE, 0x33, 2 * PAGE_SIZE);
   dp_damage(&D.dp);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);
   A.ex = saved;
   return 0;
}

static int scanout(void)
{
   D3DKMDT_SHAREDPRIMARYSURFACEDATA p = {W, H, D3DDDIFMT_A8R8G8B8, {60, 1}, 0};
   DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA g = {.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE, .pCreateSharedPrimarySurfaceData = &p};
   struct gw_surface s;
   DXGK_ALLOCATIONINFO o;

   CHECK(GetStandardAllocationDriverData(&A, &g) == STATUS_SUCCESS && g.AllocationPrivateDriverDataSize == sizeof(s) && !g.ResourcePrivateDriverDataSize);
   g.pAllocationPrivateDriverData = &s;
   CHECK(GetStandardAllocationDriverData(&A, &g) == STATUS_SUCCESS && s.flags == GW_PRIMARY && s.pitch == PITCH && s.bytes == 0x10000 && s.format == 87);
   s.bytes = 2 * PAGE_SIZE; /* another driver may create it smaller */
   p.Width++;
   CHECK(!NT_SUCCESS(GetStandardAllocationDriverData(&A, &g)));
   D3DKMDT_GDISURFACEDATA gdi = {.Width = 5, .Height = 5, .Format = D3DDDIFMT_A8R8G8B8, .Type = D3DKMDT_GDISURFACE_EXISTINGSYSMEM};
   g.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_GDISURFACE;
   g.pCreateGdiSurfaceData = &gdi;
   struct gw_surface other;
   g.pAllocationPrivateDriverData = &other;
   CHECK(GetStandardAllocationDriverData(&A, &g) == STATUS_NOT_SUPPORTED);
   gdi.Type = D3DKMDT_GDISURFACE_TEXTURE;
   CHECK(GetStandardAllocationDriverData(&A, &g) == STATUS_SUCCESS && gdi.Pitch == PITCH && !(other.flags & GW_PRIMARY));

   struct gw_surface bad = s;
   bad.pitch = 320; /* gs_valid() takes it, the screen does not */
   bad.bytes = 4 * PAGE_SIZE;
   int before = blocks;
   CHECK(!NT_SUCCESS(create(&bad, sizeof(bad), &o)) && blocks == before);
   HANDLE buffer[2];
   for (UINT i = 0; i < 2; i++) {
      s.flags = i ? GW_PRIMARY : GW_PRIMARY | GW_CACHED; /* whatever its creator asks, never cached */
      CHECK(create(&s, sizeof(s), &o) == STATUS_SUCCESS && o.Size == 2 * PAGE_SIZE && o.FlagsWddm2.AccessedPhysically && !o.FlagsWddm2.Cached);
      buffer[i] = o.hAllocation;
   }
   primary = buffer[0];
   struct gw_alloc plain = {GW_MAGIC, GW_CACHED, 5000};
   CHECK(create(&plain, sizeof(plain), &o) == STATUS_SUCCESS);
   HANDLE other_owner = o.hAllocation;
   DXGKARG_DESCRIBEALLOCATION d = {.hAllocation = other_owner};
   CHECK(!NT_SUCCESS(DescribeAllocation(&A, &d)));
   d.hAllocation = primary;
   CHECK(DescribeAllocation(&A, &d) == STATUS_SUCCESS && d.Width == W && d.Height == H && d.Format == D3DDDIFMT_A8R8G8B8 && d.Rotation == D3DDDI_ROTATION_IDENTITY);
   ((struct allocation *)primary)->surface.rotation = D3DDDI_ROTATION_270; CHECK(!DescribeAllocation(&A, &d) && d.Rotation == D3DDDI_ROTATION_270);
   ((struct allocation *)primary)->surface.rotation = 0;
   DXGK_OPENALLOCATIONINFO oi[2] = {{.hAllocation = 7}, {.hAllocation = 8}};
   DXGKARG_OPENALLOCATION open = {.NumAllocations = 2, .pOpenAllocation = oi};
   struct mmu_process screen_owner = {.slot = 11};
   struct device opener = {.process = &screen_owner};
   LONG before_open = journal_next;
   CHECK(OpenAllocation(&opener, &open) == STATUS_SUCCESS && oi[0].hDeviceSpecificAllocation == primary && !oi[1].hDeviceSpecificAllocation && !handles_held);
   CHECK(journal_next == before_open + 2 && journal.e[before_open].what == L_DISPLAY && journal.e[before_open].a == 38 && journal.e[before_open].b == 11);
   CHECK(journal.e[before_open+1].a == 40 && journal.e[before_open+1].c == 3ull << 32);
   CHECK(!OpenAllocation(&opener, &open) && journal_next == before_open + 2);
   primary = other_owner;
   open.NumAllocations = 1;
   screen_owner.screen_flags = 0;
   CHECK(!OpenAllocation(&opener, &open) && !oi[0].hDeviceSpecificAllocation && journal_next == before_open + 2);
   primary = buffer[0];
   CHECK(!OpenAllocation(&opener, &open) && oi[0].hDeviceSpecificAllocation == primary);

   /* two buffers in the aperture, pages 16 and 24, physical pages 4 and 8 */
   for (UINT i = 0; i < 2; i++) {
      CHECK(map_pages(buffer[i], 16 + i * 8, 4 + i * 4) == STATUS_SUCCESS);
      memset(phys + (4 + i * 4) * PAGE_SIZE, 0x11 * (i + 1), 2 * PAGE_SIZE);
   }
   memset(phys + 12 * PAGE_SIZE, 0x99, 2 * PAGE_SIZE); /* not for the screen */
   memset(screen, 0xee, sizeof(screen));
   CHECK(ControlInterrupt(&A, DXGK_INTERRUPT_CRTC_VSYNC, TRUE) == STATUS_SUCCESS);
   DXGKARG_SETVIDPNSOURCEADDRESS f = {.PrimarySegment = 1, .PrimaryAddress.QuadPart = 16 * PAGE_SIZE, .hAllocation = buffer[0]};
   CHECK(SetVidPnSourceAddress(&A, &f) == STATUS_SUCCESS && !notified && screen[0] == 0xee);
   dp_tick(&D.dp);
   CHECK(notified == 1 && dpcs == 1 && last.InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 && D.dp.shown == 16 * PAGE_SIZE && !last.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId);
   CHECK(screen[0] == 0x11 && screen[W * 4 * H - 1] == 0x11 && screen[W * 4 * H] == 0xee && !mapped && cache == MmWriteCombined);
   CHECK(D.stats.cpu.count == 1 && D.stats.cpu.total == 1 && D.stats.cpu.longest == 1 && !D.stats.gpu.count);
   D.force_cpu = A.started = 1;
   A.thread = (PETHREAD)2;
   f.PrimaryAddress.QuadPart = 24 * PAGE_SIZE;
   f.hAllocation = NULL; /* legal: the mapping knows its owner */
   DXGK_PRIMARYCONTEXTDATA ctx = {.SegmentId=1, .SegmentAddress=f.PrimaryAddress}, *pc=&ctx;
   DXGK_MULTIPLANE_OVERLAY_PLANE3 plane={0}, *pp=&plane;
   DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 mpo={.PlaneCount=1, .ppPlanes=&pp};
   PDXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 set3=slots.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3;
   mpo.PlaneCount=0;
   CHECK(!set3(&A,&mpo) && D.dp.wanted == D.dp.done);
   mpo.PlaneCount=1;
   CHECK(!set3(&A,&mpo) && D.dp.have && D.dp.wanted == D.dp.done); /* disabled, no ID: panel off or primary destruction */
   plane.InputFlags.Enabled=1; plane.ContextCount=1; plane.ppContextData=&pc; plane.PresentId=0x100000007ull;
   CHECK(!set3(&A,&mpo) && D.dp.have);
   plane.InputFlags.Enabled=0; plane.PresentId=0;
   CHECK(!set3(&A,&mpo)); /* the pending flip keeps its ID */
   plane.InputFlags.Enabled=1; plane.PresentId=0x100000007ull;
   vsync();
   CHECK(!info.PresentId);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x22 && D.dp.shown == 24 * PAGE_SIZE && cache == MmWriteCombined);
   CHECK(info.PresentId==plane.PresentId && !info.LayerIndex && !info.Flags.Value && last.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask==1 && last.Flags.Value==1);
   plane.InputFlags.Enabled=0; plane.PresentId++;
   CHECK(!set3(&A,&mpo) && D.dp.have);
   dp_tick(&D.dp);
   CHECK(info.PresentId==plane.PresentId && screen[0]==0x22);
   /* what the copy does not do is logged, once each, and changes nothing */
   const RECT whole = {0, 0, W, H};
   plane.InputFlags.Enabled=1;
   plane.PlaneAttributes.SrcRect = plane.PlaneAttributes.DstRect = plane.PlaneAttributes.ClipRect = whole;
   D.odd_flips=0;
   LONG quiet_log=journal_next;
   for (UINT i = 0; i < 9; i++) {
      LONG at = journal_next;
      if (i == 1 || i == 2) plane.PlaneAttributes.DstRect.right = W - 1;
      else plane.PlaneAttributes.DstRect = whole;
      plane.PlaneAttributes.ClipRect.top = i == 3;
      mpo.PlaneCount = i == 4 || i == 5 ? 2 : 1;
      plane.InputFlags.FlipImmediate = i == 6 || i == 7;
      plane.InputFlags.FlipImmediateNoTearing = i == 8;
      CHECK(!set3(&A,&mpo) && !plane.OutputFlags.Value && journal_next == at + 1 + (i == 1 || i == 4 || i == 6));
      if (i == 1) CHECK(journal.e[at].what == L_DISPLAY && journal.e[at].a == 23 && journal.e[at].b == 0x200000001ull && journal.e[at].c == ((uint64_t)(W - 1) << 16 | H));
      if (i == 4) CHECK(journal.e[at].b >> 32 == 1);
      if (i == 6) CHECK(journal.e[at].b == 0x400000003ull);
   }
   CHECK(journal_next == quiet_log + 12);
   mpo.PlaneCount=1; plane.InputFlags.Value=0;
   dp_tick(&D.dp);
   D.stats.cpu.count = 2;
   CHECK(D.stats.cpu.count == 2 && !D.stats.gpu.count);
   CHECK(prio_low == 8 && prio != 8); /* lowered for the CPU copy, and back */
   D.force_cpu = 0;
   race = 1;
   dp_damage(&D.dp);
   dp_tick(&D.dp);
   CHECK(waits == 1 && !A.ex.copy && !gpu_runs && D.stats.timeouts == 1 && D.stats.cpu.count == 3);
   race = 2;
   slow = 600000; /* past the deadline, but copied */
   dp_damage(&D.dp);
   dp_tick(&D.dp);
   CHECK(waits == 3 && gpu_runs == 1 && !D.disabled && !critical && !holding && D.stats.gpu.count == 1 && D.stats.cpu.count == 3);
   struct copy_stats kept = D.stats;
   int kept_waits = waits;
   for (late_copy = 1; late_copy <= 3; late_copy++) { /* only a copy that hangs ends GPU copies */
      race = 2;
      dp_damage(&D.dp);
      dp_tick(&D.dp);
      CHECK(D.disabled == (late_copy == 3) && D.stats.gpu.count == (late_copy == 1 ? 1u : 2u));
   }
   late_copy = D.disabled = A.ex.acked = 0;
   /* a mode change hides the source during a tick: old picture for that tick, then black, and no failure in the log */
   DXGKARG_SETVIDPNSOURCEVISIBILITY see = {.Visible = 1};
   struct dp_page *page = &D.aperture[D.dp.want.address / PAGE_SIZE];
   uint32_t owner = page->stamp, lost = D.dp.failed;
   uint8_t pixel = screen[0];
   int at = journal_next;
   hide = 1;
   dp_damage(&D.dp);
   dp_tick(&D.dp);
   CHECK(!hide && pixel && screen[0] == pixel && D.dp.failed == lost + 1);
   CHECK(journal_next == at + 1 && journal.e[at].what == L_DISPLAY && journal.e[at].a == 9);
   dp_tick(&D.dp);
   CHECK(!screen[0]);
   page->stamp = 0; /* visible again and the pages are gone: a real failure, same address, is logged */
   CHECK(SetVidPnSourceVisibility(&A, &see) == STATUS_SUCCESS);
   dp_tick(&D.dp);
   CHECK(journal_next == at + 3 && journal.e[at + 2].what == L_SHOW_FAILED);
   page->stamp = owner;
   D.force_cpu = 1;
   dp_tick(&D.dp);
   CHECK(screen[0] == pixel); /* back without a new flip */
   D.stats = kept;
   waits = kept_waits;
   D.force_cpu = A.started = 0;
   A.thread = NULL;

   int colour_result=colour_tests();
   if (colour_result) return colour_result;
   /* a finished job drew on it */
   memset(phys + 8 * PAGE_SIZE, 0x33, 2 * PAGE_SIZE);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x22);
   struct ex_entry *job = &A.ex.fifo[A.ex.head % EX_FIFO];
   struct ex_entry prior = *job;
   uint64_t completed = 0;
   *job = (struct ex_entry){.kind=EX_RUN, .slot=1, .ticket={.completed=&completed, .offscreen=1}};
   A.mmu.processes[1].slot = 1;
   CHECK(notify(EX_COMPLETED, 5, 5) && !D.dp.dirty);
   for (int flag = 1; flag <= 2; flag++) {
      A.mmu.processes[1].screen_flags = flag; /* opened after submit */
      CHECK(notify(EX_COMPLETED, 5, 5) && D.dp.dirty);
      D.dp.dirty = 0;
   }
   A.mmu.processes[1].screen_flags = 0;
   CHECK(notify(EX_PREEMPTED, 5, 5) && D.dp.dirty);
   D.dp.dirty = 0;
   job->ticket.completed = NULL;
   CHECK(notify(EX_COMPLETED, 5, 5) && D.dp.dirty);
   A.mmu.processes[1].slot = 0;
   *job = prior;
   D.dp.dirty = 0;
   CHECK(notify(EX_COMPLETED, 5, 5));
   CHECK(notify(EX_REPLAY, 23, 9));
   CHECK(last.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED && last.DmaCompleted.SubmissionFenceId == 23);
   CHECK(journal.e[journal_next-1].what == L_UNEXPECTED && journal.e[journal_next-1].a == 16 &&
         journal.e[journal_next-1].b == 23 && journal.e[journal_next-1].c == 9);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);

   /* that flip came without a handle: other primaries come and go, the screen goes off and on, and it stays */
   DXGKARG_DESTROYALLOCATION kill = {.NumAllocations = 1, .pAllocationList = &o.hAllocation};
   struct gw_surface third = s;
   for (UINT i = 0; i < 2; i++) {
      CHECK(create(&third, sizeof(third), &o) == STATUS_SUCCESS);
      if (i) /* once with the flip still unresolved */
         SetVidPnSourceAddress(&A, &f);
      CHECK(DestroyAllocation(&A, &kill) == STATUS_SUCCESS && D.dp.have);
      memset(screen, 0, W * 4 * H);
      dp_tick(&D.dp);
      dp_damage(&D.dp);
      dp_tick(&D.dp);
      CHECK(screen[0] == 0x33);
   }
   both();
   DXGKARG_COMMITVIDPN off = {.hFunctionalVidPn = VIDPN, .Flags.PathPoweredOff = 1};
   CHECK(CommitVidPn(&A, &off) == STATUS_SUCCESS);
   dp_tick(&D.dp);
   CHECK(!screen[0]);
   off.Flags.PathPoweredOff = 0;
   CHECK(CommitVidPn(&A, &off) == STATUS_SUCCESS);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);
   V.paths = 0;
   CHECK(CommitVidPn(&A, &off) == STATUS_SUCCESS && !D.dp.have);
   both();
   CHECK(CommitVidPn(&A, &off) == STATUS_SUCCESS);
   SetVidPnSourceAddress(&A, &f);
   dp_tick(&D.dp);
   /* a flip still without an owner, whose allocation is destroyed without an unmap */
   CHECK(create(&third, sizeof(third), &o) == STATUS_SUCCESS && map_pages(o.hAllocation, 32, 20) == STATUS_SUCCESS);
   f.PrimaryAddress.QuadPart = 32 * PAGE_SIZE;
   SetVidPnSourceAddress(&A, &f);
   CHECK(DestroyAllocation(&A, &kill) == STATUS_SUCCESS && !D.dp.have);
   f.PrimaryAddress.QuadPart = 24 * PAGE_SIZE;
   SetVidPnSourceAddress(&A, &f);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);

   int timeout_result = timeouts(buffer[1]);
   if (timeout_result) return timeout_result;

   /* its range goes to somebody else: never shown again, whatever asks for a copy */
   unmap_pages(buffer[1], 24);
   CHECK(map_pages(other_owner, 24, 12) == STATUS_SUCCESS);
   dp_damage(&D.dp);
   dp_visible(&D.dp, 1);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);
   int logged = journal_next, failed = D.dp.failed, told = notified;
   SetVidPnSourceAddress(&A, &f); /* no handle, not a primary */
   for (UINT i = 0; i < 5; i++)
      dp_tick(&D.dp);
   CHECK(screen[0] == 0x33 && (int)D.dp.failed == failed + 5 && notified > told && D.dp.shown == 24 * PAGE_SIZE);
   CHECK(journal_next == logged + 2 && journal.e[logged + 1].what == L_SHOW_FAILED); /* the flip, and one line for five failures */
   f.hAllocation = buffer[1]; /* its handle, somebody else's pages */
   SetVidPnSourceAddress(&A, &f);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);
   /* a flip made for a mapping that went away does not fit the next mapping of the same buffer */
   f.hAllocation = buffer[0];
   f.PrimaryAddress.QuadPart = 16 * PAGE_SIZE;
   uint32_t old = ((struct allocation *)buffer[0])->stamp;
   unmap_pages(buffer[0], 16);
   CHECK(map_pages(buffer[0], 16, 4) == STATUS_SUCCESS && old != ((struct allocation *)buffer[0])->stamp);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x33);
   SetVidPnSourceAddress(&A, &f);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x11);
   /* destroyed while it is on the screen, without an unmap */
   kill.pAllocationList = &buffer[0];
   CHECK(DestroyAllocation(&A, &kill) == STATUS_SUCCESS && !primary_of(buffer[0]) && !D.dp.have);
   memset(phys + 4 * PAGE_SIZE, 0x44, 2 * PAGE_SIZE);
   SetVidPnSourceAddress(&A, &f);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x11);

   /* the panel goes off: what Windows sent in the 0xD1 dump */
   DXGK_MULTIPLANE_OVERLAY_PLANE disabled = {0};
   DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY panel_off = {.Flags.FlipOnNextVSync = 1, .PlaneCount = 1, .pPlanes = &disabled};
   int had = D.dp.have;
   CHECK(SetVidPnSourceAddressWithMultiPlaneOverlay(&A, &panel_off) == STATUS_SUCCESS && D.dp.have == had);

   logged = journal_next;
   sync_broken = 1;
   dp_tick(&D.dp);
   CHECK(D.sync_errors == 1 && journal.e[logged].what == L_SYNC_FAILED);
   sync_broken = 0;
   told = notified;
   dp_tick(&D.dp);
   CHECK(notified == told + 1); /* the lost tick is told by the next one */

   DXGKARG_GETSCANLINE l = {0};
   now = 166666 / 2;
   CHECK(GetScanLine(&A, &l) == STATUS_SUCCESS && !l.InVerticalBlank && l.ScanLine >= H / 2 - 1 && l.ScanLine <= H / 2 + 1);

   UINT w, h;
   D3DDDIFORMAT fmt;
   int before_stop = notified;
   CHECK(SystemDisplayEnable(&A, 0, NULL, &w, &h, &fmt) == STATUS_SUCCESS && w == W && h == H && fmt == D3DDDIFMT_X8R8G8B8);
   SetVidPnSourceAddress(&A, &f);
   dp_tick(&D.dp);
   CHECK(notified == before_stop); /* the stop screen owns the panel */
   static uint8_t line[W * 4 * 2];
   SystemDisplayWrite(&A, line, W, 2, W * 4, 0, H - 1);
   CHECK(!screen[W * 4 * H - 1] && screen[W * 4 * H] == 0xee);
   return 0;
}

#ifdef GW_SCALED
static void small(UINT w, UINT h, D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling)
{
   both();
   V.source.Format.Graphics.PrimSurfSize.cx = V.source.Format.Graphics.VisibleRegionSize.cx = w;
   V.source.Format.Graphics.PrimSurfSize.cy = V.source.Format.Graphics.VisibleRegionSize.cy = h;
   V.path.ContentTransformation.Scaling = scaling;
}
static int sizes(void)
{
   const D3DKMDT_VIDPN_PRESENT_PATH_SCALING_SUPPORT *can = &V.path.ContentTransformation.ScalingSupport;
   D3DKMDT_VIDPN_PRESENT_PATH_SCALING *scaling = &V.path.ContentTransformation.Scaling;
   vidpn_fresh();
   CHECK(!modality(D3DKMDT_EPT_NOPIVOT) && V.sources == 3 && source_ok(&V.new_source) == 3 && V.new_source.Format.Graphics.Stride == PITCH);
   vidpn_fresh(); *scaling = D3DKMDT_VPPS_IDENTITY; /* only the panel size fits a 1:1 path */
   CHECK(!modality(D3DKMDT_EPT_NOPIVOT) && !V.held && V.sources == 1 && source_ok(&V.new_source) == 1);
   vidpn_fresh(); *scaling = D3DKMDT_VPPS_STRETCHED;
   CHECK(!modality(D3DKMDT_EPT_NOPIVOT) && !V.held && V.sources == 3);
   small(30, 12, D3DKMDT_VPPS_UNPINNED);
   CHECK(!modality(D3DKMDT_EPT_NOPIVOT) && !V.sources && !can->Identity && can->Stretched);
   small(W, H, D3DKMDT_VPPS_UNPINNED);
   CHECK(!modality(D3DKMDT_EPT_NOPIVOT) && !V.sources && can->Identity && can->Stretched);
   small(30, 12, D3DKMDT_VPPS_IDENTITY); CHECK(verdict() == 0);
   small(30, 8, D3DKMDT_VPPS_STRETCHED); CHECK(verdict() == 0);
   small(20, 8, D3DKMDT_VPPS_STRETCHED); CHECK(verdict() == 1);
   small(30, 12, D3DKMDT_VPPS_NOTSPECIFIED); CHECK(verdict() == 1);
   small(W, H, D3DKMDT_VPPS_STRETCHED); CHECK(verdict() == 1);
   DXGKARG_QUERYVIDPNHWCAPABILITY hw = {.hFunctionalVidPn = VIDPN};
   CHECK(!QueryVidPnHWCapability(&A, &hw) && !V.held && !hw.VidPnHWCaps.DriverScaling);
   small(30, 12, D3DKMDT_VPPS_STRETCHED);
   CHECK(!QueryVidPnHWCapability(&A, &hw) && !V.held && hw.VidPnHWCaps.DriverScaling && !hw.VidPnHWCaps.DriverRotation);

   /* a primary of the panel size and one of 30x12 */
   struct gw_surface s;
   DXGK_ALLOCATIONINFO o;
   HANDLE buffer[2];
   D3DKMDT_SHAREDPRIMARYSURFACEDATA p = {31, 12, D3DDDIFMT_A8R8G8B8, {60, 1}, 0};
   DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA g = {.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE, .pCreateSharedPrimarySurfaceData = &p};
   CHECK(!NT_SUCCESS(GetStandardAllocationDriverData(&A, &g)));
   g.pAllocationPrivateDriverData = &s;
   g.AllocationPrivateDriverDataSize = sizeof(s);
   for (UINT i = 0; i < 2; i++) {
      p.Width = i ? 30 : W, p.Height = i ? 12 : H;
      CHECK(GetStandardAllocationDriverData(&A, &g) == STATUS_SUCCESS && create(&s, sizeof(s), &o) == STATUS_SUCCESS);
      buffer[i] = o.hAllocation;
      CHECK(map_pages(buffer[i], 40 + i * 8, 32 + i * 8) == STATUS_SUCCESS);
   }
   memset(phys + 32 * PAGE_SIZE, 0x55, 2 * PAGE_SIZE);
   for (UINT y = 0; y < 32; y++) /* left half dark, right half bright; padding and the rows below must never show */
      for (UINT x = 0; x < PITCH; x++)
         phys[40 * PAGE_SIZE + y * PITCH + x] = y > 11 || x >= 120 ? 0xcc : x < 60 ? 0x10 : 0xf0;
   DXGKARG_SETVIDPNSOURCEADDRESS f = {.PrimarySegment = 1};
#define FLIP(i) (f.hAllocation = buffer[i], f.PrimaryAddress.QuadPart = (40 + (i) * 8) * PAGE_SIZE, SetVidPnSourceAddress(&A, &f))
#define BOTH(y) (screen[(y) * W * 4] == 0x10 && screen[(y) * W * 4 + 26 * 4] == 0x10 && screen[(y) * W * 4 + 33 * 4] == 0xf0 && screen[(y) * W * 4 + W * 4 - 1] == 0xf0)
   DXGKARG_COMMITVIDPN c = {.hFunctionalVidPn = VIDPN};
   const D3DKMDT_GAMMA_RAMP reset = {.Type = D3DDDI_GAMMARAMP_DEFAULT};
   apply_ramp(&reset);
   memset(&D.colour.tables, 0, sizeof(D.colour.tables)); /* as after a start: without a transform nobody may read them */
   dp_run(&D.dp, 1);
   small(W, H, D3DKMDT_VPPS_IDENTITY);
   CHECK(!CommitVidPn(&A, &c));
   FLIP(0);
   small(30, 12, D3DKMDT_VPPS_STRETCHED); /* the mode changes while that flip is pending: it completes with its own size */
   CHECK(!CommitVidPn(&A, &c));
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x55 && screen[W * 4 * H - 1] == 0x55 && D.dp.shown == 40 * PAGE_SIZE && !D.dp.dirty);
   FLIP(1);
   dp_tick(&D.dp);
   CHECK(BOTH(0) && BOTH(H / 2) && BOTH(H - 1) && screen[W * 4 * H] == 0xee && D.dp.shown == 48 * PAGE_SIZE);
   c.Flags.PathPoweredOff = 1;
   CHECK(!CommitVidPn(&A, &c));
   dp_tick(&D.dp);
   CHECK(!screen[0] && !screen[W * 4 * H - 1]);
   c.Flags.PathPoweredOff = 0;
   CHECK(!CommitVidPn(&A, &c));
   dp_tick(&D.dp);
   CHECK(BOTH(0) && BOTH(H - 1));

   static D3DDDI_GAMMA_RAMP_RGB256x3x16 lut; /* blue off, over the stretched picture */
   for (unsigned j = 0; j < 256; j++) lut.Red[j] = lut.Green[j] = (USHORT)(257 * j);
   DXGKARG_SETTARGETGAMMA a = {.GammaRamp = {D3DDDI_GAMMARAMP_RGB256x3x16, sizeof(lut), {.pRgb256x3x16 = &lut}}};
   A.started = 1, A.thread = (PETHREAD)2;
   race = slow = 0, scaled_runs = 0;
   dp_damage(&D.dp);
   uint64_t cpus = D.stats.cpu.count;
   dp_tick(&D.dp);
   CHECK(scaled_runs == 1 && !scaled_colour && D.stats.cpu.count == cpus);
   CHECK(!SetTargetGamma(&A, &a));
   dp_tick(&D.dp);
   CHECK(scaled_runs == 2 && scaled_colour && D.stats.cpu.count == cpus);
   D.disabled = 1; /* the GPU is given up: the CPU draws the same size */
   dp_damage(&D.dp);
   dp_tick(&D.dp);
   CHECK(scaled_runs == 2 && D.stats.cpu.count == cpus + 1 && !screen[0] && screen[1] == 0x10 && !screen[W * 4 - 4] && screen[W * 4 - 2] == 0xf0);
   D.disabled = 0, A.started = 0, A.thread = NULL;
   apply_ramp(&reset);

   small(W, H, D3DKMDT_VPPS_IDENTITY); /* and back */
   CHECK(!CommitVidPn(&A, &c));
   FLIP(0);
   dp_tick(&D.dp);
   CHECK(screen[0] == 0x55 && screen[W * 4 * H - 1] == 0x55);
   small(30, 12, D3DKMDT_VPPS_STRETCHED); /* from here on, and in the stop of the device that follows, the desktop is small */
   CHECK(!CommitVidPn(&A, &c));
   FLIP(1);
   dp_tick(&D.dp);
   /* a whole flip of a small primary is an ordinary one, whether Windows counts the target in panel or in desktop pixels; half of it is not */
   DXGK_PRIMARYCONTEXTDATA one = {.SegmentId = 1, .SegmentAddress.QuadPart = 48 * PAGE_SIZE, .hAllocation = buffer[1]};
   DXGK_PRIMARYCONTEXTDATA *context = &one;
   DXGK_MULTIPLANE_OVERLAY_PLANE3 plane = {.ContextCount = 1, .ppContextData = &context, .InputFlags.Enabled = 1};
   DXGK_MULTIPLANE_OVERLAY_PLANE3 *planes = &plane;
   DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 m = {.PlaneCount = 1, .ppPlanes = &planes};
   D.odd_flips = 0;
   for (UINT i = 0; i < 3; i++) {
      plane.PlaneAttributes.SrcRect = (RECT){0, 0, i == 2 ? 15 : 30, 12};
      plane.PlaneAttributes.DstRect = plane.PlaneAttributes.ClipRect = i ? (RECT){0, 0, 30, 12} : (RECT){0, 0, W, H};
      CHECK(!SetVidPnSourceAddressWithMultiPlaneOverlay3(&A, &m) && D.odd_flips == (i == 2 ? 2 : 0));
   }
   dp_tick(&D.dp);
   CHECK(BOTH(0) && BOTH(H - 1));
   UINT w, h; /* the stop screen draws on the panel, whatever the desktop size */
   D3DDDIFORMAT fmt;
   static uint8_t line[W * 4];
   CHECK(!SystemDisplayEnable(&A, 0, NULL, &w, &h, &fmt) && w == W && h == H);
   SystemDisplayWrite(&A, line, W, 1, W * 4, 0, H - 1);
   CHECK(!screen[W * 4 * H - 1] && screen[W * 4 * (H - 1) - 1] == 0xf0);
   return 0;
}
#endif

static int presents(void)
{
   static uint32_t buffer[64];
   uint32_t private_data = GW_MAGIC;
   struct allocation to = {.surface = {GW_SURFACE_MAGIC, 0, 8192, W, H, PITCH, 87, 0, 0}}, from = to;
   DXGK_PRESENTALLOCATIONINFO al[3] = {{0}, {.hDeviceSpecificAllocation = &from, .AllocationVirtualAddress = 0x100000}, {.hDeviceSpecificAllocation = &to, .AllocationVirtualAddress = 0x200000}};
   DXGKARG_PRESENT a = {.pDmaBuffer = buffer, .DmaSize = 7 * 4 * 4, .pAllocationInfo = al, .DstRect = {10, 2, 20, 8}, .SrcRect = {0, 0, 10, 6},
                        .pDmaBufferPrivateData = &private_data, .DmaBufferPrivateDataSize = 4};
   a.Flags.Blt = 1;
   CHECK(Present(NULL, &a) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && (uint32_t *)a.pDmaBuffer == buffer + 28 && !private_data);
   CHECK(buffer[1] == 10 && buffer[2] == 0x100000 && buffer[4] == 0x200000 + 2 * PITCH + 40 && buffer[7 + 2] == 0x100000 + PITCH);
   a.pDmaBuffer = buffer;
   CHECK(Present(NULL, &a) == STATUS_SUCCESS && (uint32_t *)a.pDmaBuffer == buffer + 14 && buffer[7 + 2] == 0x100000 + 5 * PITCH);

   const RECT sub = {12, 3, 14, 4};
   a.pDmaBuffer = buffer;
   a.MultipassOffset = 0;
   a.SubRectCnt = 1;
   a.pDstSubRects = &sub;
   CHECK(Present(NULL, &a) == STATUS_SUCCESS && buffer[1] == 2 && buffer[2] == 0x100000 + PITCH + 8 && buffer[4] == 0x200000 + 3 * PITCH + 48);
   const RECT outside = {9, 3, 14, 4};
   a.pDstSubRects = &outside;
   a.MultipassOffset = 0;
   CHECK(!NT_SUCCESS(Present(NULL, &a)));
   a.SubRectCnt = 0;
   a.SrcRect.right = 11; /* scaling */
   CHECK(Present(NULL, &a) == STATUS_NOT_SUPPORTED);
   a.SrcRect.right = 10;
   a.DstRect.left = -10, a.DstRect.right = 0;
   CHECK(Present(NULL, &a) == STATUS_NOT_SUPPORTED);
   a.DstRect = (RECT){W - 9, 2, W + 1, 8}; /* past the edge */
   CHECK(Present(NULL, &a) == STATUS_NOT_SUPPORTED);
   a.Flags.Value = 0;
   a.Flags.Flip = 1;
   a.pDmaBuffer = NULL;
   CHECK(Present(NULL, &a) == STATUS_SUCCESS && !a.pDmaBuffer);
   return 0;
}

/* Never seen in a saved log: paging submits, Present-flag submits, VidMm fill and copy through BuildPagingBuffer. */
static void paging_lock(void) { }
static int paging(void)
{
   static const struct ex_os fake = {paging_lock, paging_lock, NULL, NULL, NULL};
   static struct gg_ib ibs[EX_FIFO][GG_MAX_IBS];
   static struct mmu_process process = {.slot = 1};
   static struct context c = {.process = &process};
   static uint32_t buffer[64], priv[8];
   static struct ex saved;
   saved = A.ex;
   RtlZeroMemory(&A.ex, sizeof(A.ex));
   A.ex.os = &fake;
   A.ex.ibs = ibs;

   DXGKARG_SUBMITCOMMANDVIRTUAL s = {.hContext = &c, .SubmissionFenceId = 1, .pDmaBufferPrivateData = priv, .DmaBufferPrivateDataSize = sizeof(priv)};
   s.Flags.Paging = 1;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && A.ex.fifo[0].kind == EX_EMPTY); /* no root needed */
   s.DmaBufferVirtualAddress = 0x10000, s.DmaBufferSize = 64, s.SubmissionFenceId = 2;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_INVALID_PARAMETER); /* on the device: bugcheck 0x119 */
   process.root = 0x1000, s.SubmissionFenceId = 3;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && A.ex.fifo[2].kind == EX_RUN && A.ex.fifo[2].count == 1 && ibs[2][0].iova == 0x10000 &&
         ibs[2][0].dwords == 16);

   priv[0] = GW_MAGIC; /* stale: Present() must clear it */
   struct allocation to = {.surface = {GW_SURFACE_MAGIC, 0, 8192, W, H, PITCH, 87, 0, 0}}, from = to;
   DXGK_PRESENTALLOCATIONINFO al[3] = {{0}, {.hDeviceSpecificAllocation = &from, .AllocationVirtualAddress = 0x100000}, {.hDeviceSpecificAllocation = &to, .AllocationVirtualAddress = 0x200000}};
   DXGKARG_PRESENT p = {.pDmaBuffer = buffer, .DmaSize = sizeof(buffer), .pAllocationInfo = al, .DstRect = {0, 0, 4, 2}, .SrcRect = {0, 0, 4, 2},
                        .pDmaBufferPrivateData = priv, .DmaBufferPrivateDataSize = sizeof(priv)};
   p.Flags.Blt = 1;
   CHECK(Present(NULL, &p) == STATUS_SUCCESS);
   s.Flags.Value = 0, s.Flags.Present = 1, s.SubmissionFenceId = 4;
   s.DmaBufferSize = (UINT)((uint8_t *)p.pDmaBuffer - (uint8_t *)buffer), s.DmaBufferUmdPrivateDataSize = 8;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && A.ex.fifo[3].kind == EX_RUN && ibs[3][0].dwords == s.DmaBufferSize / 4);
   s.DmaBufferSize = 0, s.DmaBufferUmdPrivateDataSize = 0, s.SubmissionFenceId = 5;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && A.ex.fifo[4].kind == EX_EMPTY);

   struct { struct gw_submit h; uint64_t value, early; struct gg_ib ib; } user =
      {{GW_MAGIC, 1}, 0x100000001ull, 2, {0x10000, 16, 0}};
   s.Flags.Value = 0x80;
   s.DmaBufferSize = 64;
   s.pDmaBufferPrivateData = &user;
   s.DmaBufferUmdPrivateDataSize = s.DmaBufferPrivateDataSize = sizeof(user);
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && A.ex.fifo[5].kind == EX_RUN);
   CHECK(A.ex.fifo[5].ticket.completed == &c.completed && A.ex.fifo[5].ticket.value == user.value &&
         A.ex.fifo[5].ticket.replay && ibs[5][0].iova == 0x10000);
   s.Flags.Value = 0;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && !A.ex.fifo[6].ticket.replay);
   CHECK(journal.e[journal_next-2].what == L_UNEXPECTED && journal.e[journal_next-2].a == 15 && journal.e[journal_next-2].c == 1);
   LONG logged = journal_next;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS && SubmitCommandVirtual(&A, &s) == STATUS_SUCCESS);
   CHECK(journal_next == logged + 3); /* two submits, but only the 2nd early signal: the 3rd is not logged */
   CHECK(process.progress_jobs == 3 && !process.screen_flags);
   for (int i = 0; i < 9; i++) CHECK(!A.ex.fifo[i].ticket.offscreen);
   process.progress_jobs = 255;
   logged = journal_next;
   user.early = 0;
   CHECK(!SubmitCommandVirtual(&A, &s) && journal.e[logged].what == L_DISPLAY && journal.e[logged].a == 39 &&
         journal.e[logged].b == 1 && journal.e[logged].c == 256);
   CHECK(A.ex.fifo[9].ticket.offscreen);
   process.screen_flags = 1;
   process.progress_jobs = 16383;
   logged = journal_next;
   CHECK(!SubmitCommandVirtual(&A, &s) && journal.e[logged].a == 39 &&
         journal.e[logged].b == 1 && journal.e[logged].c == (1ull << 32 | 16384));
   CHECK(!A.ex.fifo[10].ticket.offscreen);
   process.screen_flags = 0;
   user.early = 1;
   CHECK(!SubmitCommandVirtual(&A, &s) && !A.ex.fifo[11].ticket.offscreen);
   user.early = 0;
   s.Flags.Present = 1;
   CHECK(!SubmitCommandVirtual(&A, &s) && !A.ex.fifo[12].ticket.offscreen);
   s.Flags.Value = 0;
   user.value = 0x100000000ull;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_INVALID_PARAMETER);
   user.value++;
   s.DmaBufferUmdPrivateDataSize--;
   CHECK(SubmitCommandVirtual(&A, &s) == STATUS_INVALID_PARAMETER);

   for (int copy = 0; copy < 2; copy++) { /* 3000 dwords into 64-dword buffers */
      DXGKARG_BUILDPAGINGBUFFER b = {.Operation = copy ? DXGK_OPERATION_VIRTUAL_TRANSFER : DXGK_OPERATION_VIRTUAL_FILL};
      if (copy)
         b.TransferVirtual.SourceVirtualAddress = 0x40000, b.TransferVirtual.DestinationVirtualAddress = 0x80000, b.TransferVirtual.TransferSizeInBytes = 12000;
      else
         b.FillVirtual.DestinationVirtualAddress = 0x80000, b.FillVirtual.FillSizeInBytes = 12000, b.FillVirtual.FillPattern = 7;
      NTSTATUS r;
      int passes = 0;
      do {
         b.pDmaBuffer = buffer, b.DmaSize = sizeof(buffer);
         r = BuildPagingBuffer(&A, &b);
         CHECK((uint32_t *)b.pDmaBuffer > buffer && (uint32_t *)b.pDmaBuffer <= buffer + 64);
      } while (r == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER && ++passes < 100);
      CHECK(r == STATUS_SUCCESS && b.MultipassOffset == 3000);
   }
   A.ex = saved;
   return 0;
}

#ifdef GW_REFRESH
#define STAGE_B
#include "panel_plan.h"
static void check_flush(void)
{
   LONG j=journal_next;
   while (j && !(journal.e[j-1].what==L_DISPLAY && journal.e[j-1].a==16)) j--;
   FAKE_CHECK(j && flushed>=(unsigned)j);
}
#ifdef GW_FLIP_PROBE
#ifdef GW_FLIP_TRIAL
static void check_trial(void) {
   old_log=multi_log=0;
   for (LONG j=0;j<journal_next;j++) if (journal.e[j].what==L_DISPLAY && journal.e[j].a==31) {
      if (journal.e[j].b==FL_VIG0+0x170) multi_log++;
      if (journal.e[j].b==FL_VIG0+20 && (unsigned)journal.e[j].c!=journal.e[j].c>>32) old_log++;
   }
}
#endif
static unsigned pipe_reads;
static void check_probe(void) /* the line that names the page is on disk before the page is touched */
{
   LONG j=journal_next;
   while (j && !(journal.e[j-1].what==L_DISPLAY && journal.e[j-1].a==30)) j--;
#ifdef GW_FLIP_TRIAL
   FAKE_CHECK(saved==300 || saved==400);
   FAKE_CHECK(panel_locked && rf_busy && !rf_off);
#else
   FAKE_CHECK(j && journal.e[j-1].b==2 && flushed>=(unsigned)j && panel_locked && rf_busy && !rf_off);
#endif
   pipe_reads++;
}
#endif
static unsigned lp_count, corrupt_total;
static int io_open(void) { FAKE_CHECK(panel_locked && !rf_busy); return 1; }
static void io_close(void) {}
static int io_read(void *ctx,unsigned page,unsigned offset,unsigned *v)
{
   UNREFERENCED_PARAMETER(ctx);
   *v=page==DSI_PAGE ? *reg(page+offset) : page==GDSC_PAGE ? 0x80000000u : 1;
   return 1;
}
static int io_write(unsigned offset,unsigned value)
{
   unsigned *irq=reg(RF_DSI+0x110);
   FAKE_CHECK(panel_locked && !rf_busy);
   if (offset==0x110) {
      *irq&=~value;
      if (value==0x10000) video_wait=1;
   } else if (offset==0x90) {
      FAKE_CHECK(elapsed>=2000 && elapsed<6000 && !(*irq&1) && *reg(RF_DSI+0x4c)==8);
      lp_count++;
      *irq|=1;
   } else {
      *reg(RF_DSI+offset)=value;
      if (offset==0x4c && value==8 && corrupt_total) *reg(RF_DSI+0x2c)=corrupt_total;
   }
   return 1;
}
#define io_pause fake_delay
#define io_time fake_us
static void io_log(unsigned stage,unsigned reason,unsigned long long info)
{
   UNREFERENCED_PARAMETER(stage); UNREFERENCED_PARAMETER(reason); UNREFERENCED_PARAMETER(info);
}
#include "panel.c"
static int send_level(void)
{
   unsigned before=lp_count;
   bl_lock();
   int ok=panel_ready() && !bl_apply(50);
   bl_unlock();
   return ok && lp_count==before+1 && !fake_bad;
}
/* The display thread sleeps here: the fake clock moves, and after loop_ms the driver stops. */
static uint64_t loop_end;
static NTSTATUS commit(unsigned mode);
static unsigned action, seen, first_tick, ticks_at[3];
static uint64_t since;
static unsigned copied_at, hog_us, slow_us, late_us;
static int slow_copy(const struct dp_image *image) { UNREFERENCED_PARAMETER(image); fake_delay(slow_us); slow_us=0; return 1; }
static int trial_copy(const struct dp_image *image)
{
   FAKE_CHECK(rf_busy && !panel_locked);
#ifdef GW_FLIP_TRIAL
   if (rf_panel.dead) home_copies++;
#endif
   if (image->stamp==(unsigned)rf_index) copied_at|=1u<<rf_index;
   return 1;
}
BOOLEAN stub_timer(PEX_TIMER t, LONGLONG due, LONGLONG repeat, PEXT_SET_PARAMETERS p)
{
   UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(repeat); UNREFERENCED_PARAMETER(p);
   FAKE_CHECK(!panel_locked && (!rf_busy || busy_until) && prio==LOW_REALTIME_PRIORITY);
#ifdef GW_FLIP_TRIAL
   if (rf_panel.dead && !home_copies) dp_flip(&D.dp,&(struct dp_image){.stamp=1,.address=PAGE_SIZE});
   if (shown_at && !duration) {
      hold_ticks++;
      if (scenario==9 || scenario==17) rf_power(0,0);
      if (scenario==18) FAKE_CHECK(!commit(0));
      if (scenario==19) stall_until=clock_us+50000;
      if (scenario==20) D.dp.running=0;
      if (scenario==13) D.dp.running=0;
   }
#endif
   if (rf_case==1 && rf_index) {
      unsigned m=rf_index;
      if (!(seen & (1u<<m))) {
         seen|=1u<<m;
         since=clock_us;
         first_tick=notified;
         unsigned before=writes;
         FAKE_CHECK(!commit(0) && writes==before && rf_index==(LONG)m && send_level());
         dp_flip(&D.dp,&(struct dp_image){.stamp=m,.address=m*PAGE_SIZE});
      }
      ticks_at[m]=notified-first_tick;
      if (clock_us-since>100000) {
         if (action==1) D.dp.running=0;
         if (action==2) FAKE_CHECK(!commit(3));
         if (action==3) FAKE_CHECK(!SetPowerState(&A,0,PowerDeviceD3,PowerActionNone));
         if (action==2 || action==3) FAKE_CHECK(!rf_step && !rf_since && !rf_index && period==16667);
         if (action==4) stall_until=clock_us+65000;
         if (action==6) period=10100; /* sustained drift after a good latch */
         action=0;
      }
   }
   if (rf_case==1 && clock_us<29000000) FAKE_CHECK(!writes);
#ifdef GW_VSYNC_IRQ
   irq_sleep((unsigned)(-due / 10));
#else
   fake_delay((unsigned)(-due / 10));
#endif
   now = clock_us * 10;
#ifdef GW_FLIP_SWAP
   submit_due();
   if (event && clock_us >= event_us) { void (*f)(void) = event; event = NULL; f(); }
#endif
   if (clock_us+100000 >= loop_end) { /* in the middle: the ticks before are the reference */
      if (hog_us) { rf_busy=1; busy_until=clock_us+hog_us; hog_us=0; }
      if (late_us) { fake_delay(late_us); late_us=0; }
   }
   if (clock_us >= loop_end) { D.dp.running = 0; contend=0; }
   return FALSE;
}
static int run_loop(unsigned ms) /* VSyncs told */
{
   int before = notified;
   loop_end = clock_us + ms * 1000ull;
   dp_run(&D.dp, 1);
   D.dp.interrupts = 1;
   rf_loop((PEX_TIMER)1);
   return notified - before;
}
static NTSTATUS commit(unsigned mode) /* 3: powered off */
{
   DXGKARG_COMMITVIDPN c = {.hFunctionalVidPn = VIDPN};
   vidpn_fresh();
   source_mode();
   V.source.Format.Graphics.PrimSurfSize.cx = V.source.Format.Graphics.VisibleRegionSize.cx = 1220;
   V.source.Format.Graphics.PrimSurfSize.cy = V.source.Format.Graphics.VisibleRegionSize.cy = 2712;
   V.target_pinned = 1;
   signal_info(&V.target.VideoSignalInfo, mode % 3);
   c.Flags.PathPoweredOff = mode == 3;
   return CommitVidPn(&A, &c);
}
static void boot(void)
{
   fake_reset();
   dp_run(&D.dp, 1);
   rf_start();
}
static int sequence(void)
{
   static const unsigned cases[]={3,4,590,5120,6};
   struct dp_os trial_os=dpos;
   trial_os.show=trial_copy;
   D.dp.os=&trial_os;
   rf_case=1;
   for (unsigned scenario=0;scenario<=6;scenario++) {
      action=scenario;
      seen=copied_at=0;
      boot();
      CHECK(rf_count==1 && !commit(3) && !writes && !commit(0) && !commit(3) && !commit(0) && !writes);
      if (scenario==5) fail=1;
      LONG begin=journal_next;
      run_loop(62000);
      CHECK(!rf_busy && !panel_locked && !lock_error && !fake_bad);
      CHECK(copied_at==seen);
      if (scenario==3) CHECK(!SetPowerState(&A,0,PowerDeviceD0,PowerActionNone));
      CHECK(!rf_index && !rf_panel.mode && !rf_panel.dead && period==16667 && send_level());
      unsigned n=0, started=0, holds=0, ends=0, ignored=0;
      for (LONG j=begin;j<journal_next;j++) {
         if (journal.e[j].what!=L_DISPLAY) continue;
         unsigned a=journal.e[j].a,b=(unsigned)journal.e[j].b,c=(unsigned)journal.e[j].c;
         if (a==19) { ignored++; continue; }
         if (a<15 || a>18) continue;
         CHECK(n<5 && b==cases[n]);
         if (a==16) { CHECK(!started); started=1; }
         else if (a==15) {
            CHECK(started && c==(!scenario || (scenario!=5 && n<2)));
            started=0; n++;
         } else {
            CHECK(started && (b==590 || b==5120));
            unsigned expected=b==590 ? 11110 : 8333;
            if (!scenario || a==17) CHECK(c+500>expected && c<expected+500);
            if (a==17) holds++; else ends++;
         }
      }
      CHECK(!started && n==(scenario==5 ? 1u : scenario ? 3u : 5u));
      CHECK(holds==(scenario==5 ? 0u : scenario ? 1u : 2u) && holds==ends && ignored==holds);
      if (!scenario) {
         CHECK(seen==6 && rf_panel.injected && rf_panel.disabled && kicks==8 && trigger==8);
         CHECK(ticks_at[1]>=1340 && ticks_at[1]<=1360 && ticks_at[2]>=1790 && ticks_at[2]<=1810);
         int told=run_loop(1000);
         CHECK(told>=59 && told<=61);
      } else CHECK(seen==(scenario==5 ? 0u : 2u));
   }
   D.dp.os=&dpos;
   return 0;
}
#ifdef GW_FLIP_PROBE
static int flip_probe(void)
{
   for (unsigned bad=0;bad<5;bad++) { /* 0 as in the firmware dump, 1 another pipe, 2 panel off when it is due, 3 VIG0 differs, 4 path powered off */
      boot();
      *reg(RF_CTL)=0x01000005; *reg(RF_CTL+0x14)=0xf0000000; *reg(RF_CTL+0xe8)=1; *reg(RF_CTL+0xfc)=bad==1 ? 1 : 0x10000;
      for (unsigned j=0;j<sizeof(fl_pipe)/sizeof(fl_pipe[0]);j++) *reg(fl_pipe[j].at)=fl_pipe[j].want;
      if (bad==3) *reg(FL_VIG0+0x24)=5120;
      CHECK(commit(2)==0);
      unsigned before, results=0, last=0;
      LONG begin;
      pipe_reads=0;
      run_loop(GW_FLIP_PROBE_US/1000-1000);
      CHECK(!pipe_reads);
      dp_run(&D.dp,1);
      CHECK(commit(2)==0);
      if (bad==2) rf_power(0,0);
      if (bad==4) CHECK(commit(3)==0);
      before=writes;
      loop_end=clock_us+GW_FLIP_PROBE_US+2000000;
      begin=journal_next;
      rf_loop((PEX_TIMER)1);
      for (LONG j=begin;j<journal_next;j++)
         if (journal.e[j].what==L_DISPLAY && journal.e[j].a==32) { results++; last=(unsigned)journal.e[j].b<<8 | (unsigned)journal.e[j].c; }
      CHECK(results==(bad==1 ? 1u : (bad==2 || bad==4) ? 0u : 2u));
      CHECK(last==(bad==1 ? 0x100u|FL_CTL : (bad==2 || bad==4) ? 0u : bad==3 ? 0x200u|FL_PIPE : 0x200u));
      CHECK(pipe_reads==(bad==0 || bad==3 ? 26u : 0u));
      CHECK(!fake_bad && !panel_locked && !lock_error && !rf_busy && !rf_panel.dead && !rf_panel.disabled);
      if (bad==2) CHECK(writes==before);
      if (bad==2) rf_power(0,1);
   }
   return 0;
}
#endif
#ifdef GW_FLIP_SWAP
#ifdef GW_VSYNC_IRQ
#include "test_irq.h"
#endif
#include "test_swap.h"
#endif
static int refresh(void)
{
   static uint8_t pixels[4880*2712]; /* powering off clears the screen */
   D.fb = (struct dp_fb){pixels, 1220, 2712, 4880};
   boot();
   CHECK(rf_count == 3 && !rf_panel.disabled && D.dp.hz == 60 && !writes);
#ifdef GW_FLIP_PROBE
#ifdef GW_FLIP_TRIAL
   struct dp_os os=dpos; os.show=trial_copy; D.dp.os=&os;
   rf_case=0;
   for (scenario=0;scenario<=20;scenario++) {
      recommits=0;
      boot();
      CHECK(!rf_panel.dead && rf_try()); rf_unlock();
      for (unsigned j=0;j<ARRAYSIZE(fl_ctl);j++) *reg(fl_ctl[j].at)=fl_ctl[j].want;
      for (unsigned j=0;j<ARRAYSIZE(fl_pipe);j++) *reg(fl_pipe[j].at)=fl_pipe[j].want;
      *reg(FL_VIG0+0x170)=scenario==3 ? 1 : 0;
      CHECK(commit(2)==0);
      D.dp.visible=D.dp.active=1;
      arm=scenario==0 ? 0 : scenario==1 ? 3 : 4;
      saved=state=scenario==2 ? 300 : 399;
      hold_ticks=shown_at=duration=trial_writes=home_copies=multi_log=old_log=0;
      journal_next=0;
      run_loop(63000);
      check_trial();
      CHECK(!fake_bad && !panel_locked && !rf_busy && !lock_error && !arm);
      if (scenario && scenario!=2 && scenario!=10) {
         unsigned results=0;
         for (LONG j=0;j<journal_next;j++) if (journal.e[j].what==L_DISPLAY && journal.e[j].a==33 && journal.e[j].c) {
            CHECK(journal.e[j].b==saved/100 && journal.e[j].c==saved%100);
            results++;
         }
         CHECK(results==1);
      }
      if (!scenario || scenario==2 || scenario==3 || scenario==10) {
         CHECK(!trial_writes && (scenario!=3 || multi_log)); continue;
      }
      if (scenario==1) { CHECK(trial_writes==3 && saved==399); continue; }
      if (scenario==14 || scenario==15) {
         CHECK(trial_writes==6 && duration>=24900 && duration<51000);
         CHECK(!ft_lost && !recommits && saved==401 && !*reg(RF_CTL+24));
         CHECK(*reg(FL_VIG0+20)==0xb8000000 && *reg(FL_VIG0+164)==0xb8000000);
         continue;
      }
      if (scenario==16 || scenario>=17) {
         CHECK(trial_writes==(scenario==16 ? 3u : 6u) && saved==402 && ft_lost);
         CHECK(recommits==1 && rf_count==1 && D.dp.hz==60);
         continue;
      }
      CHECK(trial_writes==6 && shown_at && old_log==2 && multi_log);
      CHECK(scenario==9 || scenario==13 ? duration<2000000 : duration>=2000000 && duration<2050000 && hold_ticks>100);
      CHECK(bands[0]==0xffff00ff && bands[904*1220-1]==0xffff00ff && bands[904*1220]==0xff00ffff &&
            bands[1808*1220-1]==0xff00ffff && bands[1808*1220]==0xffffff00 && bands[2712*1220-1]==0xffffff00);
      if (scenario==6 || scenario==7 || scenario==8 || scenario==11) {
         CHECK(recommits==1);
         CHECK(saved==402 && rf_panel.dead && rf_panel.disabled && home_copies && !rf_try());
         unsigned before=writes;
         rf_power(0,0); rf_power(0,1); CHECK(!commit(0)); CHECK(writes==before && rf_panel.dead && recommits==1);
      } else {
         CHECK(!rf_panel.dead && *reg(FL_VIG0+0xa4)==0xb8000000 && saved==((scenario==9 || scenario==12 || scenario==13) ? 401u : 499u));
      }
   }
   return 0;
#else
   return flip_probe();
#endif
#endif
#ifdef GW_FLIP_SWAP
   int swapped = flip_swap();
   if (swapped) return swapped;
   D.fb = (struct dp_fb){pixels, 1220, 2712, 4880};
   boot();
#endif
   vidpn_fresh();
   CHECK(modality(D3DKMDT_EPT_NOPIVOT) == STATUS_SUCCESS && !V.held && V.targets == 3);
   DXGKARG_RECOMMENDMONITORMODES m = {.hMonitorSourceModeSet = (D3DKMDT_HMONITORSOURCEMODESET)(ULONG_PTR)9, .pMonitorSourceModeSetInterface = &MI};
   CHECK(RecommendMonitorModes(&A, &m) == STATUS_SUCCESS && !V.held && V.monitors == 3);
   CHECK(V.monitor.VideoSignalInfo.VSyncFreq.Denominator == 1370 * 2752 && V.monitor.Preference == D3DKMDT_MP_NOTPREFERRED);
   D3DKMDT_VIDPN_TARGET_MODE t = {0};
   signal_info(&t.VideoSignalInfo, 1);
   CHECK(target_ok(&t) == 2);
   t.VideoSignalInfo.TotalSize.cy++;
   CHECK(!target_ok(&t));

   static const unsigned totals[]={0x157f022c,0x0e54022c,0x0abf022c};
   for (unsigned m=1;m<=2;m++) {
      CHECK(send_level() && commit(m)==0 && send_level() && commit(0)==0 && send_level());
      CHECK(commit(m)==0);
      for (unsigned j=0;j<3;j++) if (j!=m) {
         *reg(RF_DSI+0x2c)=totals[j];
         CHECK(!profile());
      }
      *reg(RF_DSI+0x2c)=totals[m];
      corrupt_total=totals[0];
      unsigned before=lp_count;
      CHECK(!send_level() && !panel.pending && lp_count==before && panel.stage==5);
      corrupt_total=0;
      panel=(struct panel_state){0};
      boot();
   }
   CHECK(commit(2) == STATUS_SUCCESS && !V.held && rf_panel.mode == 2 && rf_index == 2 && D.dp.hz == 120 && period == 8333);
   DXGKARG_GETSCANLINE l = {0};
   D.refresh = (LONG64)(clock_us * 10);
   now = clock_us * 10 - 100000; /* KeQueryInterruptTime lags the precise clock by up to a tick */
   CHECK(GetScanLine(&A, &l) == STATUS_SUCCESS && l.InVerticalBlank);
   clock_us += 150; /* past the 40 blank lines (121 us) */
   CHECK(GetScanLine(&A, &l) == STATUS_SUCCESS && !l.InVerticalBlank && l.ScanLine < 100);
   contend=1;
   int told = run_loop(100);
   CHECK(told >= 11 && told <= 13 && !rf_panel.mode && !rf_panel.dead); /* one per 8.3 ms; left at 60 Hz */

   boot();
   CHECK(commit(1) == STATUS_SUCCESS && rf_panel.mode == 1 && D.dp.hz == 90);
   CHECK(commit(3) == STATUS_SUCCESS && !rf_panel.mode && D.dp.hz == 60);

#ifdef GW_SCALED
   /* a refused pair must not have moved the panel rate */
   boot();
   for (unsigned ok=0;ok<2;ok++) {
      DXGKARG_COMMITVIDPN c={.hFunctionalVidPn=VIDPN};
      vidpn_fresh();
      source_mode();
      V.source.Format.Graphics.PrimSurfSize.cx=V.source.Format.Graphics.VisibleRegionSize.cx=30;
      V.source.Format.Graphics.PrimSurfSize.cy=V.source.Format.Graphics.VisibleRegionSize.cy=12;
      V.path.ContentTransformation.Scaling=ok ? D3DKMDT_VPPS_STRETCHED : D3DKMDT_VPPS_IDENTITY;
      V.target_pinned=1;
      signal_info(&V.target.VideoSignalInfo,2);
      CHECK(NT_SUCCESS(CommitVidPn(&A,&c))==(int)ok && !V.held && rf_panel.mode==2*ok && !writes==!ok);
   }
   for (unsigned k=0;k<SIZES;k++) { /* every size gets every rate, and each pair passes the judge */
      uint32_t w, h;
      CHECK(dp_size(&D.fb,k,&w,&h));
      for (int pinned=0;pinned<=(int)mode_count();pinned++) {
         vidpn_fresh();
         source_mode();
         V.source.Format.Graphics.PrimSurfSize.cx=V.source.Format.Graphics.VisibleRegionSize.cx=w;
         V.source.Format.Graphics.PrimSurfSize.cy=V.source.Format.Graphics.VisibleRegionSize.cy=h;
         if (pinned) {
            V.path.ContentTransformation.Scaling=k ? D3DKMDT_VPPS_STRETCHED : D3DKMDT_VPPS_IDENTITY;
            V.target_pinned=1;
            signal_info(&V.target.VideoSignalInfo,rf_slot(pinned-1));
            CHECK(verdict()==1);
         } else
            CHECK(!modality(D3DKMDT_EPT_NOPIVOT) && !V.held && !V.sources && V.targets==(int)mode_count() && mode_count()==3);
      }
   }
#endif
   boot();
   fail = writes + 3;
   CHECK(!NT_SUCCESS(commit(1)) && !rf_panel.mode && !rf_panel.dead && rf_count == 1 && D.dp.hz == 60 && period == 16667);
   CHECK(recommits==1 && !rf_busy);
   unsigned n = writes;
   CHECK(commit(0) == STATUS_SUCCESS && writes == n);
   vidpn_fresh();
   CHECK(modality(D3DKMDT_EPT_NOPIVOT) == STATUS_SUCCESS && V.targets == 1);
   t = (D3DKMDT_VIDPN_TARGET_MODE){0};
   signal_info(&t.VideoSignalInfo, 2);
   CHECK(!target_ok(&t));

   boot();
   CHECK(commit(2) == STATUS_SUCCESS);
   stuck = 1;
   n = writes;
   told = run_loop(300);
   CHECK(rf_panel.dead && writes == n && D.dp.hz == 60 && !rf_index);
   CHECK(told >= 13 && told <= 18); /* VSync goes on at 60 Hz */
   CHECK(commit(0) == STATUS_SUCCESS && writes == n);

   fake_reset();
   *reg(RF_DSI+0x1e8) = 1; /* not the state UEFI leaves */
   dp_run(&D.dp, 1);
   rf_start();
   CHECK(rf_panel.disabled && !rf_panel.dead && rf_count == 1 && D.dp.hz == 60);
   told = run_loop(1000);
   CHECK(told >= 59 && told <= 61 && !writes);
   boot();
   dp_run(&D.dp, 0);
   CHECK(commit(0) == STATUS_SUCCESS && !NT_SUCCESS(commit(1)) && !writes);
   CHECK(recommits==2); /* the dead panel asked too, the failed start did not */
   rf_case=3; boot(); CHECK(commit(0)==0 && trigger==2 && !kicks && rf_count==1);
   CHECK(commit(0)==0 && trigger==2);
   rf_case=4; boot(); CHECK(commit(0)==0 && !trigger && kicks==2 && writes==6 && fake_read(RF_INTF+0x170)==0x1731b6);
   rf_case=6; boot(); CHECK(commit(0)==0 && trigger==2 && kicks==2 && !rf_panel.dead && rf_panel.disabled && !rf_panel.mode);
   rf_case=590; boot(); CHECK(commit(0)==0 && trigger==2 && kicks==2 && !rf_panel.disabled && !rf_panel.mode && period==16667);
   rf_case=5120; boot(); CHECK(commit(0)==0 && trigger==2 && kicks==2 && !rf_panel.disabled && !rf_panel.mode && period==16667);
   rf_case=6; boot(); rf_lock(); CHECK(rf_trial(rf_case) && rf_panel.injected && rf_panel.disabled && !rf_panel.dead); rf_unlock();
   rf_case=590; boot(); rf_lock(); CHECK(rf_trial(rf_case) && !rf_panel.mode && kicks==2); rf_unlock(); /* the trial itself returns, not the commit after it */
   rf_case=5120; boot(); rf_lock(); CHECK(rf_trial(rf_case) && !rf_panel.mode && kicks==2); rf_unlock();
   rf_case=790; boot(); CHECK(rf_count==2 && commit(1)==0 && !NT_SUCCESS(commit(2)));
   CHECK(commit(0)==0);
   rf_case=7120; boot(); vidpn_fresh();
   CHECK(modality(D3DKMDT_EPT_NOPIVOT)==0 && V.targets==2 && target_ok(&V.new_target)==3);
   CHECK(!NT_SUCCESS(commit(1)) && commit(2)==0 && commit(0)==0);
   rf_case=2; boot(); stuck=1; run_loop(200); CHECK(!writes);
   CHECK(!fake_bad && !panel_locked && !lock_error && !rf_busy);
   rf_case=0; boot();
   CHECK(commit(2) == STATUS_SUCCESS); /* 8.3 ms */
   static struct dp_os slow_os;
   slow_os=dpos; slow_os.show=slow_copy;
   D.dp.os=&slow_os;
   both(); dp_active(&D.dp,1); dp_visible(&D.dp,1);
   for (unsigned cause=0;cause<4;cause++) { /* 3: none */
      boot();
      CHECK(commit(2) == STATUS_SUCCESS);
      RtlZeroMemory(D.stats.lost,sizeof(D.stats.lost));
      hog_us=cause==0 ? 30000 : 0;
      slow_us=cause==1 ? 30000 : 1000;
      late_us=cause==2 ? 30000 : 0;
      if (cause==2) { rf_busy=1; busy_until=clock_us+2000; } /* a wait long before the loss is not its cause */
      dp_run(&D.dp,1); dp_flip(&D.dp,&(struct dp_image){.stamp=1,.address=PAGE_SIZE});
      run_loop(200);
      for (unsigned j=0;j<3;j++) CHECK(j==cause ? D.stats.lost[j]>=2 && D.stats.lost[j]<=4 : !D.stats.lost[j]);
   }
   D.dp.os=&dpos;
   /* Gate held elsewhere and a 1 ms sleep lasting a clock tick: the wait is bounded by time. */
   rf_case=0; boot();
   rf_busy=1; busy_until=clock_us+10000000; tick_us=15625;
   uint64_t asked=clock_us;
   CHECK(!rf_enter() && clock_us-asked<=40000);
   tick_us=0;
   /* A slow rate change keeps the gate: VSync still reaches Windows. */
   busy_until=clock_us+1300000; /* free again before the stop takes it */
   CHECK(run_loop(1500)>=40);
   int result=sequence();
   if (result) return result;
   /* At 120 Hz a GPU copy that never started in time is done by the CPU: dropping it could freeze the screen for good. */
   rf_case=0; boot();
   CHECK(commit(2) == STATUS_SUCCESS && rf_index == 2);
   waits=0;
   struct gw_surface late;
   DXGK_ALLOCATIONINFO o;
   D.fb = (struct dp_fb){screen, W, H, W * 4};
   CHECK(gs_describe(&late, W, H, 87, 0));
   late.flags = GW_PRIMARY;
   CHECK(create(&late, sizeof(late), &o) == STATUS_SUCCESS && map_pages(o.hAllocation, 16, 4) == STATUS_SUCCESS);
   memset(phys + 4 * PAGE_SIZE, 0x11, 2 * PAGE_SIZE);
   memset(screen, 0xee, sizeof(screen));
   DXGKARG_SETVIDPNSOURCEADDRESS f = {.PrimarySegment = 1, .PrimaryAddress.QuadPart = 16 * PAGE_SIZE, .hAllocation = o.hAllocation};
   CHECK(SetVidPnSourceAddress(&A, &f) == STATUS_SUCCESS);
   A.started=1; A.thread=(PETHREAD)2; race=1;
   unsigned timeouts=D.stats.timeouts, cpus=D.stats.cpu.count;
   dp_tick(&D.dp);
   CHECK(waits==1 && !A.ex.copy && D.stats.timeouts==timeouts+1 && D.stats.cpu.count==cpus+1 && screen[0]==0x11);
   int at=journal_next; /* the source goes away during the wait: no failure in the log */
   hide=1;
   dp_damage(&D.dp);
   dp_tick(&D.dp);
   CHECK(!hide && D.stats.cpu.count==cpus+1 && journal_next==at+1 && journal.e[at].a==9);
   dp_visible(&D.dp,1);
   A.started=0; A.thread=NULL; race=0;
   D.fb = (struct dp_fb){pixels, 1220, 2712, 4880};
   boot();
   CHECK(commit(2) == STATUS_SUCCESS && period == 8333);
   result = release();
   if (result) return result;
   CHECK(period == 16667 && !rf_panel.dead && !fake_bad && !panel_locked && !lock_error && !rf_busy);
   return 0;
}
#endif

__declspec(dllexport) int test(void)
{
   UNICODE_STRING path={6,8,L"drv"};
   CHECK(!DriverEntry(NULL,&path));
   CHECK(slots.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3);
   CHECK(slots.DxgkDdiSetVidPnSourceAddress && slots.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay);
   CHECK(slots.DxgkDdiCommitVidPn && slots.DxgkDdiSetVidPnSourceVisibility && slots.DxgkDdiControlInterrupt && slots.DxgkDdiGetScanLine);
   CHECK(slots.DxgkDdiSetPointerPosition && slots.DxgkDdiSetPointerShape && slots.DxgkDdiSetTargetGamma && slots.DxgkDdiUpdateActiveVidPnPresentPath);
   CHECK(slots.DxgkDdiResetEngine && slots.DxgkDdiResetFromTimeout && slots.DxgkDdiRestartFromTimeout && slots.DxgkDdiDestroyAllocation);
   CHECK(slots.DxgkDdiIsSupportedVidPn && slots.DxgkDdiRecommendFunctionalVidPn && slots.DxgkDdiEnumVidPnCofuncModality && slots.DxgkDdiRecommendMonitorModes);
   CHECK(slots.DxgkDdiUpdateMonitorLinkInfo && slots.DxgkDdiQueryVidPnHWCapability && slots.DxgkDdiSetPowerState && slots.DxgkDdiStopDeviceAndReleasePostDisplayOwnership);
   CHECK(slots.DxgkDdiQueryChildRelations && slots.DxgkDdiQueryChildStatus && slots.DxgkDdiQueryDeviceDescriptor && slots.DxgkDdiQueryAdapterInfo);
   CHECK(slots.DxgkDdiPresent && slots.DxgkDdiBuildPagingBuffer && slots.DxgkDdiCreateAllocation && slots.DxgkDdiGetStandardAllocationDriverData);
   CHECK(slots.DxgkDdiOpenAllocation && slots.DxgkDdiCloseAllocation && slots.DxgkDdiDescribeAllocation && slots.DxgkDdiCollectDbgInfo);
   CHECK(slots.DxgkDdiSystemDisplayEnable && slots.DxgkDdiSystemDisplayWrite && slots.DxgkDdiResetDevice);
   { int line = report(); if (line) return line; }
#ifdef GW_BRIGHTNESS
   CHECK(slots.DxgkDdiQueryInterface);
#endif
   order=0;
   static struct dp_page aperture[PHYS_PAGES];
   static uint64_t pfns[PHYS_PAGES], scratch[PHYS_PAGES + 64];
   DXGKRNL_INTERFACE x = {0};
   DXGK_START_INFO si = {0};
   ULONG sources, children;
#ifndef GW_REFRESH
   int r;
#endif

   x.DxgkCbAcquirePostDisplayOwnership = acquire;
   x.DxgkCbNotifyInterrupt = notify_cb;
   x.DxgkCbQueueDpc = dpc_cb;
   x.DxgkCbSynchronizeExecution = sync_cb;
   x.DxgkCbAcquireHandleData = acquire_handle;
   x.DxgkCbReleaseHandleData = release_handle;
   x.DxgkCbQueryVidPnInterface = vidpn_cb;
   fresh = HW_LOST; /* second start in one boot: refused before the screen is taken from BasicDisplay */
   acquired = 0;
   CHECK(StartDevice(&A, &si, &x, &sources, &children) == STATUS_DEVICE_NOT_READY && !acquired && !sources && !children);
   fresh = HW_BUSY; resumed = HW_LOST;
   CHECK(StartDevice(&A, &si, &x, &sources, &children) == STATUS_DEVICE_NOT_READY && !acquired && !sources && !children && !A.started);
   resumed = HW_OK; /* taken over, then no screen: the GPU is parked again for the next try */
   quiet = 0;
   CHECK(!NT_SUCCESS(StartDevice(&A, &si, &x, &sources, &children)) && quiet == 3 && !A.started);
   quiet = 0; A.ex.lost = 0; A.stop = 0;
   fresh = HW_OK;
   /* Not the boot display: zeros. The start fails before the GPU is touched (hw_start is not linked: reaching it crashes). */
   CHECK(!NT_SUCCESS(StartDevice(&A, &si, &x, &sources, &children)));
   uefi = (DXGK_DISPLAY_INFORMATION){W, H, W * 4, D3DDDIFMT_X8R8G8B8, {.QuadPart = 0xb8000000}, 0, 0};
   sync_broken = 1; /* no flip would ever complete: the screen is not even taken */
   acquired = 0;
   CHECK(!NT_SUCCESS(display_acquire()) && !acquired);
   sync_broken = 0;
   uefi = (DXGK_DISPLAY_INFORMATION){W, H, W * 4, D3DDDIFMT_X8R8G8B8, {.QuadPart = 0xb8000000}, 0, 0};
   CHECK(display_acquire() == STATUS_SUCCESS);
   uefi.Pitch = W * 4 - 4;
   CHECK(!NT_SUCCESS(display_acquire()));
   uefi.Pitch = W * 4;
   uefi.ColorFormat = D3DDDIFMT_R5G6B5;
   CHECK(!NT_SUCCESS(display_acquire()));
   uefi.ColorFormat = D3DDDIFMT_X8R8G8B8;
   uefi.TargetId = D3DDDI_ID_UNINITIALIZED; /* as Windows gives it, 0.0.45.0 */
   CHECK(display_acquire() == STATUS_SUCCESS);

   D.fb.map = screen;
   D.aperture = aperture;
   D.pfns = pfns;
   D.scratch = (PMDL)scratch;
   D.dp.visible = 1;
   dp_run(&D.dp, 1);
   DXGK_DRIVERCAPS c;
   DXGKARG_QUERYADAPTERINFO q = {.Type = DXGKQAITYPE_DRIVERCAPS, .pOutputData = &c, .OutputDataSize = sizeof(c)};
   CHECK(QueryAdapterInfo(&A, &q) == STATUS_SUCCESS && c.SupportNonVGA && !c.SupportDirectFlip && !c.MaxOverlays && !c.MaxPointerWidth && c.FlipCaps.FlipOnVSyncMmIo);
   CHECK(c.ColorTransformCaps.Value == 0x27);
   D.fb = (struct dp_fb){NULL, W, H, W * 4};
   D.fb.map = screen;
#ifdef GW_REFRESH
   return refresh();
#else
   if ((r = entry()) || (r = surfaces()) || (r = child()) || (r = modes()) || (r = presents()) || (r = paging()) || (r = scanout()))
      return r;
#ifdef GW_SCALED
   if ((r = sizes())) return r;
#endif
   dp_run(&D.dp, 1);
   D.thread = (PETHREAD)1;
   A.thread = (PETHREAD)2;
   A.started = 1; /* the panel going off must not end the GPU */
#ifdef GW_TSENS
#ifdef GW_DDR_VOTE
   int vote_line = ddr_test();
   if (vote_line) return vote_line;
#endif
   UINT index = 0;
#ifdef GW_DDR_VOTE
   /* what Task Manager and HWiNFO show: the level the GMU acknowledged */
   static const uint32_t shown[][3] = {{2, 345, 345}, {3, 345, 345}, {4, 345, 345}, {HW_345, 345, 345}, {HW_295, 295, 345}, {5, 500, 500}, {0, 0, 345}};
   DXGK_NODE_PERFDATA node;
   q = (DXGKARG_QUERYADAPTERINFO){.Type=DXGKQAITYPE_NODEPERFDATA, .pInputData=&index, .InputDataSize=sizeof(index), .pOutputData=&node, .OutputDataSize=sizeof(node)};
   hw_ddr.set = HW_295; hw_ddr.result = HW_DDR_FAILED; CHECK(!QueryAdapterInfo(&A, &q) && !node.Frequency && node.MaxFrequency == 345000000); /* no answer: 295 or 345 */
   for (unsigned i = 0; i < ARRAYSIZE(shown); i++) {
      hw_ddr.set = shown[i][0]; hw_ddr.result = HW_DDR_ACK;
      CHECK(!QueryAdapterInfo(&A, &q) && node.Frequency == shown[i][1] * 1000000ull && node.MaxFrequency == shown[i][2] * 1000000ull);
   }
   hw_ddr.set = 2; hw_stopped.result = HW_STOP_OFF; CHECK(!QueryAdapterInfo(&A, &q) && !node.Frequency); hw_stopped.result = 0;
#endif
   DXGK_ADAPTER_PERFDATA perf;
   q = (DXGKARG_QUERYADAPTERINFO){.Type=DXGKQAITYPE_ADAPTERPERFDATA, .pInputData=&index, .InputDataSize=sizeof(index),
                                 .pOutputData=&perf, .OutputDataSize=sizeof(perf)};
   D.dp.visible = D.dp.active = 1;
   A.ex.lost = A.ex.resetting = 0;
   tm[51] = 0x02e001ca; tm[52] = 0x032001db;
   temp_start();
   retry = 2;
   temp_tick();
   CHECK(!QueryAdapterInfo(&A,&q) && perf.Temperature == 475);
   CHECK(maps == 1 && reads == 4);
#ifdef GW_DDR_VOTE
   CHECK(T.at == (LONG64)now);
   now++;
#endif
   tm[51] = 0x200fff; tm[52] = 0x200800;
   temp_tick();
   CHECK(D.stats.last == -1 && D.stats.peak == 475 && !QueryAdapterInfo(&A,&q) && !perf.Temperature);
#ifdef GW_DDR_VOTE
   CHECK(T.at == (LONG64)now); /* below 0 C, but read */
   now++;
#endif
   tm[51] = 0x2001ca; tm[52] = 0x1db;
   temp_tick();
   CHECK(reads == 10 && D.stats.last == -1 && D.stats.peak == 475);
   tm[52] = 0x200001;
   temp_tick();
   CHECK(D.stats.last == 458 && D.stats.peak == 475 && !QueryAdapterInfo(&A,&q) && perf.Temperature == 458);
   D.dp.visible = 0;
   temp_tick();
   D.dp.visible = 1;
   A.ex.resetting = 1;
   temp_tick();
   A.ex.resetting = 0;
   CHECK(reads == 12 && D.stats.samples == 3 && D.stats.errors == 1);
   DXGK_ADAPTER_PERFDATACAPS caps;
   q.Type = DXGKQAITYPE_ADAPTERPERFDATA_CAPS;
   q.pOutputData = &caps;
   q.OutputDataSize = sizeof(caps);
   CHECK(!QueryAdapterInfo(&A,&q) && !caps.TemperatureMax && !caps.TemperatureWarning);
#endif
   journal.n = journal_next + 1; /* nothing new to save */
   CHECK(SetPowerState(&A, 0, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS && A.started && D.dp.running);
#ifdef GW_TSENS
   temp_tick();
   CHECK(!unmaps && reads == 12);
#endif
   journal.n = journal_next + 1;
   CHECK(SetPowerState(&A, DISPLAY_ADAPTER_HW_ID, PowerDeviceD3, PowerActionNone) == STATUS_SUCCESS);
#ifdef GW_TSENS
   temp_tick();
   CHECK(unmaps == 1 && reads == 12);
#endif
   CHECK(quiet == 123 && !D.thread && !A.thread && D.fb.map == screen); /* display thread, executor, then the GPU; the stop screen can still draw */
#ifdef GW_TSENS
   int released = release();
   CHECK(!released && unmaps == 1);
   return 0;
#else
   return release();
#endif
#endif
}
