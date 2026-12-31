/* Garnet A710 WDDM 2.7 render-only miniport: the dxgkrnl side of exec.c and mmu.c. One adapter, one 3D node, polled, no display.
 * Which callbacks exist and why: collect/2026-12-23-wddm-ddi/{MATRIX,CAPS}.md. */
#include <ntddk.h>
#if defined(GW_DISPLAY) && defined(GW_BRIGHTNESS)
#include <initguid.h>
#endif
#include <dispmprt.h>
#include "exec.h"
#include "mmu.h"
#include "../garnet-gpu/keep_log.h"
#include "surface.h" /* GGW2: one validation for both sides */

NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(HANDLE, BOOLEAN, PLARGE_INTEGER); /* ntifs.h, which does not mix with dispmprt.h */

#if DXGKDDI_INTERFACE_VERSION != 0xC004
#error build with /DDXGKDDI_INTERFACE_VERSION=0xC004 (WDDM 2.7); the header default is 3.2
#endif
#define TAG 'dwWG'
#define PAGING_BUFFER 0x10000u
#define SEGMENT_BYTES 0x80000000ull
#ifdef GW_DISPLAY
#define USER_BUFFER PAGING_BUFFER /* a Present blit takes 28 bytes per row */
#else
#define USER_BUFFER PAGE_SIZE
#endif
#define SUBMIT_BYTES (sizeof(struct gw_submit) + sizeof(struct gw_progress) + GG_MAX_IBS * sizeof(struct gg_ib))

C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) == 0x4D0);
C_ASSERT(sizeof(DXGK_DRIVERCAPS) == 0x248);
C_ASSERT(sizeof(DXGK_PTE) == sizeof(struct mmu_pte) && FIELD_OFFSET(DXGK_PTE, PageAddress) == FIELD_OFFSET(struct mmu_pte, page));

struct context { struct mmu_process *process; uint64_t completed; };
struct device { struct mmu_process *process; };
struct allocation {
   uint64_t bytes;
   struct gw_surface surface; /* magic 0: a plain buffer */
#ifdef GW_DISPLAY
   volatile uint32_t stamp;   /* of its mapping in the aperture; primaries only */
#ifdef GW_REDIRECT
   uint64_t pa;               /* our memory with its pixels, 0: Windows' pages */
#endif
#ifdef GW_RAM_SCAN
   uint64_t at;               /* page of its start in the aperture */
#endif
#endif
};

static struct {
   DXGKRNL_INTERFACE dxgk;
   struct hw_info hw;
   struct ex ex;
   struct mmu mmu;
   KSPIN_LOCK lock;
   KIRQL irql;
   FAST_MUTEX tables;
   KEVENT wake, quit;
   PETHREAD thread, logger;
   PDEVICE_OBJECT pdo;
   PVOID awake; /* power request: no idle sleep while started */
   int started, stop, slept;
} A;

/* ---- log: what dxgkrnl asked, in order. Kept in memory, saved to HKLM\SOFTWARE\GarnetWddm\Log at PASSIVE. ---- */

enum { L_START = 1, L_STOP, L_POWER, L_QUERY, L_PROCESS, L_PROCESS_END, L_DEVICE, L_CONTEXT, L_ALLOC, L_ROOT, L_PT, L_PT_REFUSED, L_FLUSH, L_FILL, L_COPY,
       L_APERTURE, L_OTHER_PAGING, L_SUBMIT, L_REJECT, L_PREEMPT, L_CANCEL, L_RESET, L_LOST, L_UNEXPECTED, L_WAIT_EXPIRED, L_CALL, L_PTE_ODD,
       L_POST, L_DISPLAY, L_FLIP, L_SHOW_FAILED, L_SYNC_FAILED, L_FAULT, L_TEMP };
#define LOG_MAX 4096
#define LOG_ROUTINE (LOG_MAX - 256) /* the rest is kept for errors */
static struct { uint32_t n, reserved; struct { uint32_t what, a; uint64_t b, c; } e[LOG_MAX]; } journal;
static volatile LONG journal_next;

static void save_journal(void);
static int note_kept(uint32_t what, uint32_t a, uint64_t b, uint64_t c) /* 1: the line is in the log */
{
   int routine = what == L_QUERY || (what >= L_PROCESS && what <= L_PT) || (what >= L_FLUSH && what <= L_APERTURE) || what == L_SUBMIT || what == L_FLIP ||
                 what == L_PREEMPT || what == L_CANCEL || (what == L_DISPLAY && (a == 2 || a == 4) && !b /* mode questions, all day */);
   /* never seen in a saved log up to 0.0.31.0: the first of each is always kept */
   static volatile LONG first;
   LONG bit = what == L_FILL ? 1 : what == L_COPY ? 2 : what == L_SUBMIT && a & 1 /* Paging */ ? 4 : what == L_SUBMIT && a & 2 /* Present */ ? 8 : 0;
   if (routine && journal_next >= LOG_ROUTINE && (!bit || InterlockedOr(&first, bit) & bit))
      return 0;
   LONG i = InterlockedIncrement(&journal_next) - 1;
   if (i < 0 || i >= LOG_MAX) { /* the start matters: keep it */
      InterlockedDecrement(&journal_next);
      return 0;
   }
   journal.e[i].what = what;
   journal.e[i].a = a;
   journal.e[i].b = b;
   journal.e[i].c = c;
   /* First loads: the last call before a crash must be on disk. Windows writes no dump to USB (OBSERVED), and registry I/O needs APCs.
    * Never with real hardware: a flush to disk inside a paging operation makes it last over 100 ms (0.0.23.0). The logger saves every second. */
   if (hw_keeps_state && i < 512 && KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled())
      save_journal();
   return 1;
}
static void note(uint32_t what, uint32_t a, uint64_t b, uint64_t c) { (void)note_kept(what, a, b, c); }
static int write_journal(void) /* 1: this call has put it on disk */
{
   DECLARE_CONST_UNICODE_STRING(path, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm");
   DECLARE_CONST_UNICODE_STRING(name, L"Log");
   OBJECT_ATTRIBUTES oa;
   HANDLE key;
   uint32_t n = min((uint32_t)journal_next, LOG_MAX); /* note() overshoots for a moment */

   if (n == journal.n)
      return 0;
   journal.n = n;
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   if (!NT_SUCCESS(ZwCreateKey(&key, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL)))
      return 0;
   DECLARE_CONST_UNICODE_STRING(prev, L"LogPrev");
   keep_previous(key, &name, &prev, TAG);
   int ok = NT_SUCCESS(ZwSetValueKey(key, (PUNICODE_STRING)&name, 0, REG_BINARY, &journal, FIELD_OFFSET(__typeof__(journal), e) + n * sizeof(journal.e[0])));
   ok &= NT_SUCCESS(ZwFlushKey(key));
   ZwClose(key);
   return ok;
}
static void save_journal(void) { (void)write_journal(); }

/* ---- executor ---- */

static void lock(void) { KIRQL q; KeAcquireSpinLock(&A.lock, &q); A.irql = q; }
static void unlock(void) { KeReleaseSpinLock(&A.lock, A.irql); }

#ifdef GW_DISPLAY
static void display_damage(void);
static void display_copy(void);
static void save_copies(void);
#endif
static KSYNCHRONIZE_ROUTINE tell;
static BOOLEAN tell(PVOID data)
{
   A.dxgk.DxgkCbNotifyInterrupt(A.dxgk.DeviceHandle, data);
   A.dxgk.DxgkCbQueueDpc(A.dxgk.DeviceHandle);
   return TRUE;
}
static int notify(enum ex_notify what, uint32_t fence, uint32_t last)
{
   DXGKARGCB_NOTIFY_INTERRUPT_DATA d = {0};
   BOOLEAN told = FALSE;

#ifdef GW_DISPLAY
   /* Executor lock held: recheck opens since submit. A forgotten context loses eligibility. */
   const struct ex_entry *e = &A.ex.fifo[A.ex.head % EX_FIFO];
   if (what != EX_COMPLETED || !e->ticket.offscreen || !e->ticket.completed ||
       !e->slot || e->slot >= HW_SLOTS || A.mmu.processes[e->slot].slot != e->slot || A.mmu.processes[e->slot].screen_flags)
      display_damage();
#endif
   if (what == EX_REPLAY)
      note(L_UNEXPECTED, 16, fence, last);
   if (what != EX_PREEMPTED) {
      d.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
      d.DmaCompleted.SubmissionFenceId = fence;
   } else {
      d.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
      d.DmaPreempted.PreemptionFenceId = fence;
      d.DmaPreempted.LastCompletedFenceId = last;
   }
   return NT_SUCCESS(A.dxgk.DxgkCbSynchronizeExecution(A.dxgk.DeviceHandle, tell, &d, 0, &told)) && told;
}
static uint64_t qpc(void) { return (uint64_t)KeQueryPerformanceCounter(NULL).QuadPart; }
#ifdef GW_DISPLAY
static void reset_probe(int phase, uint32_t fence, const struct gg_ib *ibs, uint32_t count)
{
   if (phase != 2)
      return;
   for (uint32_t i = 0; i < count && i < 16; i++) {
      uint32_t p[2], code = 11;
      if (ibs[i].reserved && !(ibs[i].iova & 0xffff) && ibs[i].iova < GW_VA_END &&
          hw_peek((uint32_t)ibs[i].iova + 0xfff8, p, sizeof(p))) {
         uint32_t tag = p[0] ^ p[1];
         code = 12;
         if (tag >= 0x72657301 && tag <= 0x72657302 && p[0] == ibs[i].reserved)
            code += tag & 3;
      }
      note(L_UNEXPECTED, code, (uint64_t)fence << 32 | ibs[i].reserved, ibs[i].iova);
   }
}
static const struct ex_os os = {lock, unlock, notify, reset_probe, qpc};
#else
static const struct ex_os os = {lock, unlock, notify, NULL, qpc};
#endif

/* Job timing, off unless HKLM\SOFTWARE\GarnetWddm has DWORD Timing != 0 at start. Saved as value Times. */
static struct ex_times *times;
static int switched_on(PCWSTR value) /* DWORD in HKLM\SOFTWARE\GarnetWddm */
{
   DECLARE_CONST_UNICODE_STRING(path, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm");
   UNICODE_STRING name;
   OBJECT_ATTRIBUTES oa;
   HANDLE key;
   struct { KEY_VALUE_PARTIAL_INFORMATION i; ULONG more; } v;
   ULONG got, on = 0;

   RtlInitUnicodeString(&name, value);
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &oa)))
      return 0;
   if (NT_SUCCESS(ZwQueryValueKey(key, (PUNICODE_STRING)&name, KeyValuePartialInformation, &v, sizeof(v), &got)) && v.i.Type == REG_DWORD &&
       v.i.DataLength == sizeof(on))
      RtlCopyMemory(&on, v.i.Data, sizeof(on));
   ZwClose(key);
   return on != 0;
}
static void save_times(void)
{
   static uint32_t saved;
   DECLARE_CONST_UNICODE_STRING(path, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm");
   DECLARE_CONST_UNICODE_STRING(name, L"Times");
   OBJECT_ATTRIBUTES oa;
   HANDLE key;

   if (!times || times->n == saved)
      return;
   saved = times->n;
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   if (!NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &oa)))
      return;
   ZwSetValueKey(key, (PUNICODE_STRING)&name, 0, REG_BINARY, times,
                 FIELD_OFFSET(struct ex_times, e) + min(saved, EX_TIMES) * sizeof(times->e[0]));
   ZwClose(key);
}

/* 0.5 ms. KeDelayExecutionThread would last until the next clock tick, up to 15.6 ms: every frame paid it. */
static void nap(void)
{
   LARGE_INTEGER t = {.QuadPart = -5000};
   PEX_TIMER timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
   if (!timer) {
      KeDelayExecutionThread(KernelMode, FALSE, &t);
      return;
   }
   ExSetTimer(timer, t.QuadPart, 0, NULL);
   KeWaitForSingleObject(timer, Executive, KernelMode, FALSE, NULL);
   ExDeleteTimer(timer, TRUE, FALSE, NULL);
}

#ifdef GW_BRIGHTNESS
static void bl_retry(void);
#endif
#ifdef GW_TSENS
static void temp_tick(void);
#endif
#ifdef GW_VSYNC_IRQ
static void vi_poll(void);
#endif
#ifdef GW_DDR_VOTE
static uint32_t ddr_poll(void);
static void ddr_log(void);
static void ddr_guard(void);
static int stop_test(void);
static uint64_t ddr_ms(void);
static void ddr_ask(uint32_t vote);
#endif
/* Saves the log every second, also while the GPU is never idle; the registry may be slow, so not on the executor. */
static KSTART_ROUTINE logger;
static void logger(PVOID unused)
{
   LARGE_INTEGER second = {.QuadPart = -10000000};
   UNREFERENCED_PARAMETER(unused);
   while (KeWaitForSingleObject(&A.quit, Executive, KernelMode, FALSE, &second) == STATUS_TIMEOUT) {
#ifdef GW_BRIGHTNESS
      bl_retry();
#endif
#ifdef GW_TSENS
      temp_tick();
#endif
#ifdef GW_VSYNC_IRQ
      vi_poll();
#endif
#ifdef GW_DDR_VOTE
      uint32_t vote = ddr_poll();
      hw_save();
#endif
      save_journal();
#ifdef GW_DDR_VOTE
      if (vote) { /* after the save: if the vote hangs, the last line on disk names it. The save may take long: look again. */
         ddr_ask(vote);
         KeSetEvent(&A.wake, IO_NO_INCREMENT, FALSE);
      }
#endif
      static uint32_t seconds; /* 90 KB: not every second */
      if (!(++seconds % 5))
         save_times();
#ifdef GW_DISPLAY
      save_copies();
#endif
   }
   PsTerminateSystemThread(STATUS_SUCCESS);
}
/* The caller owns the reference in *thread. */
static NTSTATUS spawn(PKSTART_ROUTINE run, PETHREAD *thread)
{
   OBJECT_ATTRIBUTES oa;
   HANDLE h;
   InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
   NTSTATUS s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, run, NULL);
   if (!NT_SUCCESS(s))
      return s;
   s = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)thread, NULL);
   if (!NT_SUCCESS(s)) { /* the thread must be gone before the driver can unload */
      A.stop = 1;
      KeSetEvent(&A.quit, IO_NO_INCREMENT, FALSE);
      ZwWaitForSingleObject(h, FALSE, NULL);
   }
   ZwClose(h);
   return s;
}
static void join(PETHREAD *thread)
{
   if (!*thread)
      return;
   KeWaitForSingleObject(*thread, Executive, KernelMode, FALSE, NULL);
   ObDereferenceObject(*thread);
   *thread = NULL;
}

static KSTART_ROUTINE executor;
static void executor(PVOID unused)
{
   LARGE_INTEGER second = {.QuadPart = -10000000};
#ifdef GW_DDR_VOTE
   LARGE_INTEGER tenth = {.QuadPart = -1000000};
#endif
   int was_lost = 0, polls = 0;
   uint32_t faults = 0;

   UNREFERENCED_PARAMETER(unused);
   /* At normal priority with 7 of 8 cores busy it was ready but not running 30 % of the time, up to 19 ms at once (2026-12-28-load-trace). It runs 10 %. */
   KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
   while (!A.stop) {
#ifdef GW_DDR_VOTE
      ddr_guard();
#endif
      enum ex_next next = ex_step(&A.ex);
#ifdef GW_DDR_VOTE
      ddr_log();
#endif
#ifdef GW_DISPLAY
      if (next == EX_COPY) {
         uint64_t from = times ? qpc() : 0;
         display_copy();
         if (times) { /* fence 0: the executor was busy with the screen */
            lock();
            times->e[times->n % EX_TIMES] = (struct ex_time){.start = from, .notified = qpc()};
            times->n++;
            unlock();
         }
         polls = 0;
         continue;
      }
#endif
      if (hw_fault.count != faults) {
         faults = hw_fault.count;
         if (faults <= 64)
            note(L_FAULT, hw_fault.va, (uint64_t)hw_fault.fsynr << 32 | hw_fault.fsr, (uint64_t)hw_fault.block << 32 | hw_fault.uche);
      }
      if (next == EX_POLL) {
         /* shortcut: 200 us of short stalls, then every 0.5 ms; use the completion interrupt when latency or power matters */
         if (++polls < 20)
            KeStallExecutionProcessor(10);
         else
            nap();
         continue;
      }
      polls = 0;
      if (A.ex.lost && !was_lost)
         note(L_LOST, A.ex.token, A.ex.last_completed, A.ex.last_accepted);
      was_lost = A.ex.lost;
#ifdef GW_DDR_VOTE
      if (A.ex.gov.on && hw_ddr.set == HW_345) /* an idle GPU has to be looked at to slow down */
         KeWaitForSingleObject(&A.wake, Executive, KernelMode, FALSE, &tenth);
      else
#endif
      KeWaitForSingleObject(&A.wake, Executive, KernelMode, FALSE, &second);
   }
   PsTerminateSystemThread(STATUS_SUCCESS);
}
static void wake(void) { KeSetEvent(&A.wake, IO_NO_INCREMENT, FALSE); }

/* Returns once the pages are out of use. A job longer than 2 s is a timeout anyway: after 3 s the executor takes its pages away and the GPU is
 * LOST until dxgkrnl resets it. A reset may be waiting for this very thread, so waiting for one could hang. */
static void wait_idle(uint32_t slot)
{
   uint32_t job = A.ex.head;
   uint64_t end = KeQueryInterruptTime() + 30000000;
   while (ex_busy(&A.ex, slot)) {
      if (job != A.ex.head) { /* 3 s for each job, not for a busy queue */
         job = A.ex.head;
         end = KeQueryInterruptTime() + 30000000;
      }
      if (KeQueryInterruptTime() > end) {
         note(L_WAIT_EXPIRED, slot, job, 0);
         ex_abandon(&A.ex, job);
         wake();
         end = ~0ull; /* once per job */
      }
      nap();
   }
}

static void stop_executor(void)
{
#ifdef GW_DDR_VOTE
   if (A.logger) /* first: it may hang on the disk, and the executor guards the GPU meanwhile */
      KeSetEvent(&A.quit, IO_NO_INCREMENT, FALSE);
   join(&A.logger);
#endif
   A.stop = 1;
   if (A.thread)
      wake();
   join(&A.thread);
   if (A.logger)
      KeSetEvent(&A.quit, IO_NO_INCREMENT, FALSE);
   join(&A.logger);
}
/* Ends the use of the GPU until reboot. The GMU goes on running from memory outside Windows. */
#ifdef GW_TSENS
static void temp_stop(void);
#endif
static void retire_gpu(void)
{
#ifdef GW_DDR_VOTE
   int test = stop_test(); /* before the guard ends */
#endif
   stop_executor();
#ifdef GW_TSENS
   temp_stop();
#endif
   if (A.awake) {
      PoClearPowerRequest(A.awake, PowerRequestSystemRequired);
      PoDeletePowerRequest(A.awake);
      A.awake = NULL;
   }
   if (A.started) {
#ifdef GW_DDR_VOTE
      if (test) {
         if (test == 2) {
            int live = hw_hang(&A.hw);
            note(L_DISPLAY, 61, live, ddr_ms());
         }
         hw_contain();
         hw_stop(1);
      } else
#endif
      hw_retire(&A.hw);
#ifdef GW_DDR_VOTE
      hw_save();
      ddr_log();
#endif
      A.ex.lost = 1;
      A.started = 0;
   }
   save_times();
   save_journal();
}

#ifdef GW_DISPLAY
static DXGKDDI_STOP_DEVICE StopDevice;
static void *make(SIZE_T bytes);
static int surface_ok(const void *data, SIZE_T bytes, struct gw_surface *s);
#include "vidpn.c"
#ifdef GW_BRIGHTNESS
#include "brightness.c"
#ifdef GW_REFRESH
static PKMUTEX rf_mutex(void) { return &B.mutex; }
#endif
#ifndef GW_REFRESH_TEST
#include "panel_win.c"
#endif
#endif
#endif

#ifdef GW_TSENS
/* G109 probe T: only while GX stays up (no IFPC) and the panel is on. */
static struct {
   volatile ULONG *tm;
   unsigned off;
   volatile LONG current;
#ifdef GW_DDR_VOTE
   volatile LONG64 at; /* when it was read from the sensor */
#endif
} T;

static void temp_start(void)
{
   PHYSICAL_ADDRESS pa = {.QuadPart = 0x0c263000};
   ULONG *tm = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
   dlock();
   T.tm = tm;
   dunlock();
   if (!tm) note(L_TEMP, 0, 0, 0);
}

static int temp_read(unsigned offset, int *out)
{
   for (int i = 0; i < 3; i++) {
      ULONG v = READ_REGISTER_ULONG(T.tm + offset/4);
      if (v & (1u << 21)) {
         *out = (int)((v & 0xfff) ^ 0x800) - 0x800;
         return 1;
      }
   }
   return 0; /* Never accept a stable invalid reading for safety telemetry. */
}

static void temp_tick(void)
{
   /* Exclude copy recovery, TDR, then display transitions. Only bounded MMIO under spin locks. */
   ExAcquireFastMutex(&D.pages);
   lock();
   dlock();
   int a, b, good = 0;
   if (T.tm && !T.off && D.dp.running && D.dp.active && D.dp.visible && !D.dp.held && !A.ex.lost && !A.ex.resetting) {
      good = temp_read(0xcc, &a);
      good &= temp_read(0xd0, &b);
      if (good) {
         D.stats.last = max(a,b);
         if (!D.stats.samples || D.stats.last > D.stats.peak) D.stats.peak = D.stats.last;
         if (++D.stats.samples == 1) note(L_TEMP, 1, (uint32_t)a, (uint32_t)b);
      } else if (!D.stats.errors++) note(L_TEMP, 2, 0, 0);
   }
#ifdef GW_DDR_VOTE
   if (good)
      InterlockedExchange64(&T.at, (LONG64)KeQueryInterruptTime());
#endif
   InterlockedExchange(&T.current, good ? max(D.stats.last,0) : 0);
   dunlock();
   unlock();
   ExReleaseFastMutex(&D.pages);
}

static void temp_power(ULONG uid, int on)
{
   unsigned bit = uid == DISPLAY_ADAPTER_HW_ID ? 1 : 2;
   dlock();
   if (on) T.off &= ~bit;
   else {
      T.off |= bit;
      InterlockedExchange(&T.current, 0);
   }
   dunlock();
}

static void temp_stop(void)
{
   if (!T.tm) return; /* logger joined */
   MmUnmapIoSpace((PVOID)T.tm, PAGE_SIZE);
   T.tm = NULL;
   note(L_TEMP, 3, (uint32_t)D.stats.last, (uint32_t)D.stats.peak);
}
#endif

#ifdef GW_DDR_VOTE
/* GPU bandwidth vote, a measurement: does it raise the DDR speed of the whole system? HKLM\SOFTWARE\GarnetWddm\Ddr (volatile), DWORD DdrVote = index | seconds << 16:
 * index 3 or 4 for 1 to 600 s, 5 (500 MHz) for 1 to 60 s, 295 or 345 (that clock, index 2, measured) for exactly 10 s, EX_AUTO (295 or 345 by load) for 1 to 60 s, anything else = 2, the normal one: 295 or 345 by load, not measured nor logged. Only a change counts: a value left from before the start of the driver does nothing. */
#define DDR_HOT 700  /* 0.1 C: back to 2 by a vote (user: one level down at 70 C) */
#define DDR_STOP 800 /* the vote did not help: hw_stop */
#define DDR_OLD 30000000   /* 3 s without a new temperature: back to 2 */
#define DDR_STALE 50000000 /* 5 s: hw_stop */
#define DDR_LATE 50000000  /* 5 s and still not back at 2, whatever holds the vote up: hw_stop. Windows ends a hung job of its own after 2 */
static struct { ULONG raw; uint32_t index, logged; int primed, guarded, stop_logged; volatile uint64_t until; uint32_t polled; uint64_t due /* since when the level should be 2 */; } ddr = {.index = 2};
static uint64_t ddr_ms(void) { return KeQueryInterruptTime() / 10000 << 32; }
static NTSTATUS ddr_read(PWSTR name, ULONG *value)
{
   return RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm\\Ddr",
      (RTL_QUERY_REGISTRY_TABLE[]){
         {.Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK,
          .Name = name, .EntryContext = value, .DefaultType = REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT}, {0}
      }, NULL, NULL);
}
/* DWORD StopTest = 1 in the same key: the stop of the driver ends the GPU with hw_stop, as if the GMU were dead. No GPU until a restart.
 * 2: the same under an endless job of the driver. One of Windows cannot be there: Windows resets the GPU before it stops the driver. */
static int stop_test(void)
{
   ULONG on = 0;
   return NT_SUCCESS(ddr_read(L"StopTest", &on)) && on <= 2 ? (int)on : 0;
}
static uint64_t ddr_age(uint64_t at) { uint64_t f = (uint64_t)T.at; return at > f ? at - f : 0; }
/* May the level be above 2 right now? */
static int ddr_ok(void)
{
   LONG t = InterlockedCompareExchange(&T.current, 0, 0);
   uint64_t at = KeQueryInterruptTime();
   return t > 0 && t < DDR_HOT && ddr_age(at) <= DDR_OLD && at < ddr.until;
}
/* A reset since ddr_poll looked: 2. */
static void ddr_ask(uint32_t vote) { ex_raise(&A.ex, ddr_ok() ? vote : 2, ddr.polled); }
/* Executor, before every step, at least once per second: the way down does not need the logger, and the last one not the GMU. 295 and 345 MHz are not above
 * the normal level: nothing to guard. */
static void ddr_guard(void)
{
   if ((hw_ddr_high() || A.ex.vote) && !ddr_ok()) {
      ex_unvote(&A.ex);
      if (hw_ddr_high())
         ex_vote(&A.ex, 2);
   }
   uint64_t at = KeQueryInterruptTime();
   if (!hw_ddr_high())
      ddr.due = ddr.guarded = 0;
   else if (!ddr.due && !ddr_ok()) /* kept until 2 is proven, also if it cools down meanwhile */
      ddr.due = at;
   if (!hw_ddr_high() || ddr.guarded)
      return;
   LONG t = InterlockedCompareExchange(&T.current, 0, 0);
   uint32_t why = t >= DDR_STOP ? 5 : ddr_age(at) > DDR_STALE ? 6 : ddr.due && at - ddr.due > DDR_LATE ? 7 : 0;
   if (!why)
      return;
   ddr.guarded = 1;
   note(L_DISPLAY, 57, (uint64_t)why << 32 | (uint32_t)t, ddr_ms());
   ex_stop(&A.ex);
}
static uint32_t ddr_poll(void) /* logger, once per second: the index to vote for, 0 = no change */
{
   ULONG raw = 2;
   ddr.polled = ex_vote_seen(&A.ex);
   NTSTATUS s = ddr_read(L"DdrVote", &raw);
   uint64_t at = KeQueryInterruptTime();
   uint32_t why = 0, index = ddr.index;
   if (!NT_SUCCESS(s))
      raw = 2;
   if (!ddr.primed) {
      ddr.primed = 1;
      ddr.raw = raw;
   }
   if (raw != ddr.raw) {
      uint32_t want = raw & 0xffff, seconds = raw >> 16;
      ddr.raw = raw;
      ddr.until = at + seconds * 10000000ull;
      why = 1;
      index = want >= 3 && want <= 5 && seconds >= 1 && seconds <= (want == 5 ? 60u : 600u) ? want : 2;
      if (((want == HW_295 || want == HW_345) && seconds == 10) || (want == EX_AUTO && seconds >= 1 && seconds <= 60))
         index = want;
      if (ddr.index >= 5 || hw_ddr.set == 5) /* no longer than asked at first: any new value ends it */
         index = 2;
      if (index == 2)
         ddr.until = at;
   } else if (index != 2 && at >= ddr.until) {
      why = 2;
      index = 2;
   }
   LONG t = InterlockedCompareExchange(&T.current, 0, 0); /* 0: the panel is off, a reset, or no valid reading */
   if (index != 2 && (t <= 0 || t >= DDR_HOT)) {
      why = t <= 0 ? 4 : 3;
      index = 2;
   }
   if (!why)
      return 0;
   ddr.index = index;
   hw_meter = index != 2;
   note(L_DISPLAY, 57, (uint64_t)why << 32 | raw, ddr_ms() | index);
   return index;
}
/* Executor, or with it stopped: what the GMU said to the last vote, also to the one of a reset or of the stop. */
static void ddr_log(void)
{
   if (hw_stopped.result && !ddr.stop_logged) {
      KeMemoryBarrier();
      ddr.stop_logged = 1;
      note(L_DISPLAY, 59, (uint64_t)hw_stopped.result << 32 | hw_stopped.step << 8 | hw_stopped.was, (uint64_t)hw_stopped.gdsc[0] << 32 | hw_stopped.gdsc[1]);
      note(L_DISPLAY, 60, hw_stopped.busy, ddr_ms());
   }
   static uint32_t measured;
   static uint64_t measured_at;
   if (A.ex.resetting) /* the reset may be writing it */
      ;
   else if (!hw_clock.samples)
      measured = 0;
   else if (hw_clock.samples != measured && KeQueryInterruptTime() - measured_at >= 10000000) { /* with the temperature: how fast it heats up */
      measured = hw_clock.samples;
      measured_at = KeQueryInterruptTime();
      note(L_DISPLAY, 62, (uint64_t)hw_clock.samples << 32 | hw_clock.low << 16 | hw_clock.high,
           ddr_ms() | (uint32_t)InterlockedCompareExchange(&T.current, 0, 0) << 16 | hw_clock.last);
   }
   if (hw_ddr.n == ddr.logged)
      return;
   ddr.logged = hw_ddr.n;
   KeMemoryBarrier();
   if (!hw_meter && hw_ddr.result == HW_DDR_ACK && (hw_ddr.set == HW_295 || hw_ddr.set == HW_345)) /* the normal state: it would fill the log */
      return;
   note(L_DISPLAY, 58, (uint64_t)hw_ddr.asked << 32 | hw_ddr.set, ddr_ms() | hw_ddr.line << 4 | hw_ddr.result);
}
#endif

/* ---- PnP ---- */

static DXGKDDI_ADD_DEVICE AddDevice;
static NTSTATUS AddDevice(IN_CONST_PDEVICE_OBJECT pdo, OUT_PPVOID ctx)
{
   static LONG used;
   if (InterlockedCompareExchange(&used, 1, 0)) /* one GPU, and one start per boot */
      return STATUS_DEVICE_ALREADY_ATTACHED;
   A.pdo = pdo;
#ifdef GW_VSYNC_IRQ
   NTSTATUS s = vi_add(pdo);
   if (!NT_SUCCESS(s)) {
      used = 0; /* a second try gets the reason again, not "already attached" */
      return s;
   }
#endif
#if defined(GW_DISPLAY) && defined(GW_BRIGHTNESS)
   bl_init(pdo);
#elif defined(GW_DISPLAY) && defined(GW_REFRESH)
   KeInitializeMutex(rf_mutex(),0);
#endif
   *ctx = &A;
   return STATUS_SUCCESS;
}

static int stopping(void) { return 0; }

static DXGKDDI_START_DEVICE StartDevice;
static NTSTATUS StartDevice(IN_CONST_PVOID ctx, IN_PDXGK_START_INFO info, IN_PDXGKRNL_INTERFACE dxgk, OUT_PULONG sources, OUT_PULONG children)
{
   static int once;

   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(info);
   *sources = 0; /* no display */
   *children = 0;
   if (once)
      return STATUS_DEVICE_NOT_READY; /* the GMU cannot start twice in one boot */
   /* An earlier image left the GPU running: take it over or say no while BasicDisplay still has the screen. */
   enum hw_result r = hw_fresh();
   int warm = r == HW_BUSY;
   if (warm)
      r = hw_resume(&A.hw);
   if (warm || r != HW_OK)
      note(L_START, r, 100, warm);
   if (r != HW_OK) {
      save_journal();
      return STATUS_DEVICE_NOT_READY;
   }
   once = 1;
   A.dxgk = *dxgk;
   A.started = warm;
#ifdef GW_DISPLAY
   NTSTATUS ds = display_acquire(); /* before the GPU: without a framebuffer nothing was started yet */
   if (!NT_SUCCESS(ds)) {
      retire_gpu();
      return ds;
   }
   *sources = *children = 1;
#endif
   KeInitializeSpinLock(&A.lock);
   ExInitializeFastMutex(&A.tables);
   KeInitializeEvent(&A.wake, SynchronizationEvent, FALSE);
   KeInitializeEvent(&A.quit, NotificationEvent, FALSE);
   A.mmu.wait = wait_idle;
   A.ex.os = &os;
   A.ex.hw = &A.hw;
#ifdef GW_DDR_VOTE
   LARGE_INTEGER clock_hz;
   KeQueryPerformanceCounter(&clock_hz);
   A.ex.gov.hz = (uint64_t)clock_hz.QuadPart;
   A.ex.gov.wanted = !switched_on(L"FixedClock"); /* 295 or 345 MHz by load, unless the user says no */
#endif
   A.ex.ibs = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*A.ex.ibs) * EX_FIFO, TAG);
   if (!A.ex.ibs) {
      retire_gpu();
      return STATUS_INSUFFICIENT_RESOURCES;
   }
   if (switched_on(L"Timing") && (times = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*times), TAG))) {
      LARGE_INTEGER hz;
      KeQueryPerformanceCounter(&hz);
      times->hz = (uint64_t)hz.QuadPart;
      A.ex.times = times;
   }
   if (!warm)
      r = hw_start(&A.hw, stopping);
   note(L_START, r, A.hw.stage, A.hw.wptr);
   if (r != HW_OK) {
      save_journal();
      return STATUS_DEVICE_HARDWARE_ERROR;
   }
   A.started = 1;
   NTSTATUS s = spawn(executor, &A.thread);
   if (NT_SUCCESS(s))
      s = spawn(logger, &A.logger);
   if (NT_SUCCESS(s)) {
      COUNTED_REASON_CONTEXT why = {.Version = POWER_REQUEST_CONTEXT_VERSION, .Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING};
      RtlInitUnicodeString(&why.SimpleString, L"The GPU does not survive sleep");
      s = PoCreatePowerRequest(&A.awake, A.pdo, &why);
      if (NT_SUCCESS(s))
         s = PoSetPowerRequest(A.awake, PowerRequestSystemRequired);
      else
         A.awake = NULL;
   }
#ifdef GW_DISPLAY
   if (NT_SUCCESS(s))
      s = display_start();
#ifdef GW_BRIGHTNESS
   if (NT_SUCCESS(s))
      bl_start();
#endif
#ifdef GW_TSENS
   if (NT_SUCCESS(s)) temp_start();
#endif
#endif
   if (!NT_SUCCESS(s))
      retire_gpu();
   save_journal();
   return s;
}

static DXGKDDI_STOP_DEVICE StopDevice;
static NTSTATUS StopDevice(IN_CONST_PVOID ctx)
{
   UNREFERENCED_PARAMETER(ctx);
#ifdef GW_TSENS
   temp_power(DISPLAY_ADAPTER_HW_ID, 0);
#endif
   note(L_STOP, A.ex.lost, A.ex.last_completed, A.ex.last_accepted);
#ifdef GW_DISPLAY
#ifdef GW_BRIGHTNESS
   bl_stop();
#endif
   display_stop();
#endif
   retire_gpu();
   return STATUS_SUCCESS;
}

static DXGKDDI_REMOVE_DEVICE RemoveDevice;
static NTSTATUS RemoveDevice(IN_CONST_PVOID ctx)
{
   UNREFERENCED_PARAMETER(ctx);
   if (A.ex.ibs)
      ExFreePoolWithTag(A.ex.ibs, TAG);
   A.ex.ibs = NULL;
   if (times)
      ExFreePoolWithTag(times, TAG);
   times = A.ex.times = NULL;
   hw_release();
#ifdef GW_DISPLAY
#ifdef GW_BRIGHTNESS
   bl_stop();
#endif
   display_remove();
#ifdef GW_VSYNC_IRQ
   vi_remove();
#endif
#endif
   return STATUS_SUCCESS;
}

static DXGKDDI_UNLOAD Unload;
static VOID Unload(VOID)
{
}

static DXGKDDI_DISPATCH_IO_REQUEST DispatchIoRequest;
static NTSTATUS DispatchIoRequest(IN_CONST_PVOID ctx, IN_ULONG source, IN_PVIDEO_REQUEST_PACKET vrp)
{
   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(source);
   UNREFERENCED_PARAMETER(vrp);
   return STATUS_NOT_SUPPORTED;
}

/* Every GPU interrupt source is masked. The one of the panel: vsync_irq.h. */
static DXGKDDI_INTERRUPT_ROUTINE InterruptRoutine;
static BOOLEAN InterruptRoutine(IN_CONST_PVOID ctx, IN_ULONG message)
{
   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(message);
#ifdef GW_VSYNC_IRQ
   return vi_isr();
#else
   return FALSE;
#endif
}

static DXGKDDI_DPC_ROUTINE DpcRoutine;
static VOID DpcRoutine(IN_CONST_PVOID ctx)
{
   UNREFERENCED_PARAMETER(ctx);
   A.dxgk.DxgkCbNotifyDpc(A.dxgk.DeviceHandle);
}

static DXGKDDI_QUERY_CHILD_RELATIONS QueryChildRelations;
static NTSTATUS QueryChildRelations(IN_CONST_PVOID ctx, _Inout_updates_bytes_(size) PDXGK_CHILD_DESCRIPTOR relations, _In_ ULONG size)
{
   UNREFERENCED_PARAMETER(ctx);
   note(L_CALL, 2, size, 0);
#ifdef GW_DISPLAY
   return display_children(relations, size);
#else
   UNREFERENCED_PARAMETER(relations); /* zeroed by the OS: no children */
   UNREFERENCED_PARAMETER(size);
   return STATUS_SUCCESS;
#endif
}
static DXGKDDI_QUERY_CHILD_STATUS QueryChildStatus;
static NTSTATUS QueryChildStatus(IN_CONST_PVOID ctx, INOUT_PDXGK_CHILD_STATUS status, IN_BOOLEAN nondestructive)
{
   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(nondestructive);
#ifdef GW_DISPLAY
   return display_child_status(status);
#else
   UNREFERENCED_PARAMETER(status);
   return STATUS_INVALID_PARAMETER;
#endif
}
static DXGKDDI_QUERY_DEVICE_DESCRIPTOR QueryDeviceDescriptor;
static NTSTATUS QueryDeviceDescriptor(IN_CONST_PVOID ctx, IN_ULONG child, INOUT_PDXGK_DEVICE_DESCRIPTOR d)
{
   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(child);
   UNREFERENCED_PARAMETER(d);
#ifdef GW_DISPLAY
   if (!child)
      return descriptor(d);
#endif
   return STATUS_INVALID_PARAMETER;
}

/* Leaving D0 loses the real GPU until reboot, and the next packet then ends in a TDR stop: the power request prevents idle sleep.
 * dxgkrnl ignores an error from here (CODE_REVIEW.md H1). */
static DXGKDDI_SET_POWER_STATE SetPowerState;
static NTSTATUS SetPowerState(IN_CONST_PVOID ctx, IN_ULONG uid, IN_DEVICE_POWER_STATE state, IN_POWER_ACTION action)
{
   UNREFERENCED_PARAMETER(ctx);
#ifdef GW_TSENS
   temp_power(uid, state == PowerDeviceD0);
#endif
   note(L_POWER, uid, state, action);
#ifdef GW_DISPLAY
#ifdef GW_BRIGHTNESS
   bl_power(uid, state == PowerDeviceD0);
#endif
#ifdef GW_REFRESH
   rf_power(uid, state == PowerDeviceD0);
#endif
   if (uid != DISPLAY_ADAPTER_HW_ID) /* the panel: SetVidPnSourceVisibility does what there is to do */
      return STATUS_SUCCESS;
#endif
   if (state != PowerDeviceD0 && !hw_keeps_state) { /* both workers end before the power goes; nothing restarts them: sleep is off */
#ifdef GW_DISPLAY
#ifdef GW_BRIGHTNESS
      bl_stop();
#endif
      display_quiesce();
#endif
      retire_gpu();
   }
   return STATUS_SUCCESS;
}

/* Bugcheck path, any IRQL: DMA of the last job cannot be stopped without a proven reset. */
static DXGKDDI_RESET_DEVICE ResetDevice;
static VOID ResetDevice(IN_CONST_PVOID ctx) { UNREFERENCED_PARAMETER(ctx); }

/* ---- capabilities ---- */

static void driver_caps(DXGK_DRIVERCAPS *c)
{
   c->HighestAcceptableAddress.QuadPart = (1ll << 36) - 1;
   c->FlipCaps.FlipOnVSyncMmIo = 1; /* dxgkrnl refuses WDDM 2.x without it, even with no display */
#ifdef GW_DISPLAY
   c->MaxQueuedFlipOnVSync = 1;
   c->SupportNonVGA = TRUE;
   c->ColorTransformCaps.Gamma_Rgb256x3x16 = 1;
   c->ColorTransformCaps.Gamma_Dxgi1 = 1;
   c->ColorTransformCaps.Transform_3x4Matrix = 1;
   c->ColorTransformCaps.Transform_Matrix_V2 = 1;
#endif
   c->SchedulingCaps.MultiEngineAware = 1;
   c->SchedulingCaps.PreemptionAware = 1;
   c->SchedulingCaps.NoDmaPatching = 1;
   c->SchedulingCaps.CancelCommandAware = 1;
   c->SchedulingCaps.No64BitAtomics = 1; /* not proven */
   c->SchedulingCaps.HwQueuePacketCap = 8;
   c->MemoryManagementCaps.VirtualAddressingSupported = 1;
   c->MemoryManagementCaps.GpuMmuSupported = 1;
   c->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
   c->WDDMVersion = DXGKDDI_WDDMv2_7;
   c->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
   c->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
}

static NTSTATUS segments(DXGK_QUERYSEGMENTOUT4 *o)
{
   if (!o->pSegmentDescriptor) {
      o->NbSegment = 1;
      return STATUS_SUCCESS;
   }
   if (o->SegmentDescriptorStride < sizeof(DXGK_SEGMENTDESCRIPTOR4))
      return STATUS_INVALID_PARAMETER;
   DXGK_SEGMENTDESCRIPTOR4 *d = (DXGK_SEGMENTDESCRIPTOR4 *)o->pSegmentDescriptor;
   RtlZeroMemory(d, sizeof(*d));
   d->Flags.Aperture = 1;
   d->Flags.CpuVisible = 1;
   d->Flags.CacheCoherent = 1;
   d->Flags.LocalBudgetGroup = 1; /* one non-local segment leaves the local group at size 0, and dxgmms2 divides by it (0x7E, 0.0.23.0) */
   d->Size = d->CommitLimit = SEGMENT_BYTES;
   o->NbSegment = 1;
   o->PagingBufferSegmentId = 1; /* 0 would give the paging buffer no GPU address */
   o->PagingBufferSize = PAGING_BUFFER;
   o->PagingBufferPrivateDataSize = 0;
   return STATUS_SUCCESS;
}

static DXGKDDI_QUERYADAPTERINFO QueryAdapterInfo;
static NTSTATUS QueryAdapterInfo(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_QUERYADAPTERINFO q)
{
   UNREFERENCED_PARAMETER(adapter);
   if (q->Type != DXGKQAITYPE_NODEPERFDATA && q->Type != DXGKQAITYPE_ADAPTERPERFDATA) /* polled every second: it would fill the log */
      note(L_QUERY, q->Type, q->InputDataSize, q->OutputDataSize);
#define REPLY(type, o) type *o = q->pOutputData; if (q->OutputDataSize < sizeof(*o)) return STATUS_BUFFER_TOO_SMALL; RtlZeroMemory(o, sizeof(*o))
   switch (q->Type) {
#ifdef GW_DISPLAY
   case DXGKQAITYPE_QUERYTARGETGAMMACAPS: {
      const DXGK_QUERYTARGETGAMMACAPSIN *in=q->pInputData;
      if (!in || q->InputDataSize<sizeof(*in) || in->TargetId || !q->pOutputData) return STATUS_INVALID_PARAMETER;
      REPLY(DXGK_TARGET_GAMMA_CAPS,o);
      o->Version=DXGK_TARGET_GAMMA_CAPS_VERSION_1;
      o->LookupTable1DDegammaCap.NumberOfLUTEntries=4096;
      DKGK_GAMMA_DATA_CAP *d=&o->LookupTable1DDegammaCap.GammaDataCap;
      d->BitCountOfInteger=1; d->BitCountOfFraction=16; d->NumericRangeMax=1;
      o->LookupTable1DRegammaCap=o->LookupTable1DDegammaCap;
      o->LookupTable1DRegammaCap.GammaDataCap.BitCountOfFraction=8;
      o->ColorMatrix3x3Cap.MatrixSizeX=o->ColorMatrix3x3Cap.MatrixSizeY=3;
      d=&o->ColorMatrix3x3Cap.GammaDataCap;
      d->BitCountOfInteger=4; d->BitCountOfFraction=16; d->NumericRangeMin=-4; d->NumericRangeMax=4;
      return STATUS_SUCCESS;
   }
#endif
   case DXGKQAITYPE_DRIVERCAPS: {
      REPLY(DXGK_DRIVERCAPS, o);
      driver_caps(o);
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_WDDMDEVICECAPS: {
      REPLY(DXGK_WDDMDEVICECAPS, o);
      o->WDDMVersion = DXGKDDI_WDDMv2_7;
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_PHYSICALADAPTERCAPS: {
      REPLY(DXGK_PHYSICALADAPTERCAPS, o);
      o->DxgkPhysicalAdapterHandle = A.dxgk.DeviceHandle; /* output, not input: NULL here is bugcheck 0x7E in VidMm init */
      o->NumExecutionNodes = 1;
      o->Flags.GpuMmuSupported = 1;
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_GPUMMUCAPS: {
      REPLY(DXGK_GPUMMUCAPS, o);
      o->ExplicitPageTableInvalidation = 1;
      o->CacheCoherentMemorySupported = 1;
      o->PageTableUpdateRequireAddressSpaceIdle = 1;
      o->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
      o->VirtualAddressBitCount = 31; /* the driver window sits above */
      o->PageTableLevelCount = MMU_ROOT + 1;
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_PAGETABLELEVELDESC: {
      const DXGK_QUERYPAGETABLELEVELDESCIN *in = q->pInputData;
      if (q->InputDataSize < sizeof(*in) || in->LevelIndex > MMU_ROOT)
         return STATUS_INVALID_PARAMETER;
      uint32_t level = in->LevelIndex;
      REPLY(DXGK_PAGE_TABLE_LEVEL_DESC, o);
      o->PageTableIndexBitCount = level == MMU_ROOT ? 1 : 9;
      o->PageTableSizeInBytes = o->PageTableAlignmentInBytes = PAGE_SIZE; /* segments 0 = system memory */
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_QUERYSEGMENT4:
      return q->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4) ? STATUS_BUFFER_TOO_SMALL : segments(q->pOutputData);
   case DXGKQAITYPE_PREFERREDGPUNODE: {
      REPLY(UINT, o);
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_DEVICE_TYPE_CAPS: {
      REPLY(DXGK_DEVICE_TYPE_CAPS, o);
      return STATUS_SUCCESS;
   }
   /* An error in these two makes dxgkrnl throw away its own usage statistics: Task Manager shows an empty page. 0 = not measured. */
   case DXGKQAITYPE_NODEPERFDATA: {
      if (q->InputDataSize < sizeof(UINT) || *(const UINT *)q->pInputData)
         return STATUS_INVALID_PARAMETER;
      REPLY(DXGK_NODE_PERFDATA, o);
      uint64_t mhz = hw_keeps_state ? 0 : 345; /* asked of the GMU (hw_a710.c) and acknowledged, not measured */
      o->MaxFrequency = mhz * 1000000;
#ifdef GW_DDR_VOTE
      uint32_t level = hw_ddr.set; /* once: the executor may change it */
      mhz = !level || (level == HW_295 && hw_ddr.result == HW_DDR_FAILED) /* 295 or 345 */ || hw_stopped.result == HW_STOP_OFF ? 0 /* unknown, or no power */ : level == HW_295 ? 295 : level == 5 ? 500 : mhz;
#endif
      o->Frequency = mhz * 1000000;
      o->MaxFrequency = max(o->MaxFrequency, o->Frequency);
      return STATUS_SUCCESS;
   }
   case DXGKQAITYPE_ADAPTERPERFDATA: {
      if (q->InputDataSize < sizeof(UINT) || *(const UINT *)q->pInputData)
         return STATUS_INVALID_PARAMETER;
      REPLY(DXGK_ADAPTER_PERFDATA, o);
#ifdef GW_TSENS
      o->Temperature = (ULONG)InterlockedCompareExchange(&T.current, 0, 0);
#endif
      o->PowerStateOverride = 1; /* on */
      return STATUS_SUCCESS;
   }
#ifdef GW_TSENS
   case DXGKQAITYPE_ADAPTERPERFDATA_CAPS: {
      if (!q->pInputData || q->InputDataSize < sizeof(UINT) || *(const UINT *)q->pInputData)
         return STATUS_INVALID_PARAMETER;
      REPLY(DXGK_ADAPTER_PERFDATACAPS, o); /* Damage and throttle thresholds unknown. */
      return STATUS_SUCCESS;
   }
#endif
   case DXGKQAITYPE_UMDRIVERPRIVATE: {
      REPLY(struct gg_query_out, o); /* same constants as shell.c do_query */
      o->h.size = sizeof(*o);
      o->h.version = GG_ABI_VERSION;
      o->page_size = GG_PAGE_SIZE;
      o->max_ibs = GG_MAX_IBS;
      o->max_ib_dwords = GG_MAX_IB_DWORDS;
      o->max_inflight = 1;
      o->flags = GG_CAP_COHERENT_NC | GG_CAP_CACHED;
      o->gmem_size = 0x80000;
      o->hbb = 14;
      o->ubwc_mode = 4;
      o->chip_id = 0x07010000;
      o->uche_trap_base = 0x1fffffffff000ull;
      o->va_start = 0x01000000; /* below 16 MiB the GPU may see its own GMEM: not proven (E3b) */
      o->va_size = GW_VA_END - o->va_start;
      o->heap_bytes = SEGMENT_BYTES;
      return STATUS_SUCCESS;
   }
   default:
      return STATUS_NOT_SUPPORTED;
   }
}

static DXGKDDI_GETNODEMETADATA GetNodeMetadata;
static NTSTATUS GetNodeMetadata(IN_CONST_HANDLE adapter, UINT node, OUT_PDXGKARG_GETNODEMETADATA m)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_CALL, 1, node, 0);
   if (node)
      return STATUS_INVALID_PARAMETER;
   RtlZeroMemory(m, sizeof(*m));
   m->EngineType = DXGK_ENGINE_TYPE_3D;
   m->GpuMmuSupported = TRUE;
   return STATUS_SUCCESS;
}

/* ---- objects ---- */

static void *make(SIZE_T bytes) { return ExAllocatePool2(POOL_FLAG_NON_PAGED, bytes, TAG); }

static DXGKDDI_CREATEPROCESS CreateProcess;
static NTSTATUS CreateProcess(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_CREATEPROCESS a)
{
   UNREFERENCED_PARAMETER(adapter);
   ExAcquireFastMutex(&A.tables);
   struct mmu_process *p = mmu_create(&A.mmu);
   ExReleaseFastMutex(&A.tables);
   note(L_PROCESS, p ? p->slot : 0, a->Flags.Value, (uint64_t)p);
   if (!p)
      return STATUS_INSUFFICIENT_RESOURCES;
   a->hKmdProcess = p;
   return STATUS_SUCCESS;
}
static DXGKDDI_DESTROYPROCESS DestroyProcess;
static NTSTATUS DestroyProcess(IN_CONST_HANDLE adapter, IN_CONST_HANDLE process)
{
   UNREFERENCED_PARAMETER(adapter);
   struct mmu_process *p = process;
   note(L_PROCESS_END, p->slot, p->bad, p->root);
   ExAcquireFastMutex(&A.tables);
   mmu_destroy(&A.mmu, p);
   ExReleaseFastMutex(&A.tables);
   return STATUS_SUCCESS;
}

static DXGKDDI_CREATEDEVICE CreateDevice;
static NTSTATUS CreateDevice(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_CREATEDEVICE a)
{
   UNREFERENCED_PARAMETER(adapter);
   struct device *d = make(sizeof(*d));
   note(L_DEVICE, a->Flags.Value, (uint64_t)a->hKmdProcess, (uint64_t)d);
   if (!d)
      return STATUS_INSUFFICIENT_RESOURCES;
   d->process = a->hKmdProcess;
   a->hDevice = d;
   return STATUS_SUCCESS;
}
static DXGKDDI_DESTROYDEVICE DestroyDevice;
static NTSTATUS DestroyDevice(IN_CONST_HANDLE device)
{
   ExFreePoolWithTag(device, TAG);
   return STATUS_SUCCESS;
}

static DXGKDDI_CREATECONTEXT CreateContext;
static NTSTATUS CreateContext(IN_CONST_HANDLE device, INOUT_PDXGKARG_CREATECONTEXT a)
{
   struct device *d = device;
   note(L_CONTEXT, a->Flags.Value, a->NodeOrdinal, (uint64_t)d->process);
   if (a->NodeOrdinal || !d->process)
      return STATUS_INVALID_PARAMETER;
   struct context *c = make(sizeof(*c));
   if (!c)
      return STATUS_INSUFFICIENT_RESOURCES;
   c->process = d->process;
   a->hContext = c;
   RtlZeroMemory(&a->ContextInfo, sizeof(a->ContextInfo));
   a->ContextInfo.DmaBufferSize = a->Flags.SystemContext ? PAGING_BUFFER : USER_BUFFER;
   a->ContextInfo.DmaBufferSegmentSet = 1; /* segment 1: 0 would give the buffer no GPU address */
   a->ContextInfo.DmaBufferPrivateDataSize = SUBMIT_BYTES;
   a->ContextInfo.Caps.NoPatchingRequired = 1;
   a->ContextInfo.Caps.DriverManagesResidency = 1;
   return STATUS_SUCCESS;
}
static DXGKDDI_DESTROYCONTEXT DestroyContext;
static NTSTATUS DestroyContext(IN_CONST_HANDLE context)
{
   ex_forget(&A.ex, &((struct context *)context)->completed);
   ExFreePoolWithTag(context, TAG);
   return STATUS_SUCCESS;
}

static int surface_ok(const void *data, SIZE_T bytes, struct gw_surface *s)
{
   if (!gs_valid(data, bytes, s))
      return 0;
#ifdef GW_DISPLAY
   if (s->flags & GW_PRIMARY)
      return dp_primary_ok(s, &D.fb);
#endif
   return 1;
}
static void drop_allocation(struct allocation *al)
{
#ifdef GW_DISPLAY
   display_disown(al);
#endif
   ExFreePoolWithTag(al, TAG);
}
static DXGKDDI_CREATEALLOCATION CreateAllocation;
static NTSTATUS CreateAllocation(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_CREATEALLOCATION a)
{
   UINT i;
   NTSTATUS s = STATUS_SUCCESS;

   UNREFERENCED_PARAMETER(adapter);
   for (i = 0; i < a->NumAllocations; i++) {
      DXGK_ALLOCATIONINFO *o = &a->pAllocationInfo[i];
      struct gw_alloc in;
      struct allocation *al;
      struct gw_surface surface = {0};
#ifdef GW_REDIRECT
      int ours = 0;
#endif

      s = STATUS_INVALID_PARAMETER;
      if (surface_ok(o->pPrivateDriverData, o->PrivateDriverDataSize, &surface)) { /* the size tells the two apart */
#ifdef GW_REDIRECT
         ours = surface.flags & GW_CACHED; /* asked by our user-mode driver (surface.h). The shared primary of Windows, for GDI, does not have it */
#endif
         if (surface.flags & GW_PRIMARY)
            surface.flags &= ~GW_CACHED; /* VidMm refuses a cached primary: no mode is ever set, black screen (0.0.23.0) */
         in = (struct gw_alloc){GW_MAGIC, surface.flags & GW_CACHED, surface.bytes};
      } else {
         if (!o->pPrivateDriverData || o->PrivateDriverDataSize != sizeof(in))
            break;
         RtlCopyMemory(&in, o->pPrivateDriverData, sizeof(in));
         if (in.magic != GW_MAGIC || in.flags & ~GW_CACHED || !in.bytes || in.bytes > GW_VA_END / 2)
            break;
         RtlZeroMemory(&surface, sizeof(surface));
      }
      s = STATUS_INSUFFICIENT_RESOURCES;
      if (!(al = make(sizeof(*al))))
         break;
      al->bytes = ROUND_TO_PAGES(in.bytes);
      o->Alignment = 0;
      o->Size = al->bytes;
      o->PitchAlignedSize = 0;
      o->HintedBank.Value = 0;
      o->PreferredSegment.Value = 0;
      o->PreferredSegment.SegmentId0 = 1;
      o->SupportedReadSegmentSet = o->SupportedWriteSegmentSet = 1;
      o->EvictionSegmentSet = 0;
      o->PhysicalAdapterIndex = 0;
      o->FlagsWddm2.Value = 0;
      o->FlagsWddm2.CpuVisible = 1;
      o->FlagsWddm2.Cached = in.flags & GW_CACHED;
      al->surface = surface;
#ifdef GW_DISPLAY
      if (surface.flags & GW_PRIMARY) {
         if (!display_adopt(al)) {
            ExFreePoolWithTag(al, TAG);
            s = STATUS_INSUFFICIENT_RESOURCES;
            break;
         }
         o->FlagsWddm2.AccessedPhysically = 1; /* the CPU reads it through the aperture pages: show() */
#ifdef GW_REDIRECT
         if (ours)
            rd_take(al);
#endif
      }
#endif
      o->pAllocationUsageHint = NULL;
      o->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
      o->hAllocation = al;
      s = STATUS_SUCCESS;
   }
   note(L_ALLOC, a->NumAllocations, a->NumAllocations ? a->pAllocationInfo[0].Size : 0, (uint32_t)s);
   if (!NT_SUCCESS(s))
      while (i--) {
         drop_allocation(a->pAllocationInfo[i].hAllocation);
         a->pAllocationInfo[i].hAllocation = NULL;
      }
   return s;
}
static DXGKDDI_DESTROYALLOCATION DestroyAllocation;
static NTSTATUS DestroyAllocation(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_DESTROYALLOCATION a)
{
   UNREFERENCED_PARAMETER(adapter);
   for (UINT i = 0; i < a->NumAllocations; i++)
      drop_allocation(a->pAllocationList[i]);
   return STATUS_SUCCESS;
}
#ifdef GW_DISPLAY
/* Keep the probe bounded even after routine logging stops. */
static void copy_probe(uint32_t event, struct mmu_process *p, uint32_t jobs)
{
   static volatile LONG records;
   if (records < 64 && InterlockedIncrement(&records) <= 64)
      note(L_DISPLAY, event, p->slot, (uint64_t)p->screen_flags << 32 | jobs);
}
#endif
static DXGKDDI_OPENALLOCATIONINFO OpenAllocation;
static NTSTATUS OpenAllocation(IN_CONST_HANDLE device, IN_CONST_PDXGKARG_OPENALLOCATION a)
{
   UNREFERENCED_PARAMETER(device);
   for (UINT i = 0; i < a->NumAllocations; i++) {
#ifdef GW_DISPLAY
      uint32_t kind;
      a->pOpenAllocation[i].hDeviceSpecificAllocation = open_surface(a->pOpenAllocation[i].hAllocation, &kind);
      if (kind && device) {
         struct mmu_process *p = ((struct device *)device)->process;
         if (p && !(InterlockedOr((volatile LONG *)&p->screen_flags, kind) & kind))
            copy_probe(kind == 1 ? 38 : 40, p, p->progress_jobs);
      }
#else
      a->pOpenAllocation[i].hDeviceSpecificAllocation = NULL; /* no state per device */
#endif
   }
   return STATUS_SUCCESS;
}
static DXGKDDI_CLOSEALLOCATION CloseAllocation;
static NTSTATUS CloseAllocation(IN_CONST_HANDLE device, IN_CONST_PDXGKARG_CLOSEALLOCATION a)
{
   UNREFERENCED_PARAMETER(device);
   UNREFERENCED_PARAMETER(a);
   return STATUS_SUCCESS;
}
/* Surfaces with a layout come with the user-mode driver. */
static DXGKDDI_DESCRIBEALLOCATION DescribeAllocation;
static NTSTATUS DescribeAllocation(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_DESCRIBEALLOCATION a)
{
   UNREFERENCED_PARAMETER(adapter);
#ifdef GW_DISPLAY
   return describe_surface(a);
#else
   UNREFERENCED_PARAMETER(a);
   note(L_UNEXPECTED, 1, 0, 0);
   return STATUS_NOT_SUPPORTED;
#endif
}
static DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA GetStandardAllocationDriverData;
static NTSTATUS GetStandardAllocationDriverData(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_GETSTANDARDALLOCATIONDRIVERDATA a)
{
   UNREFERENCED_PARAMETER(adapter);
#ifdef GW_DISPLAY
   NTSTATUS s = standard_surface(a);
   note(L_DISPLAY, 10, a->StandardAllocationType, (uint32_t)s);
   return s;
#else
   note(L_UNEXPECTED, 2, a->StandardAllocationType, 0);
   return STATUS_NOT_SUPPORTED;
#endif
}

/* ---- memory ---- */

/* The handle is ours or it is nobody: never follow an unknown pointer. */
static struct mmu_process *known(HANDLE h)
{
   for (uint32_t i = 1; i < HW_SLOTS; i++)
      if (h == &A.mmu.processes[i] && A.mmu.processes[i].slot)
         return h;
   return NULL;
}

/* An error other than INSUFFICIENT_DMA_BUFFER is a bugcheck, so it is returned only when going on would corrupt memory. */
static DXGKDDI_BUILDPAGINGBUFFER BuildPagingBuffer;
static NTSTATUS BuildPagingBuffer(IN_CONST_HANDLE adapter, IN_PDXGKARG_BUILDPAGINGBUFFER a)
{
   NTSTATUS s = STATUS_SUCCESS;
   uint32_t *p = a->pDmaBuffer, space = a->DmaSize / 4;

   UNREFERENCED_PARAMETER(adapter);
   switch (a->Operation) {
   case DXGK_OPERATION_UPDATE_PAGE_TABLE: {
      const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u = &a->UpdatePageTable;
      note(L_PT, u->PageTableLevel | u->Flags.Repeat << 8 | u->Flags.InitialUpdate << 9 | u->Flags.NotifyEviction << 10,
           u->FirstPteVirtualAddress, (uint64_t)u->StartIndex << 32 | u->NumPageTableEntries);
      for (UINT i = 0; u->pPageTableEntries && i < (u->Flags.Repeat ? 1 : u->NumPageTableEntries); i++) {
         const struct mmu_pte *e = (const struct mmu_pte *)u->pPageTableEntries + i;
         if (e->flags & 1 && (e->flags & ~4ull) != 1) { /* mmu.c refuses it: the process can submit no more */
            note(L_PTE_ODD, i, e->flags, e->page);
            break;
         }
      }
#ifdef GW_RAM_SCAN
      display_pt(u);
#endif
      if (u->UpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL && !u->Flags.Use64KBPages && u->PageTableAddress.CpuVirtual) {
         ExAcquireFastMutex(&A.tables);
         int ok = mmu_update(&A.mmu, known(u->hProcess), u->PageTableLevel, u->PageTableAddress.CpuVirtual,
                             MmGetPhysicalAddress(u->PageTableAddress.CpuVirtual).QuadPart, u->StartIndex, u->NumPageTableEntries,
#ifdef GW_REDIRECT
                             rd_entries(u), u->Flags.Repeat, u->Flags.InitialUpdate);
#else
                             (const struct mmu_pte *)u->pPageTableEntries, u->Flags.Repeat, u->Flags.InitialUpdate);
#endif
         ExReleaseFastMutex(&A.tables);
         if (ok)
            break;
      }
      note(L_PT_REFUSED, u->UpdateMode, u->StartIndex, u->NumPageTableEntries);
      s = STATUS_NOT_SUPPORTED;
      break;
   }
   case DXGK_OPERATION_FLUSH_TLB: { /* called before the contexts are suspended: this wait is the barrier */
      const struct mmu_process *owner = known(a->FlushTlb.hProcess);
      note(L_FLUSH, owner ? owner->slot : 0, a->FlushTlb.StartVirtualAddress, a->FlushTlb.EndVirtualAddress);
      wait_idle(owner ? owner->slot : 0);
      break;
   }
   case DXGK_OPERATION_VIRTUAL_FILL:
      note(L_FILL, a->MultipassOffset, a->FillVirtual.DestinationVirtualAddress, a->FillVirtual.FillSizeInBytes);
      if (!mmu_fill(&p, &space, a->FillVirtual.DestinationVirtualAddress, a->FillVirtual.FillSizeInBytes, a->FillVirtual.FillPattern, &a->MultipassOffset))
         s = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
      break;
   case DXGK_OPERATION_VIRTUAL_TRANSFER:
      note(L_COPY, a->MultipassOffset, a->TransferVirtual.DestinationVirtualAddress, a->TransferVirtual.TransferSizeInBytes);
      if (!mmu_copy(&p, &space, a->TransferVirtual.DestinationVirtualAddress, a->TransferVirtual.SourceVirtualAddress, a->TransferVirtual.TransferSizeInBytes,
                    &a->MultipassOffset))
         s = STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
      break;
   case DXGK_OPERATION_MAP_APERTURE_SEGMENT: /* nothing addresses the aperture physically: every access goes through GPU page tables */
      note(L_APERTURE, 1, a->MapApertureSegment.OffsetInPages, a->MapApertureSegment.NumberOfPages);
#ifdef GW_DISPLAY
      display_map(a); /* except the copy to the screen */
#endif
      break;
   case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
      note(L_APERTURE, 0, a->UnmapApertureSegment.OffsetInPages, a->UnmapApertureSegment.NumberOfPages);
#ifdef GW_DISPLAY
      display_map(a);
#endif
      break;
   case DXGK_OPERATION_NOTIFY_RESIDENCY: /* only for allocations that ask for it; ours do not */
      note(L_OTHER_PAGING, a->Operation, 0, 0);
      break;
   default:
      note(L_OTHER_PAGING, a->Operation, 0, 1);
      save_journal(); /* dxgkrnl stops Windows on this error */
      s = STATUS_NOT_SUPPORTED;
   }
   if (p)
      a->pDmaBuffer = p;
   return s;
}

static DXGKDDI_SETROOTPAGETABLE SetRootPageTable;
static VOID SetRootPageTable(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETROOTPAGETABLE a)
{
   UNREFERENCED_PARAMETER(adapter);
   struct context *c = a->hContext;
   if (!c) {
      note(L_UNEXPECTED, 6, a->Address.SegmentOffset, a->Address.SegmentId);
      return;
   }
   note(L_ROOT, c->process->slot, a->Address.SegmentOffset, a->Address.SegmentId | (uint64_t)a->NumEntries << 32);
   ExAcquireFastMutex(&A.tables);
   if (a->Address.SegmentId || !mmu_set_root(&A.mmu, c->process, a->Address.SegmentOffset))
      c->process->bad = 1;
   ExReleaseFastMutex(&A.tables);
}

/* ---- execution ---- */

static int ib_ok(uint64_t va, uint64_t dwords)
{
   return va && !(va & 3) && dwords && dwords <= GG_MAX_IB_DWORDS && va < GW_VA_END && dwords * 4 <= GW_VA_END - va;
}

#ifdef GW_DISPLAY
/* Present() filled the buffer and cleared the magic: there is no list of IBs */
#define KERNEL_MADE(a) (((a)->Flags.Present || (a)->Flags.Flip) && !((a)->DmaBufferPrivateDataSize >= 4 && *(const uint32_t *)(a)->pDmaBufferPrivateData == GW_MAGIC))
#else
#define KERNEL_MADE(a) 0
#endif
/* Only SUCCESS and INVALID_PARAMETER are legal. A refused fence still retires in order. */
static DXGKDDI_SUBMITCOMMANDVIRTUAL SubmitCommandVirtual;
static NTSTATUS SubmitCommandVirtual(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SUBMITCOMMANDVIRTUAL a)
{
   struct context *c = a->hContext;
   struct ex_ticket ticket = {0};
   const struct gw_progress *progress = NULL;
   uint32_t slot = c ? c->process->slot : 0, count = 0;
   struct gg_ib one = {a->DmaBufferVirtualAddress, a->DmaBufferSize / 4, 0};
   const struct gg_ib *ibs = &one;
   int ok = 1, empty = 0;

   UNREFERENCED_PARAMETER(adapter);
   if (a->Flags.NullRendering || a->Flags.ContextSwitch || (!a->DmaBufferSize && (a->Flags.Paging || !a->DmaBufferUmdPrivateDataSize)))
      empty = 1;
   else if (!c || c->process->bad || !c->process->root)
      ok = 0;
   else if (!a->Flags.Paging && !KERNEL_MADE(a) && a->DmaBufferUmdPrivateDataSize) {
      const struct gw_submit *in = a->pDmaBufferPrivateData; /* kernel copy: it does not change under us */
      UINT size = a->DmaBufferUmdPrivateDataSize;
      ok = in && size >= sizeof(*in) && size <= a->DmaBufferPrivateDataSize && in->magic == GW_MAGIC &&
           (uint16_t)in->count && (uint16_t)in->count <= GG_MAX_IBS;
      if (ok) {
         count = (uint16_t)in->count;
         UINT base = sizeof(*in) + count * sizeof(struct gg_ib);
         ibs = (const struct gg_ib *)(in + 1);
         if (size == base + sizeof(struct gw_progress)) {
            progress = (const struct gw_progress *)(in + 1);
            ok = (uint32_t)progress->value && progress->value != UINT64_MAX;
            ticket = (struct ex_ticket){&c->completed, progress->value, a->Flags.Resubmission, 0};
            ibs = (const struct gg_ib *)(progress + 1);
            static volatile LONG early; /* nearly every job of dwm: log the 1st, 2nd, 4th, 8th... */
            if (progress->early && !a->Flags.Resubmission) {
               LONG n = InterlockedIncrement(&early);
               if (!(n & (n - 1)))
                  note(L_UNEXPECTED, 15, a->SubmissionFenceId, n);
            }
         } else
            ok = size == base;
      }
      if (ok) {
         if (in->count >> 16)
            note(L_UNEXPECTED, 7, a->SubmissionFenceId, in->count >> 16);
         if (ibs[0].iova != a->DmaBufferVirtualAddress || ibs[0].dwords * 4 != a->DmaBufferSize) /* the list is of another submission */
            note(L_UNEXPECTED, 8, (uint64_t)a->Flags.Value << 32 | a->SubmissionFenceId, ibs[0].iova << 32 | ibs[0].dwords);
      }
   } else {
      count = 1;
      ok = !(a->DmaBufferSize & 3);
   }
   for (uint32_t i = 0; ok && i < count; i++)
      ok = ib_ok(ibs[i].iova, ibs[i].dwords);
#ifdef GW_DISPLAY
   if (ok && progress && !a->Flags.Value) {
      struct mmu_process *p = c->process;
      uint32_t jobs = InterlockedIncrement((volatile LONG *)&p->progress_jobs);
      ticket.offscreen = jobs >= 256 && !p->screen_flags && !progress->early;
      if (jobs == 256 || jobs == 16384)
         copy_probe(39, p, jobs);
   }
#endif
   note(ok ? L_SUBMIT : L_REJECT, a->Flags.Value, (uint64_t)slot << 32 | a->SubmissionFenceId, a->DmaBufferVirtualAddress << 32 | a->DmaBufferSize);
   ex_submit(&A.ex, empty ? EX_EMPTY : ok ? EX_RUN : EX_REJECTED, a->SubmissionFenceId, slot, ibs, ok ? count : 0, ticket);
   wake();
   return ok ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* The pointer is mandatory, but a node with GPU virtual addresses never gets physical DMA buffers. */
static DXGKDDI_SUBMITCOMMAND SubmitCommand;
static NTSTATUS SubmitCommand(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SUBMITCOMMAND a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_UNEXPECTED, 3, a->SubmissionFenceId, 0);
   return STATUS_INVALID_PARAMETER;
}

static DXGKDDI_PREEMPTCOMMAND PreemptCommand;
static NTSTATUS PreemptCommand(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_PREEMPTCOMMAND a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_PREEMPT, a->PreemptionFenceId, 0, 0);
   ex_preempt(&A.ex, a->PreemptionFenceId);
   wake();
   return STATUS_SUCCESS;
}

/* A packet that never reached us: we hold nothing for it. */
static DXGKDDI_CANCELCOMMAND CancelCommand;
static NTSTATUS CancelCommand(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_CANCELCOMMAND a)
{
   UNREFERENCED_PARAMETER(adapter);
   UNREFERENCED_PARAMETER(a);
   note(L_CANCEL, 0, 0, 0);
   return STATUS_SUCCESS;
}

static DXGKDDI_PRESENT Present;
static NTSTATUS Present(IN_CONST_HANDLE context, INOUT_PDXGKARG_PRESENT a)
{
   UNREFERENCED_PARAMETER(context);
#ifdef GW_DISPLAY
   NTSTATUS s = present(a);
   if (!NT_SUCCESS(s) && s != STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)
      note(L_UNEXPECTED, 4, a->Flags.Value, (uint32_t)s);
   return s;
#else
   UNREFERENCED_PARAMETER(a);
   note(L_UNEXPECTED, 4, 0, 0);
   return STATUS_NOT_SUPPORTED;
#endif
}

static DXGKDDI_CONTROLINTERRUPT ControlInterrupt;
static NTSTATUS ControlInterrupt(IN_CONST_HANDLE adapter, IN_CONST_DXGK_INTERRUPT_TYPE type, IN_BOOLEAN enable)
{
   UNREFERENCED_PARAMETER(adapter);
#ifdef GW_DISPLAY
   if (type == DXGK_INTERRUPT_CRTC_VSYNC || type == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2) {
      dp_interrupts(&D.dp, !!enable);
      return STATUS_SUCCESS;
   }
#endif
   note(L_UNEXPECTED, 5, type, enable);
   return STATUS_NOT_IMPLEMENTED; /* only VSync is ever asked, and there is none */
}

/* Windows calls this for every hang, also with SupportPerEngineTDR 0 and also if it is NULL (0x7E, builds 11 and 15). A failure leads to
 * ResetFromTimeout, which does the work: collect/2026-12-24-tdr-contract/NOTES.md. */
static DXGKDDI_RESETENGINE ResetEngine;
static NTSTATUS ResetEngine(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_RESETENGINE a)
{
   UNREFERENCED_PARAMETER(adapter);
   UNREFERENCED_PARAMETER(a);
   note(L_CALL, 5, A.ex.last_completed, A.ex.last_accepted);
   return STATUS_UNSUCCESSFUL;
}
/* SUCCESS only if the GPU is proven idle, clean and parked, after a hardware reset if needed. Failure is a bugcheck 0x116. */
static DXGKDDI_RESETFROMTIMEOUT ResetFromTimeout;
static NTSTATUS ResetFromTimeout(IN_CONST_HANDLE adapter)
{
   UNREFERENCED_PARAMETER(adapter);
   ex_reset_begin(&A.ex);
   wake();
   /* 2 s: the executor may be in a frame copy that recovers the GPU itself (0.4 s) and saves its trace to the USB disk */
   for (uint64_t end = KeQueryInterruptTime() + 20000000; !ex_acked(&A.ex) && KeQueryInterruptTime() < end;)
      nap();
   int ok = ex_reset_finish(&A.ex);
#ifdef GW_DDR_VOTE
   ddr.until = 0;
   ex_vote_over(&A.ex); /* also if the job ended by itself and nothing was reset; a raise the logger is still holding is over too */
#endif
#ifdef GW_DISPLAY
   if (ok)
      display_hold(1);
#endif
   note(L_RESET, ok, A.ex.last_completed, A.ex.token);
#ifdef GW_DDR_VOTE
   if (!ok)
      hw_save();
#endif
   if (!ok)
      save_journal(); /* a bugcheck follows. Else the logger saves it: no disk flush while flips are held */
   return ok ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
}
static DXGKDDI_RESTARTFROMTIMEOUT RestartFromTimeout;
static NTSTATUS RestartFromTimeout(IN_CONST_HANDLE adapter)
{
   UNREFERENCED_PARAMETER(adapter);
   ex_restart(&A.ex);
   wake();
#ifdef GW_DISPLAY
   display_hold(0);
#endif
   return A.ex.lost ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}
/* What Windows puts into the 0x117 dump, before it asks for the reset. Most useful first: Windows may cut it. No MMIO: the executor may be on the GPU.
 * hw_dump() follows. Reader: phone/dbginfo.py, same layout. */
static struct {
   uint32_t magic, version, bytes, reason;
   uint64_t now, started; /* 100 ns; started, fence.. looked: valid with running */
   uint32_t running, lost, resetting, acked, abandon, preempts, head, tail, last_completed, last_accepted, wptr, marker, token;
   uint32_t fence, slot, count, looked;
   struct hw_fault fault;
   uint32_t journal_end, reserved[2]; /* entry number after the last one below */
   struct { uint64_t iova; uint32_t dwords, reserved; } ib[32];
   struct { uint32_t what, a; uint64_t b, c; } e[64];
} dbg;
C_ASSERT(sizeof(dbg) == 32 + 26 * 4 + 32 * 16 + 64 * 24);
static void collect(uint32_t reason)
{
   RtlZeroMemory(&dbg, sizeof(dbg));
   dbg.magic = 'BDWG'; /* "GWDB" in memory */
   dbg.version = 1;
   dbg.bytes = sizeof(dbg);
   dbg.reason = reason;
   dbg.now = KeQueryInterruptTime();
   dbg.marker = hw_marker();
   dbg.fault = hw_fault;
   lock();
   const struct ex *x = &A.ex;
   dbg.running = x->running; dbg.lost = x->lost; dbg.resetting = x->resetting; dbg.acked = x->acked; dbg.abandon = x->abandon;
   dbg.preempts = x->preempts; dbg.head = x->head; dbg.tail = x->tail;
   dbg.last_completed = x->last_completed; dbg.last_accepted = x->last_accepted; dbg.token = x->token; dbg.wptr = A.hw.wptr;
   if (x->running && x->ibs) { /* the head entry stays until it is retired, under this lock */
      const struct ex_entry *e = &x->fifo[x->head % EX_FIFO];
      dbg.fence = e->fence; dbg.slot = e->slot; dbg.count = e->count;
#ifdef GW_DISPLAY
      if (A.hw.job.ibs && A.hw.job.fence == e->fence) {
         dbg.started = A.hw.job.started;
         dbg.looked = A.hw.job.looked;
      }
#endif
      for (uint32_t i = 0; i < e->count && i < ARRAYSIZE(dbg.ib); i++) {
         dbg.ib[i].iova = x->ibs[x->head % EX_FIFO][i].iova;
         dbg.ib[i].dwords = x->ibs[x->head % EX_FIFO][i].dwords;
      }
   }
   unlock();
   uint32_t end = min((uint32_t)journal_next, LOG_MAX), n = min(end, (uint32_t)ARRAYSIZE(dbg.e));
   dbg.journal_end = end;
   RtlCopyMemory(dbg.e, &journal.e[end - n], n * sizeof(dbg.e[0]));
}
static DXGKDDI_COLLECTDBGINFO CollectDbgInfo;
static NTSTATUS CollectDbgInfo(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_COLLECTDBGINFO a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_CALL, 3, a->Reason, a->BufferSize);
   if (a->pBuffer) {
      uint32_t size = (uint32_t)min(a->BufferSize, 0x100000u), n = min(size, (uint32_t)sizeof(dbg));
      collect(a->Reason);
      RtlCopyMemory(a->pBuffer, &dbg, n);
      hw_dump((char *)a->pBuffer + n, size - n);
   }
   return STATUS_SUCCESS;
}

/* The always-on counter of this GPU is not mapped yet. */
static DXGKDDI_CALIBRATEGPUCLOCK CalibrateGpuClock;
static NTSTATUS CalibrateGpuClock(IN_CONST_HANDLE adapter, IN UINT32 node, IN UINT32 engine, OUT_PDXGKARG_CALIBRATEGPUCLOCK out)
{
   UNREFERENCED_PARAMETER(adapter);
   UNREFERENCED_PARAMETER(node);
   UNREFERENCED_PARAMETER(engine);
   note(L_CALL, 6, 0, 0);
   RtlZeroMemory(out, sizeof(*out));
   return STATUS_NOT_IMPLEMENTED;
}
/* The clock never changes. */
static DXGKDDI_SETSTABLEPOWERSTATE SetStablePowerState;
static VOID SetStablePowerState(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETSTABLEPOWERSTATE a)
{
   note(L_CALL, 4, 0, 0);
   UNREFERENCED_PARAMETER(adapter);
   UNREFERENCED_PARAMETER(a);
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT driver, _In_ PUNICODE_STRING path)
{
   DRIVER_INITIALIZATION_DATA d = {0}; /* what is not named here stays NULL: MATRIX.md says why */
   d.Version = DXGKDDI_INTERFACE_VERSION;
#define SET(f) d.DxgkDdi##f = f
   SET(AddDevice); SET(StartDevice); SET(StopDevice); SET(RemoveDevice); SET(DispatchIoRequest); SET(InterruptRoutine); SET(DpcRoutine);
   SET(QueryChildRelations); SET(QueryChildStatus); SET(QueryDeviceDescriptor); SET(SetPowerState); SET(ResetDevice); SET(Unload);
   SET(QueryAdapterInfo); SET(GetNodeMetadata);
   SET(CreateProcess); SET(DestroyProcess); SET(CreateDevice); SET(DestroyDevice); SET(CreateContext); SET(DestroyContext);
   SET(CreateAllocation); SET(DestroyAllocation); SET(OpenAllocation); SET(CloseAllocation); SET(DescribeAllocation); SET(GetStandardAllocationDriverData);
   SET(BuildPagingBuffer); SET(SetRootPageTable);
   SET(SubmitCommandVirtual); SET(SubmitCommand); SET(PreemptCommand); SET(CancelCommand); SET(Present); SET(ControlInterrupt);
   SET(ResetEngine); SET(ResetFromTimeout); SET(RestartFromTimeout); SET(CollectDbgInfo); SET(CalibrateGpuClock); SET(SetStablePowerState);
#ifdef GW_DISPLAY
#ifdef GW_BRIGHTNESS
   SET(QueryInterface);
#endif
   SET(IsSupportedVidPn); SET(RecommendFunctionalVidPn); SET(EnumVidPnCofuncModality); SET(CommitVidPn); SET(UpdateActiveVidPnPresentPath); SET(SetTargetGamma);
   SET(RecommendMonitorModes); SET(UpdateMonitorLinkInfo); SET(QueryVidPnHWCapability); SET(SetVidPnSourceAddress); SET(SetVidPnSourceAddressWithMultiPlaneOverlay); SET(SetVidPnSourceVisibility); SET(GetScanLine);
   SET(SetPointerPosition); SET(SetPointerShape); SET(SystemDisplayEnable); SET(SystemDisplayWrite);
   SET(SetVidPnSourceAddressWithMultiPlaneOverlay3);
   d.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = StopAndRelease;
#endif
   NTSTATUS r = DxgkInitialize(driver, path, &d);
   return r;
}
