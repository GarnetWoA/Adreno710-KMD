/* dxgkrnl side of display.c. Included by kmd.c for the full adapter only (GW_DISPLAY): it shares A, note() and make().
 * One source, one always-connected internal target, one mode: what UEFI left on the panel. */
#include "display.h"
#include "copy.h"
#ifdef GW_REFRESH
#include "refresh.h"
#if defined(GW_FLIP_PROBE) || defined(GW_FLIP_SWAP)
#include "flip.h"
#endif
#ifdef GW_FLIP_TRIAL
static int ft_lost;
#endif
static volatile LONG rf_busy, rf_index, rf_count;
#ifdef GW_REFRESH_TEST
#include "refresh_fake.h" /* host test: no hardware */
static void rf_unmap(void) {}
#else
#include "refresh_win.h"
#endif
static struct rf rf_panel;
#endif
#include "colour.c"
#include "../garnet-gpu/core.h"

#define APERTURE_PAGES (SEGMENT_BYTES / PAGE_SIZE)
C_ASSERT(sizeof(PFN_NUMBER) == sizeof(uint64_t));

struct timing { uint64_t count, total, longest; };
struct copy_stats { uint64_t frequency, forced, timeouts, failures; struct timing gpu, cpu; uint64_t lost[3]; /* refreshes without a tick: panel gate busy, after a copy over 6 ms, other */
#ifdef GW_TSENS
   int last, peak; /* hottest valid pair, deci-C */
   unsigned samples, errors;
#endif

#ifdef GW_WHY
   uint64_t why[16];
#endif
};
static struct {
   struct colour colour;
   struct dp dp;
   struct dp_fb fb;
   DXGK_DISPLAY_INFORMATION post; /* as UEFI left it, and given back on stop */
   KSPIN_LOCK lock;
   KIRQL irql;
   FAST_MUTEX pages; /* aperture, scratch: a page is not taken away while it is being copied */
   struct dp_page *aperture;
   struct allocation *volatile primaries[64]; /* live ones; changed under pages */
   uint32_t stamps;
   PMDL scratch;
   uint64_t *pfns;
   PETHREAD thread;
   volatile LONG64 refresh; /* interrupt time of the last tick */
   uint64_t failed_at;     /* last address logged as not shown */
   uint32_t failures_logged, sync_errors;
   KEVENT copied;
   struct dp_image request;
   int force_cpu, copied_ok, disabled, no_edid, ramps_logged;
   uint64_t deadline;
   struct copy_stats stats;
   volatile LONG odd_flips; /* kinds already logged */
} D;

#ifdef GW_FLIP_SWAP
static struct dp_fb fs_fb[2]; /* behind the UEFI picture, same size and pitch; flip_swap.h */
#ifdef GW_RAM_SCAN
static unsigned fs_at[2] = {0xb8ca0000, 0xb99e0000};
uint64_t hw_fb_ram;
#else
static const unsigned fs_at[2] = {0xb8ca0000, 0xb99e0000};
#endif
static unsigned fs_to; /* where the next picture goes: 0 the UEFI picture, 1, 2 */
static void fs_leave(void);
#define TO (fs_to ? &fs_fb[fs_to - 1] : &D.fb)
#define TO_PA (fs_to ? fs_at[fs_to - 1] : (uint64_t)D.post.PhysicAddress.QuadPart)
#else
#define TO (&D.fb)
#define TO_PA D.post.PhysicAddress.QuadPart
#endif

/* ---- display thread ---- */

/* SetVidPnSourceAddress comes at device level: a plain spin lock is not enough. */
static void dlock(void)
{
   KIRQL q;
   KeRaiseIrql(HIGH_LEVEL, &q);
   KeAcquireSpinLockAtDpcLevel(&D.lock);
   D.irql = q;
}
static void dunlock(void)
{
   KIRQL q = D.irql;
   KeReleaseSpinLockFromDpcLevel(&D.lock);
   KeLowerIrql(q);
}

static struct allocation *primary_of(HANDLE h) /* the handle is one of ours, or it is nobody: never follow an unknown pointer */
{
   for (UINT i = 0; h && i < ARRAYSIZE(D.primaries); i++)
      if (D.primaries[i] == h)
         return h;
   return NULL;
}
static struct allocation *primary_with(uint32_t stamp) /* under pages */
{
   for (UINT i = 0; stamp && i < ARRAYSIZE(D.primaries); i++)
      if (D.primaries[i] && D.primaries[i]->stamp == stamp)
         return D.primaries[i];
   return NULL;
}
static uint32_t new_stamp(void) /* under pages */
{
   if (!++D.stamps)
      D.stamps++;
   return D.stamps;
}
/* under pages: whose is a flip that came without a handle? The live mapping at its address says it. */
static void bind_flip(void)
{
   uint64_t at;
   const struct allocation *al;
   if (dp_unbound(&D.dp, &at) && !(at % PAGE_SIZE) && at / PAGE_SIZE < APERTURE_PAGES && (al = primary_with(D.aperture[at / PAGE_SIZE].stamp)))
      dp_bind(&D.dp, at, al->stamp, (uint64_t)al->surface.pitch * al->surface.height);
}
static int display_adopt(struct allocation *al)
{
   int ok = 0;
   ExAcquireFastMutex(&D.pages);
   for (UINT i = 0; !ok && i < ARRAYSIZE(D.primaries); i++)
      if (!D.primaries[i]) {
         al->stamp = new_stamp();
         D.primaries[i] = al;
         ok = 1;
      }
   ExReleaseFastMutex(&D.pages);
   return ok;
}
#ifdef GW_REDIRECT
/* The pixels of a native primary live in contiguous memory of ours, from its creation to its end. Windows' own pages for it stay unused: every
 * GPU mapping and the copy get ours instead, so the video memory manager never moves a picture. A CPU mapping would show the unused pages. */
#define RD_PITCH 5120u
static int fs_uses(uint64_t pa);
static void fs_let_go(uint64_t pa);
static uint32_t rd_jobs; /* end of the job queue when the newest flip came */
static uint32_t rd_last[3]; /* primaries of the last flips, newest first */
#define RD_BYTES 0xd40000u /* 5120 x 2712 in 64 KiB blocks */
static struct { uint8_t *base, *map; uint64_t pa; const struct allocation *owner; } rd_buf[3]; /* dwm has three. Under pages */
static void rd_start(void)
{
   PHYSICAL_ADDRESS lo = {0}, hi = {.QuadPart = 0xffffffff}, none = {0}; /* the display pipe takes 32 bits */
   for (UINT i = 0; i < ARRAYSIZE(rd_buf); i++) {
      if (!rd_buf[i].base && (rd_buf[i].base = MmAllocateContiguousMemorySpecifyCache(RD_BYTES + 0x10000, lo, hi, none, MmWriteCombined)) != NULL) {
         uint64_t pa = MmGetPhysicalAddress(rd_buf[i].base).QuadPart;
         rd_buf[i].pa = (pa + 0xffff) & ~0xffffull;
         rd_buf[i].map = rd_buf[i].base + (rd_buf[i].pa - pa);
      }
      note(L_DISPLAY, 43, i, rd_buf[i].base ? rd_buf[i].pa : 0);
   }
}
static void rd_trim(void) /* under pages, display stopped */
{
   for (UINT i = 0; i < ARRAYSIZE(rd_buf); i++)
      if (rd_buf[i].base && !rd_buf[i].owner && !fs_uses(rd_buf[i].pa)) {
         MmFreeContiguousMemorySpecifyCache(rd_buf[i].base, RD_BYTES + 0x10000, MmWriteCombined);
         rd_buf[i].base = NULL;
      }
}
static void rd_take(struct allocation *al)
{
   uint8_t *map = NULL;
   if (al->surface.width != 1220 || al->surface.height != 2712 || al->surface.pitch != 5120 || al->bytes > RD_BYTES)
      return;
   ExAcquireFastMutex(&D.pages);
   for (UINT i = 0; D.fb.map && !map && i < ARRAYSIZE(rd_buf); i++)
      if (rd_buf[i].base && !rd_buf[i].owner && !fs_uses(rd_buf[i].pa)) {
         rd_buf[i].owner = al;
         map = rd_buf[i].map;
         al->pa = rd_buf[i].pa;
      }
   ExReleaseFastMutex(&D.pages);
   if (map)
      RtlZeroMemory(map, RD_BYTES); /* another program's picture */
   note(L_DISPLAY, 44, al->pa, 0);
}
/* Under A.tables. The entries as Windows gave them, or with our pages. */
static const struct mmu_pte *rd_entries(const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u)
{
   static struct mmu_pte own[512];
   const struct mmu_pte *e = (const struct mmu_pte *)u->pPageTableEntries;
   const struct allocation *al = primary_of(u->hAllocation);
   if (!al || !al->pa || !e || u->PageTableLevel || u->Flags.Repeat || u->NumPageTableEntries > ARRAYSIZE(own) ||
       u->AllocationOffsetInBytes > al->bytes || u->NumPageTableEntries > (al->bytes - u->AllocationOffsetInBytes) / PAGE_SIZE)
      return e;
   for (UINT i = 0; i < u->NumPageTableEntries; i++) {
      own[i] = e[i];
      if (e[i].flags & 1)
         own[i].page = (al->pa + u->AllocationOffsetInBytes) / PAGE_SIZE + i;
   }
   return own;
}
#endif
static void display_disown(struct allocation *al)
{
   if (!primary_of(al))
      return;
   ExAcquireFastMutex(&D.pages);
   if (D.aperture)
      bind_flip(); /* before the answer is gone */
   for (UINT i = 0; i < ARRAYSIZE(D.primaries); i++)
      if (D.primaries[i] == al)
         D.primaries[i] = NULL;
   dp_drop(&D.dp, al->stamp);
#ifdef GW_REDIRECT
   ExReleaseFastMutex(&D.pages);
   if (al->pa)
      fs_let_go(al->pa); /* no new flip finds it; the panel gate comes before pages */
   ExAcquireFastMutex(&D.pages);
   for (UINT i = 0; i < ARRAYSIZE(rd_buf); i++)
      if (rd_buf[i].owner == al)
         rd_buf[i].owner = NULL;
   if (!D.fb.map)
      rd_trim();
#endif
   ExReleaseFastMutex(&D.pages);
}

static int copy_wait(void)
{
   if (!D.deadline) /* from the first look at the running copy: before it this thread may just not have run */
      D.deadline = KeQueryInterruptTime() + 500000; /* 50 ms: no OS fence will time out for us */
   else if (KeQueryInterruptTime() >= D.deadline)
      return 0;
   nap();
   return 1;
}

/* Under pages. Revalidate after queueing: VidMm was free to unmap or destroy while we waited. */
static int copy_frame(const struct dp_image *want, int gpu)
{
   struct dp_image i = *want;
   const struct allocation *al = NULL;
   int ok = 0;

   bind_flip();
   if (dp_live(&D.dp, want)) {
      if (!i.stamp && !(i.address % PAGE_SIZE) && i.address / PAGE_SIZE < APERTURE_PAGES)
         i.stamp = D.aperture[i.address / PAGE_SIZE].stamp; /* taken before the flip was bound */
      al = primary_with(i.stamp);
   }
   if (al && dp_primary_ok(&al->surface, &D.fb)) {
      i.width = al->surface.width;
      i.height = al->surface.height;
      i.pitch = al->surface.pitch;
      i.bytes = (uint64_t)i.pitch * i.height; /* dp_primary_ok() keeps it below DP_MAX_PRIMARY */
      if (dp_pages(D.aperture, APERTURE_PAGES, i.address, i.bytes, i.stamp, D.pfns)) {
#ifdef GW_SCALED
         struct dp_scale scale;
         int scaled = dp_scale(&scale, &D.fb, &i); /* by the size of this primary, not of the last commit: a flip can be older */
         if (scaled)
            scale.colour = D.colour.active;
#endif
         if (gpu) {
            uint32_t faults = hw_fault.count;
            D.deadline = 0;
#ifdef GW_SCALED
            ok = gpu_copy(&A.ex, TO, TO_PA, D.pfns, i.pitch, copy_wait,
                          D.colour.active || scaled ? &D.colour.tables : NULL, scaled ? &scale : NULL);
#else
            ok = gpu_copy(&A.ex, TO, TO_PA, D.pfns, i.pitch, copy_wait,
                          D.colour.active ? &D.colour.tables : NULL);
#endif
            if (ok < 0) /* Failed GX reset after a published copy: containment cannot prove DMA stopped. */
               KeBugCheckEx(0xe0475701, A.ex.token, hw_fault.va, hw_fault.fsr, A.hw.wptr);
            if (!ok && (hw_fault.count != faults || (D.deadline && KeQueryInterruptTime() >= D.deadline)))
               D.disabled = 1; /* do not keep faulting on every refresh */
            return ok;
         }
         ULONG count = (ULONG)BYTES_TO_PAGES(i.bytes);
         MmInitializeMdl(D.scratch, NULL, (SIZE_T)count * PAGE_SIZE);
         D.scratch->MdlFlags |= MDL_PAGES_LOCKED; /* VidMm keeps them locked until it unmaps the aperture range */
         for (ULONG p = 0; p < count; p++)
            MmGetMdlPfnArray(D.scratch)[p] = (PFN_NUMBER)D.pfns[p];
         const uint8_t *src = MmMapLockedPagesSpecifyCache(D.scratch, KernelMode, MmWriteCombined /* as VidMm maps it: CreateAllocation */, NULL, FALSE,
                                                           NormalPagePriority | MdlMappingNoExecute | MdlMappingNoWrite);
         if (src) {
#ifdef GW_SCALED
            if (D.colour.active || scaled) colour_blit(D.colour.active ? &D.colour.tables : NULL,TO,src,i.pitch,scaled ? &scale : NULL);
#else
            if (D.colour.active) colour_blit(&D.colour.tables,TO,src,i.pitch);
#endif
            else dp_blit(TO, src, &i);
            KeMemoryBarrier();
            MmUnmapLockedPages((PVOID)src, D.scratch);
            ok = 1;
         }
      }
   }
   return ok;
}

static void record_copy(struct timing *s, uint64_t start)
{
   uint64_t ticks = KeQueryPerformanceCounter(NULL).QuadPart - start;
   dlock();
   s->count++;
   s->total += ticks;
   if (ticks > s->longest)
      s->longest = ticks;
   dunlock();
}

/* Executor only. Remain at PASSIVE for the hardware gate and recovery. No spin lock across a wait. */
static void display_copy(void)
{
   KeEnterCriticalRegion();
   ExAcquireFastMutexUnsafe(&D.pages);
   uint64_t start = KeQueryPerformanceCounter(NULL).QuadPart;
   D.copied_ok = copy_frame(&D.request, 1);
   ExReleaseFastMutexUnsafe(&D.pages);
   KeLeaveCriticalRegion();
   if (D.copied_ok)
      record_copy(&D.stats.gpu, start);
   else {
      dlock();
      D.stats.failures++;
      dunlock();
   }
   KeSetEvent(&D.copied, IO_NO_INCREMENT, FALSE);
   hw_copy_end();
}

static int show(const struct dp_image *want)
{
   int ok = 0;
   if (A.started && A.thread && !D.force_cpu && !D.disabled) {
      D.request = *want;
      if (ex_request(&A.ex)) {
#ifdef GW_REFRESH
         LARGE_INTEGER tick = {.QuadPart = -(LONGLONG)rf_period(rf_index)};
#else
         LARGE_INTEGER tick = {.QuadPart = -10000000ll / DP_HZ /* unsigned: without ll an absolute time in the past */};
#endif
         wake();
         NTSTATUS result = KeWaitForSingleObject(&D.copied, Executive, KernelMode, FALSE, &tick);
         if (result == STATUS_TIMEOUT && ex_cancel_copy(&A.ex)) {
            dlock();
            D.stats.timeouts++;
            dunlock();
         } else {
            /* A timeout can race the claim: only the executor may release this request now. */
            if (result == STATUS_TIMEOUT)
               KeWaitForSingleObject(&D.copied, Executive, KernelMode, FALSE, NULL);
            ok = D.copied_ok;
         }
      }
   }
   if (!ok) {
      KPRIORITY before = KeSetPriorityThread(KeGetCurrentThread(), 8 /* normal */); /* 8 ms or more of work: not above dwm and input */
      ExAcquireFastMutex(&D.pages);
      uint64_t start = KeQueryPerformanceCounter(NULL).QuadPart;
      ok = copy_frame(want, 0);
      ExReleaseFastMutex(&D.pages);
      KeSetPriorityThread(KeGetCurrentThread(), before);
      if (ok)
         record_copy(&D.stats.cpu, start);
   }
   dlock();
   int on = D.dp.visible && D.dp.active;
   dunlock();
   if (ok)
      D.failed_at = ~0ull;
   else if (on /* else Windows hid the source during the tick: the refusal is right, the next tick is black */ &&
            D.failed_at != want->address && D.failures_logged < 64) {
      D.failed_at = want->address;
      D.failures_logged++;
      note(L_SHOW_FAILED, want->stamp, want->address, want->bytes);
   }
   return ok;
}
static void save_copies(void)
{
   DECLARE_CONST_UNICODE_STRING(path, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm");
   DECLARE_CONST_UNICODE_STRING(name, L"Copies");
   OBJECT_ATTRIBUTES oa;
   HANDLE key;
   dlock();
   struct copy_stats snap = D.stats;
   dunlock();
   if (!snap.frequency)
      return;
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &oa))) {
      ZwSetValueKey(key, (PUNICODE_STRING)&name, 0, REG_BINARY, &snap, sizeof(snap));
      ZwClose(key);
   }
}
/* After on: Windows may give the pages of every primary to somebody else. Waits for a copy that is running. */
static void display_hold(int on)
{
   ExAcquireFastMutex(&D.pages);
   dp_hold(&D.dp, on);
   ExReleaseFastMutex(&D.pages);
#ifdef GW_FLIP_SWAP
   if (on)
      fs_leave();
#endif
}
static void display_damage(void) { if (D.dp.os) dp_damage(&D.dp); }
#ifdef GW_FLIP_SWAP
static void black(void) /* all three: whatever the pipe shows, or is about to */
{
   dp_clear(&D.fb);
   for (UINT i = 0; i < ARRAYSIZE(fs_fb); i++)
      if (fs_fb[i].map)
         dp_clear(&fs_fb[i]);
#ifdef GW_REDIRECT
   for (UINT i = 0; i < ARRAYSIZE(rd_buf); i++)
      if (rd_buf[i].base && fs_uses(rd_buf[i].pa)) /* only if the pipe could not leave it */
         dp_clear(&(struct dp_fb){rd_buf[i].map, 1220, 2712, RD_PITCH});
#endif
}
#else
static void black(void) { dp_clear(&D.fb); }
#endif

static KSYNCHRONIZE_ROUTINE tell_vsync;
#ifdef GW_FLIP_PIPELINE
static uint32_t fs_reported;
#endif
static BOOLEAN tell_vsync(PVOID unused)
{
   DXGKARGCB_NOTIFY_INTERRUPT_DATA d = {0};
   uint64_t address;

   UNREFERENCED_PARAMETER(unused);
   DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 plane = {0};
   if (!dp_vsync(&D.dp, &address, &plane.PresentId))
      return FALSE;
#ifdef GW_FLIP_PIPELINE
   fs_reported=D.dp.done; /* only the refresh thread changes done */
#endif
   /* WDDM 2.7: registering MPO3 selects ID-based completion even for one primary. */
   d.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
   d.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1;
   d.Flags.ValidPhysicalAdapterMask = 1;
   d.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 1;
   d.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &plane;
   A.dxgk.DxgkCbNotifyInterrupt(A.dxgk.DeviceHandle, &d);
   A.dxgk.DxgkCbQueueDpc(A.dxgk.DeviceHandle);
   return TRUE;
}
/* A missed tick leaves the completed ID available for the next one. */
static void vsync(void)
{
   BOOLEAN told;
   NTSTATUS s = A.dxgk.DxgkCbSynchronizeExecution(A.dxgk.DeviceHandle, tell_vsync, NULL, 0, &told);
   if (!NT_SUCCESS(s) && D.sync_errors++ < 16)
      note(L_SYNC_FAILED, (uint32_t)s, D.sync_errors, 0);
}
static KSYNCHRONIZE_ROUTINE probe;
static BOOLEAN probe(PVOID ran) { *(int *)ran = 1; return TRUE; }
#ifdef GW_REFRESH
#include "refresh_thread.h"
#ifdef GW_FLIP_SWAP
static const struct dp_os dpos = {dlock, dunlock, fs_show, black, rf_no_postcopy_irq};
#else
static const struct dp_os dpos = {dlock, dunlock, show, black, rf_no_postcopy_irq};
#endif
#else
static const struct dp_os dpos = {dlock, dunlock, show, black, vsync};
#endif

/* No interrupt from the display controller: a timer at the assumed refresh rate plays its part. */
static KSTART_ROUTINE refresher;
static void refresher(PVOID given)
{
   PEX_TIMER timer = given;
#ifdef GW_REFRESH
   rf_loop(timer);
#else
   LONGLONG period = 10000000 / DP_HZ;

   ExSetTimer(timer, -period, period, NULL);
   while (D.dp.running) {
      KeWaitForSingleObject(timer, Executive, KernelMode, FALSE, NULL);
      InterlockedExchange64(&D.refresh, KeQueryInterruptTime());
      dp_tick(&D.dp);
   }
#endif
   ExDeleteTimer(timer, TRUE, TRUE, NULL);
   PsTerminateSystemThread(STATUS_SUCCESS);
}

/* First thing in StartDevice, on its thread. No GPU, no display register. Nothing can give the display back once it is acquired: what can
 * be tried before is tried before. */
static NTSTATUS display_acquire(void)
{
   NTSTATUS s;

   KeInitializeSpinLock(&D.lock);
   ExInitializeFastMutex(&D.pages);
   D.colour.active = D.colour.v2 = 0;
   D.dp.os = &dpos;
   /* Without it no flip would ever complete. */
   int ran = 0;
   BOOLEAN told = FALSE;
   s = A.dxgk.DxgkCbSynchronizeExecution(A.dxgk.DeviceHandle, probe, &ran, 0, &told);
   if (!NT_SUCCESS(s) || !ran || !told) {
      note(L_SYNC_FAILED, (uint32_t)s, 0, 1);
      return STATUS_DEVICE_CONFIGURATION_ERROR;
   }
   s = A.dxgk.DxgkCbAcquirePostDisplayOwnership(A.dxgk.DeviceHandle, &D.post);
   note(L_POST, s, (uint64_t)D.post.Width << 32 | D.post.Height, D.post.PhysicAddress.QuadPart);
   note(L_POST, D.post.TargetId, D.post.Pitch, D.post.ColorFormat);
   if (!NT_SUCCESS(s))
      return s;
   /* All zero = dxgkrnl does not take us for the boot display (DisableAutoAcpiPostDeivce=1). */
   if (!dp_fb_ok(D.post.Width, D.post.Height, D.post.Pitch) || !D.post.PhysicAddress.QuadPart ||
       (D.post.ColorFormat != D3DDDIFMT_X8R8G8B8 && D.post.ColorFormat != D3DDDIFMT_A8R8G8B8))
      return STATUS_DEVICE_CONFIGURATION_ERROR;
   D.fb.width = D.post.Width;
   D.fb.height = D.post.Height;
   D.fb.pitch = D.post.Pitch;
   return STATUS_SUCCESS;
}

/* No copy and no VSync after it returns. The map stays for the stop screen. */
static void display_quiesce(void)
{
   if (D.thread) {
      dp_run(&D.dp, 0);
      KeWaitForSingleObject(D.thread, Executive, KernelMode, FALSE, NULL);
      ObDereferenceObject(D.thread);
      D.thread = NULL;
   }
}
static void display_stop(void)
{
   display_quiesce();
#ifdef GW_REFRESH
   if (D.dp.running) dp_run(&D.dp, 0); /* thread creation may have failed */
   rf_lock();
   rf_unmap();
   rf_unlock();
#endif
   if (D.fb.map) {
      black(); /* the next owner starts from a black screen */
#ifdef GW_FLIP_SWAP
      fs_unmap();
#endif
      uint8_t *map = D.fb.map;
      D.fb.map = NULL;
      MmUnmapIoSpace(map, (SIZE_T)D.fb.pitch * D.fb.height);
   }
#ifdef GW_REDIRECT
   ExAcquireFastMutex(&D.pages);
   rd_trim();
   ExReleaseFastMutex(&D.pages);
#endif
   if (D.scratch)
      ExFreePoolWithTag(D.scratch, TAG);
   D.scratch = NULL;
   if (D.pfns)
      ExFreePoolWithTag(D.pfns, TAG);
   D.pfns = NULL;
   /* D.aperture stays until RemoveDevice: VidMm may still unmap ranges. */
}

/* Opt in for each trial. A missing, malformed or unreadable setting keeps legacy timings. */
static void read_edid_policy(void)
{
   ULONG disable = 0;
   NTSTATUS status = RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm",
      (RTL_QUERY_REGISTRY_TABLE[]){
         {.Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK,
          .Name = L"DisableEdid", .EntryContext = &disable, .DefaultType = REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT /* the expected type goes here, not in Flags */}, {0}
      }, NULL, NULL);
   D.no_edid = NT_SUCCESS(status) && disable != 0; /* the value is a switch for tests: without it, as at boot, there is an EDID */
   note(L_DISPLAY, 13, D.no_edid, (uint32_t)status);
}

static NTSTATUS display_start(void)
{
   OBJECT_ATTRIBUTES oa;
   HANDLE h;
   NTSTATUS s = STATUS_INSUFFICIENT_RESOURCES;
   PEX_TIMER timer;
   ULONG cpu = 0, size = sizeof(cpu);
   LARGE_INTEGER freq;
   KeQueryPerformanceCounter(&freq);
   RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm",
      (RTL_QUERY_REGISTRY_TABLE[]){
         {.Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK,
          .Name = L"ForceCpuCopy", .EntryContext = &cpu, .DefaultType = REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT | REG_DWORD, .DefaultData = &cpu, .DefaultLength = size}, {0}
      }, NULL, NULL);
#ifdef GW_REFRESH
   rf_start();
#endif
   D.force_cpu = cpu != 0;
   read_edid_policy();
   dlock();
   D.stats.frequency = freq.QuadPart;
   D.stats.forced = D.force_cpu;
   dunlock();
   KeInitializeEvent(&D.copied, SynchronizationEvent, FALSE);

   D.aperture = make(APERTURE_PAGES * sizeof(*D.aperture));
   D.pfns = make(BYTES_TO_PAGES(DP_MAX_PRIMARY) * sizeof(*D.pfns));
   D.scratch = make(MmSizeOfMdl(NULL, DP_MAX_PRIMARY));
   D.fb.map = MmMapIoSpaceEx(D.post.PhysicAddress, (SIZE_T)D.fb.pitch * D.fb.height, PAGE_READWRITE | PAGE_WRITECOMBINE);
   timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
   if (D.aperture && D.pfns && D.scratch && D.fb.map && timer) {
#ifdef GW_FLIP_SWAP
      fs_init();
#endif
#ifdef GW_REDIRECT
      rd_start();
#endif
      D.dp.visible = 1; /* the UEFI picture stays until the first flip */
      dp_run(&D.dp, 1);
      InitializeObjectAttributes(&oa, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
      s = PsCreateSystemThread(&h, THREAD_ALL_ACCESS, &oa, NULL, NULL, refresher, timer);
   }
   if (NT_SUCCESS(s)) {
      s = ObReferenceObjectByHandle(h, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&D.thread, NULL);
      if (!NT_SUCCESS(s)) {
         dp_run(&D.dp, 0);
         ZwWaitForSingleObject(h, FALSE, NULL);
      }
      ZwClose(h);
   } else if (timer)
      ExDeleteTimer(timer, TRUE, TRUE, NULL);
   note(L_DISPLAY, 1, (uint32_t)s, (uint64_t)D.fb.map);
   if (!NT_SUCCESS(s))
      display_stop();
   return s;
}
static void display_remove(void)
{
   if (D.aperture)
      ExFreePoolWithTag(D.aperture, TAG);
   D.aperture = NULL;
}

/* VidMm: pages of the aperture segment. Every primary asks for one (AccessedPhysically). */
static void display_map(const DXGKARG_BUILDPAGINGBUFFER *a)
{
   int map = a->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT, ok;
   uint64_t at = map ? a->MapApertureSegment.OffsetInPages : a->UnmapApertureSegment.OffsetInPages;
   uint64_t count = map ? a->MapApertureSegment.NumberOfPages : a->UnmapApertureSegment.NumberOfPages;
   struct allocation *al = primary_of(map ? a->MapApertureSegment.hAllocation : a->UnmapApertureSegment.hAllocation);
   const uint64_t *pfn = NULL;
   int primary;

   if (!D.aperture)
      return;
   if (map)
      pfn = (const uint64_t *)MmGetMdlPfnArray(a->MapApertureSegment.pMdl) + a->MapApertureSegment.MdlOffset;
   ExAcquireFastMutex(&D.pages);
#ifdef GW_REDIRECT
   if (map && al && al->pa && D.pfns && a->MapApertureSegment.MdlOffset <= al->bytes / PAGE_SIZE &&
       count <= al->bytes / PAGE_SIZE - a->MapApertureSegment.MdlOffset) {
      for (uint64_t i = 0; i < count; i++)
         D.pfns[i] = al->pa / PAGE_SIZE + a->MapApertureSegment.MdlOffset + i;
      pfn = D.pfns;
   }
#endif
   ok = dp_map(D.aperture, APERTURE_PAGES, at, count, pfn, map && al ? al->stamp : 0, &primary);
#ifdef GW_RAM_SCAN
   if (map && al)
      al->at = at - a->MapApertureSegment.MdlOffset;
#endif
   if (ok && primary)
      dp_forget(&D.dp, at * PAGE_SIZE, count * PAGE_SIZE);
   if (!map && al)
      al->stamp = new_stamp(); /* flips made for the old mapping never fit the next one */
   ExReleaseFastMutex(&D.pages);
   if (map && al)
      dp_damage(&D.dp);
   if (!ok)
      note(L_UNEXPECTED, 7, at, count);
}

#ifdef GW_RAM_SCAN
/* Log only. Does Windows name the primary and its offset with every page it maps? Then the driver could give it other pages.
 * DISPLAY 42, offset<<32 | start<<16 | count, table of primaries<<48 | right pages<<32 | first page. */
static void display_pt(const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u)
{
   static volatile LONG records;
   const struct mmu_pte *e = (const struct mmu_pte *)u->pPageTableEntries;
   const struct allocation *al = primary_of(u->hAllocation);
   uint32_t right = 0, who = 0;
   if (!al || !e || u->Flags.Repeat || u->PageTableLevel || !D.aperture || records >= 96 || InterlockedIncrement(&records) > 96)
      return;
   ExAcquireFastMutex(&D.pages);
   uint64_t at = al->at + u->AllocationOffsetInBytes / PAGE_SIZE;
   for (UINT i = 0; i < u->NumPageTableEntries && at < APERTURE_PAGES - i; i++)
      right += e[i].flags & 1 && D.aperture[at + i].stamp == al->stamp && D.aperture[at + i].pfn == e[i].page;
   while (who < ARRAYSIZE(D.primaries) && D.primaries[who] != al)
      who++;
   ExReleaseFastMutex(&D.pages);
   note(L_DISPLAY, 42, u->AllocationOffsetInBytes << 32 | (uint64_t)u->StartIndex << 16 | u->NumPageTableEntries,
        (uint64_t)who << 48 | (uint64_t)right << 32 | (uint32_t)e[0].page);
}
#endif

/* ---- child: the panel ---- */

static NTSTATUS display_children(PDXGK_CHILD_DESCRIPTOR c, ULONG size)
{
   if (size < sizeof(*c))
      return STATUS_BUFFER_TOO_SMALL;
   c->ChildDeviceType = TypeVideoOutput;
   c->ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
   c->ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
   c->ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
   c->ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
   c->AcpiUid = 0;
   c->ChildUid = 0;
   return STATUS_SUCCESS;
}
static NTSTATUS display_child_status(PDXGK_CHILD_STATUS s)
{
   if (s->ChildUid)
      return STATUS_INVALID_PARAMETER;
   if (s->Type != StatusConnection)
      return STATUS_NOT_SUPPORTED;
   s->HotPlug.Connected = TRUE;
   return STATUS_SUCCESS;
}

/* Synthetic EDID 1.4; virtual blanking only. */
static const uint8_t edid[128] = {
   0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x1e, 0x54, 0x10, 0x07, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x24, 0x01, 0x04, 0xa0, 0x07, 0x0f, 0x78, 0x02, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26,
   0x0f, 0x50, 0x54, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
   0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x7c, 0x53, 0xc4, 0x50, 0x40, 0x98, 0x1c, 0xa0, 0x10, 0x20,
   0x34, 0x00, 0x46, 0x9a, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x54, 0x69, 0x61,
   0x6e, 0x4d, 0x61, 0x20, 0x4e, 0x31, 0x36, 0x0a, 0x20, 0x20, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x92,
};
static int panel_ok(void)
{
   unsigned sum=0;
   for (unsigned j=0;j<sizeof(edid);j++) sum+=edid[j];
   return !D.no_edid && !(sum&255) && D.fb.width==1220 && D.fb.height==2712 &&
      edid[56]==196 && edid[58]==0x40 && edid[59]==152 && edid[61]==0xa0 &&
      edid[57]==80 && edid[60]==28 && (edid[54]+256u*edid[55])*10000==1300*2740*DP_HZ;
}
static NTSTATUS descriptor(DXGK_DEVICE_DESCRIPTOR *d)
{
   if (!d || !panel_ok()) return STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
   if (d->DescriptorOffset>=sizeof(edid) || d->DescriptorLength>sizeof(edid)-d->DescriptorOffset)
      return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
   if (!d->DescriptorBuffer || !d->DescriptorLength) return STATUS_INVALID_PARAMETER;
   memcpy(d->DescriptorBuffer,edid+d->DescriptorOffset,d->DescriptorLength);
   return STATUS_SUCCESS;
}
/* D.pages held. No VidPn callback under this lock. 0 = a ramp we cannot read: the old one stays. It never costs a mode. */
static int apply_ramp(const D3DKMDT_GAMMA_RAMP *g)
{
   if (!g->Type) return 1; /* path has no new transform */
   int ok=valid_ramp(g);
   if (ok) {
      compile_colour(&D.colour,g);
      dp_damage(&D.dp);
   }
   if (D.ramps_logged < 32) { /* Night light fades send hundreds */
      D.ramps_logged++;
      note(L_DISPLAY,ok ? 12 : 14,g->Type,g->DataSize);
   }
   return ok;
}
static DXGKDDI_SETTARGETGAMMA SetTargetGamma;
static NTSTATUS APIENTRY SetTargetGamma(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETTARGETGAMMA a)
{
   UNREFERENCED_PARAMETER(adapter);
   if (a->TargetId || !a->GammaRamp.Type) return STATUS_INVALID_PARAMETER;
   ExAcquireFastMutex(&D.pages);
   int ok=apply_ramp(&a->GammaRamp);
   ExReleaseFastMutex(&D.pages);
   return ok ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* ---- modes ---- */

#ifdef GW_REFRESH
static unsigned mode_count(void) { return (unsigned)rf_count; }
static void signal_info(D3DKMDT_VIDEO_SIGNAL_INFO *v, unsigned mode)
{
   RtlZeroMemory(v, sizeof(*v));
   v->VideoStandard = D3DKMDT_VSS_OTHER;
   v->ActiveSize.cx = D.fb.width;
   v->ActiveSize.cy = D.fb.height;
   v->TotalSize.cx = 1370;
   v->TotalSize.cy = rf_vt[mode];
   v->PixelRate = 452428800; /* logical: 1370 x 5504 x 60; less than that shows as 59 Hz */
   v->HSyncFreq.Numerator = v->VSyncFreq.Numerator = 452428800;
   v->HSyncFreq.Denominator = 1370;
   v->VSyncFreq.Denominator = 1370 * rf_vt[mode];
   v->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}
#else
static void signal_info(D3DKMDT_VIDEO_SIGNAL_INFO *v)
{
   RtlZeroMemory(v, sizeof(*v));
   v->VideoStandard = D3DKMDT_VSS_OTHER;
   v->TotalSize.cx = v->ActiveSize.cx = D.fb.width;
   v->TotalSize.cy = v->ActiveSize.cy = D.fb.height;
   if (panel_ok()) { v->TotalSize.cx=1300; v->TotalSize.cy=2740; }
   v->VSyncFreq.Numerator = DP_HZ;
   v->VSyncFreq.Denominator = 1;
   v->HSyncFreq.Numerator = DP_HZ * v->TotalSize.cy;
   v->HSyncFreq.Denominator = 1;
   v->PixelRate = (SIZE_T)DP_HZ * v->TotalSize.cx * v->TotalSize.cy;
   v->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}
#endif

#ifdef GW_SCALED
/* Identity is for equal sizes only. Stretched at the panel size is the same picture. */
static int pair_ok(int source, D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling) { return source <= 1 || scaling != D3DKMDT_VPPS_IDENTITY; }
static NTSTATUS add_source(const DXGK_VIDPN_INTERFACE *v, D3DKMDT_HVIDPN vidpn, UINT id, D3DKMDT_VIDPN_PRESENT_PATH_SCALING scaling)
#else
static NTSTATUS add_source(const DXGK_VIDPN_INTERFACE *v, D3DKMDT_HVIDPN vidpn, UINT id)
#endif
{
   D3DKMDT_HVIDPNSOURCEMODESET set;
   const DXGK_VIDPNSOURCEMODESET_INTERFACE *i;
   D3DKMDT_VIDPN_SOURCE_MODE *m;
   NTSTATUS s = v->pfnCreateNewSourceModeSet(vidpn, id, &set, &i);

   if (!NT_SUCCESS(s))
      return s;
#ifdef GW_SCALED
   uint32_t w, h;
   for (unsigned size = 0; dp_size(&D.fb, size, &w, &h) && pair_ok(size + 1, scaling); size++) {
      s = i->pfnCreateNewModeInfo(set, &m);
      if (!NT_SUCCESS(s))
         break;
      m->Type = D3DKMDT_RMT_GRAPHICS;
      m->Format.Graphics.PrimSurfSize.cx = m->Format.Graphics.VisibleRegionSize.cx = w;
      m->Format.Graphics.PrimSurfSize.cy = m->Format.Graphics.VisibleRegionSize.cy = h;
      m->Format.Graphics.Stride = dp_pitch(w);
      m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
      m->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
      m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
      s = i->pfnAddMode(set, m);
      if (!NT_SUCCESS(s)) {
         i->pfnReleaseModeInfo(set, m);
         if (s != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            break;
      }
   }
#else
   s = i->pfnCreateNewModeInfo(set, &m);
   if (NT_SUCCESS(s)) {
      m->Type = D3DKMDT_RMT_GRAPHICS;
      m->Format.Graphics.PrimSurfSize.cx = m->Format.Graphics.VisibleRegionSize.cx = D.fb.width;
      m->Format.Graphics.PrimSurfSize.cy = m->Format.Graphics.VisibleRegionSize.cy = D.fb.height;
      m->Format.Graphics.Stride = dp_pitch(D.fb.width);
      m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
      m->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
      m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
      s = i->pfnAddMode(set, m);
      if (!NT_SUCCESS(s))
         i->pfnReleaseModeInfo(set, m);
   }
#endif
   if (NT_SUCCESS(s) || s == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
      s = v->pfnAssignSourceModeSet(vidpn, id, set);
   if (!NT_SUCCESS(s))
      v->pfnReleaseSourceModeSet(vidpn, set);
   return s;
}
static NTSTATUS add_target(const DXGK_VIDPN_INTERFACE *v, D3DKMDT_HVIDPN vidpn, UINT id)
{
   D3DKMDT_HVIDPNTARGETMODESET set;
   const DXGK_VIDPNTARGETMODESET_INTERFACE *i;
   D3DKMDT_VIDPN_TARGET_MODE *m;
   NTSTATUS s = v->pfnCreateNewTargetModeSet(vidpn, id, &set, &i);

   if (!NT_SUCCESS(s))
      return s;
#ifdef GW_REFRESH
   for (unsigned slot = 0; slot < mode_count(); slot++) {
      unsigned mode = rf_slot(slot);
      s = i->pfnCreateNewModeInfo(set, &m);
      if (!NT_SUCCESS(s))
         break;
      signal_info(&m->VideoSignalInfo, mode);
      m->Preference = mode ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED;
      s = i->pfnAddMode(set, m);
      if (!NT_SUCCESS(s)) {
         i->pfnReleaseModeInfo(set, m);
         if (s != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            break;
      }
   }
#else
   s = i->pfnCreateNewModeInfo(set, &m);
   if (NT_SUCCESS(s)) {
      signal_info(&m->VideoSignalInfo);
      m->Preference = D3DKMDT_MP_PREFERRED;
      s = i->pfnAddMode(set, m);
      if (!NT_SUCCESS(s))
         i->pfnReleaseModeInfo(set, m);
   }
#endif
   if (NT_SUCCESS(s) || s == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
      s = v->pfnAssignTargetModeSet(vidpn, id, set);
   if (!NT_SUCCESS(s))
      v->pfnReleaseTargetModeSet(vidpn, set);
   return s;
}

/* ---- one judge for IsSupported, EnumCofunc, Commit and UpdateActive ---- */

static int path_ok(const D3DKMDT_VIDPN_PRESENT_PATH *p)
{
   const D3DKMDT_VIDPN_PRESENT_PATH_TRANSFORMATION *t = &p->ContentTransformation;
   return !p->VidPnSourceId && !p->VidPnTargetId &&
#ifdef GW_SCALED
          (t->Scaling == D3DKMDT_VPPS_STRETCHED ||
#else
          (
#endif
           t->Scaling == D3DKMDT_VPPS_IDENTITY || t->Scaling == D3DKMDT_VPPS_UNPINNED || t->Scaling == D3DKMDT_VPPS_NOTSPECIFIED || !t->Scaling) &&
          (t->Rotation == D3DKMDT_VPPR_IDENTITY || t->Rotation == D3DKMDT_VPPR_UNPINNED || t->Rotation == D3DKMDT_VPPR_NOTSPECIFIED || !t->Rotation);
}
#ifdef GW_SCALED
static int source_ok(const D3DKMDT_VIDPN_SOURCE_MODE *m) /* size + 1 */
{
   const D3DKMDT_GRAPHICS_RENDERING_FORMAT *g = &m->Format.Graphics;
   uint32_t w, h;
   for (unsigned size = 0; m->Type == D3DKMDT_RMT_GRAPHICS && dp_size(&D.fb, size, &w, &h); size++)
      if (g->PrimSurfSize.cx == w && g->PrimSurfSize.cy == h && g->VisibleRegionSize.cx == w && g->VisibleRegionSize.cy == h && g->PixelFormat == D3DDDIFMT_A8R8G8B8)
         return (int)size + 1;
   return 0;
}
#else
static int source_ok(const D3DKMDT_VIDPN_SOURCE_MODE *m)
{
   const D3DKMDT_GRAPHICS_RENDERING_FORMAT *g = &m->Format.Graphics;
   return m->Type == D3DKMDT_RMT_GRAPHICS && g->PrimSurfSize.cx == D.fb.width && g->PrimSurfSize.cy == D.fb.height &&
          g->VisibleRegionSize.cx == D.fb.width && g->VisibleRegionSize.cy == D.fb.height && g->PixelFormat == D3DDDIFMT_A8R8G8B8;
}
#endif
#ifdef GW_REFRESH
static int target_ok(const D3DKMDT_VIDPN_TARGET_MODE *m) /* mode + 1 */
{
   const D3DKMDT_VIDEO_SIGNAL_INFO *v = &m->VideoSignalInfo;
   for (unsigned slot = 0; slot < mode_count(); slot++) {
      unsigned mode = rf_slot(slot);
      if (v->ActiveSize.cx == 1220 && v->ActiveSize.cy == 2712 && v->TotalSize.cx == 1370 && v->TotalSize.cy == rf_vt[mode] &&
          v->PixelRate == 452428800 && v->ScanLineOrdering == D3DDDI_VSSLO_PROGRESSIVE &&
          v->HSyncFreq.Denominator && v->VSyncFreq.Denominator &&
          v->HSyncFreq.Numerator * 1370ull == 452428800ull * v->HSyncFreq.Denominator &&
          v->VSyncFreq.Numerator * 1370ull * rf_vt[mode] == 452428800ull * v->VSyncFreq.Denominator)
         return (int)mode + 1;
   }
   return 0;
}
#else
static int target_ok(const D3DKMDT_VIDPN_TARGET_MODE *m)
{
   const D3DKMDT_VIDEO_SIGNAL_INFO *v = &m->VideoSignalInfo;
   return v->ActiveSize.cx == D.fb.width && v->ActiveSize.cy == D.fb.height && v->VSyncFreq.Denominator &&
          v->VSyncFreq.Numerator == (uint64_t)DP_HZ * v->VSyncFreq.Denominator;
}
#endif

/* Fails when the pinned mode is not ours. */
static NTSTATUS pinned_source(const DXGK_VIDPN_INTERFACE *v, D3DKMDT_HVIDPN vidpn, UINT id, int *pinned)
{
   D3DKMDT_HVIDPNSOURCEMODESET set = NULL;
   const DXGK_VIDPNSOURCEMODESET_INTERFACE *i = NULL;
   const D3DKMDT_VIDPN_SOURCE_MODE *m = NULL;
   NTSTATUS s = v->pfnAcquireSourceModeSet(vidpn, id, &set, &i);

   *pinned = 0;
   if (!NT_SUCCESS(s) || !set || !i)
      return s;
   s = i->pfnAcquirePinnedModeInfo(set, &m);
   if (NT_SUCCESS(s) && s != STATUS_GRAPHICS_MODE_NOT_PINNED && m) {
      *pinned = 1;
      s = source_ok(m) ? STATUS_SUCCESS : STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
#ifdef GW_SCALED
      *pinned = source_ok(m); /* one-based size survives the release */
#endif
      i->pfnReleaseModeInfo(set, m);
   }
   v->pfnReleaseSourceModeSet(vidpn, set);
   return NT_SUCCESS(s) ? STATUS_SUCCESS : s;
}
static NTSTATUS pinned_target(const DXGK_VIDPN_INTERFACE *v, D3DKMDT_HVIDPN vidpn, UINT id, int *pinned)
{
   D3DKMDT_HVIDPNTARGETMODESET set = NULL;
   const DXGK_VIDPNTARGETMODESET_INTERFACE *i = NULL;
   const D3DKMDT_VIDPN_TARGET_MODE *m = NULL;
   NTSTATUS s = v->pfnAcquireTargetModeSet(vidpn, id, &set, &i);

   *pinned = 0;
   if (!NT_SUCCESS(s) || !set || !i)
      return s;
   s = i->pfnAcquirePinnedModeInfo(set, &m);
   if (NT_SUCCESS(s) && s != STATUS_GRAPHICS_MODE_NOT_PINNED && m) {
      *pinned = 1;
      s = target_ok(m) ? STATUS_SUCCESS : STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
#ifdef GW_REFRESH
      *pinned = target_ok(m); /* one-based mode survives the release */
#endif
      i->pfnReleaseModeInfo(set, m);
   }
   v->pfnReleaseTargetModeSet(vidpn, set);
   return NT_SUCCESS(s) ? STATUS_SUCCESS : s;
}

struct vidpn {
   const DXGK_VIDPN_INTERFACE *v;
   const DXGK_VIDPNTOPOLOGY_INTERFACE *ti;
   D3DKMDT_HVIDPNTOPOLOGY t;
   SIZE_T paths;
   const D3DKMDT_VIDPN_PRESENT_PATH *path; /* source 0 to target 0, the only one there can be; NULL = no path. close_vidpn() releases it */
   int source_pinned, target_pinned;
};
static void close_vidpn(struct vidpn *n)
{
   if (n->path)
      n->ti->pfnReleasePathInfo(n->t, n->path);
   n->path = NULL;
}
/* Success = nothing in it that this screen cannot do. Always close. */
static NTSTATUS open_vidpn(D3DKMDT_HVIDPN vidpn, struct vidpn *n)
{
   RtlZeroMemory(n, sizeof(*n));
   NTSTATUS s = A.dxgk.DxgkCbQueryVidPnInterface(vidpn, DXGK_VIDPN_INTERFACE_VERSION_V1, &n->v);
   if (NT_SUCCESS(s))
      s = n->v->pfnGetTopology(vidpn, &n->t, &n->ti);
   if (NT_SUCCESS(s))
      s = n->ti->pfnGetNumPaths(n->t, &n->paths);
   if (!NT_SUCCESS(s) || !n->paths)
      return s;
   if (n->paths > 1)
      return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
   s = n->ti->pfnAcquireFirstPathInfo(n->t, &n->path);
   if (!NT_SUCCESS(s) || !n->path) {
      n->path = NULL;
      return NT_SUCCESS(s) ? STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY : s;
   }
   if (!path_ok(n->path))
      return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
   s = pinned_source(n->v, vidpn, 0, &n->source_pinned);
#ifdef GW_SCALED
   if (NT_SUCCESS(s) && !pair_ok(n->source_pinned, n->path->ContentTransformation.Scaling))
      return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED; /* here, before CommitVidPn touches the panel rate */
#endif
   return NT_SUCCESS(s) ? pinned_target(n->v, vidpn, 0, &n->target_pinned) : s;
}

static DXGKDDI_ISSUPPORTEDVIDPN IsSupportedVidPn;
static NTSTATUS IsSupportedVidPn(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_ISSUPPORTEDVIDPN a)
{
   struct vidpn n;

   UNREFERENCED_PARAMETER(adapter);
   a->IsVidPnSupported = TRUE;
   if (!a->hDesiredVidPn) /* nothing on screen */
      return STATUS_SUCCESS;
   NTSTATUS s = open_vidpn(a->hDesiredVidPn, &n);
   close_vidpn(&n);
   a->IsVidPnSupported = NT_SUCCESS(s);
   note(L_DISPLAY, 2, (uint32_t)s, n.paths);
   return STATUS_SUCCESS; /* "no" is an answer, not a failure */
}

static DXGKDDI_RECOMMENDFUNCTIONALVIDPN RecommendFunctionalVidPn;
static NTSTATUS RecommendFunctionalVidPn(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_RECOMMENDFUNCTIONALVIDPN_CONST a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_DISPLAY, 3, a->RequestReason, a->NumberOfVidPnTargets);
   return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN; /* one panel: Windows needs no advice */
}

static DXGKDDI_ENUMVIDPNCOFUNCMODALITY EnumVidPnCofuncModality;
static NTSTATUS EnumVidPnCofuncModality(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_ENUMVIDPNCOFUNCMODALITY_CONST a)
{
   struct vidpn n;
   D3DKMDT_HVIDPN vidpn = a->hConstrainingVidPn;

   UNREFERENCED_PARAMETER(adapter);
   NTSTATUS s = open_vidpn(vidpn, &n);
   note(L_DISPLAY, 4, (uint32_t)s, (uint64_t)a->EnumPivotType << 32 | n.paths);
   if (NT_SUCCESS(s) && n.path) {
      /* What is pinned, or is the pivot, stays as it is. */
      if (a->EnumPivotType != D3DKMDT_EPT_VIDPNSOURCE && !n.source_pinned)
#ifdef GW_SCALED
         s = add_source(n.v, vidpn, 0, n.path->ContentTransformation.Scaling);
#else
         s = add_source(n.v, vidpn, 0);
#endif
      if (NT_SUCCESS(s) && a->EnumPivotType != D3DKMDT_EPT_VIDPNTARGET && !n.target_pinned)
         s = add_target(n.v, vidpn, 0);
      D3DKMDT_VIDPN_PRESENT_PATH p = *n.path;
      int change = 0;
      if (a->EnumPivotType != D3DKMDT_EPT_SCALING && p.ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
         RtlZeroMemory(&p.ContentTransformation.ScalingSupport, sizeof(p.ContentTransformation.ScalingSupport));
#ifdef GW_SCALED
         p.ContentTransformation.ScalingSupport.Identity = n.source_pinned <= 1;
         p.ContentTransformation.ScalingSupport.Stretched = 1; /* all that pair_ok() accepts */
#else
         p.ContentTransformation.ScalingSupport.Identity = 1;
#endif
         change = 1;
      }
      if (a->EnumPivotType != D3DKMDT_EPT_ROTATION && p.ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
         RtlZeroMemory(&p.ContentTransformation.RotationSupport, sizeof(p.ContentTransformation.RotationSupport));
         p.ContentTransformation.RotationSupport.Identity = 1;
         change = 1;
      }
      if (NT_SUCCESS(s) && change)
         s = n.ti->pfnUpdatePathSupportInfo(n.t, &p);
      if (!NT_SUCCESS(s))
         note(L_DISPLAY, 5, (uint32_t)s, 0);
   }
   close_vidpn(&n);
   return s;
}

/* The panel already shows the only mode: all there is to do is to start or to end the copying. */
static DXGKDDI_COMMITVIDPN CommitVidPn;
static NTSTATUS CommitVidPn(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_COMMITVIDPN_CONST a)
{
   struct vidpn n;

   UNREFERENCED_PARAMETER(adapter);
   NTSTATUS s = open_vidpn(a->hFunctionalVidPn, &n);
   int on = n.path != NULL && !a->Flags.PathPoweredOff;
   if (NT_SUCCESS(s) && on && (!n.source_pinned || !n.target_pinned))
      s = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
#ifdef GW_REFRESH
   if (NT_SUCCESS(s) && !rf_commit(on ? (unsigned)n.target_pinned - 1 : 0,on))
      s = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
#endif
   if (NT_SUCCESS(s)) {
      ExAcquireFastMutex(&D.pages);
      if (on) apply_ramp(&n.path->GammaRamp);
      dp_active(&D.dp, on);
      if (!n.paths) {
         const D3DKMDT_GAMMA_RAMP reset = {.Type=D3DDDI_GAMMARAMP_DEFAULT};
         apply_ramp(&reset);
         dp_drop(&D.dp, 0); /* power-off alone keeps image and colour */
      }
      ExReleaseFastMutex(&D.pages);
   }
#ifdef GW_SCALED
   note(L_DISPLAY, 24, n.source_pinned, n.path ? n.path->ContentTransformation.Scaling : 0);
#endif
   close_vidpn(&n);
   note(L_DISPLAY, 6, (uint32_t)s, (uint64_t)on << 32 | n.paths);
   return s;
}

static DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH UpdateActiveVidPnPresentPath;
static NTSTATUS UpdateActiveVidPnPresentPath(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_UPDATEACTIVEVIDPNPRESENTPATH_CONST a)
{
   const D3DKMDT_VIDPN_PRESENT_PATH *p = &a->VidPnPresentPathInfo;
   UNREFERENCED_PARAMETER(adapter);
   note(L_DISPLAY, 7, p->ContentTransformation.Scaling, p->ContentTransformation.Rotation);
   if (!path_ok(p)) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
   ExAcquireFastMutex(&D.pages);
   int ok = apply_ramp(&p->GammaRamp);
   ExReleaseFastMutex(&D.pages);
   return ok ? STATUS_SUCCESS : STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED;
}

static DXGKDDI_RECOMMENDMONITORMODES RecommendMonitorModes;
static NTSTATUS RecommendMonitorModes(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_RECOMMENDMONITORMODES_CONST a)
{
   const DXGK_MONITORSOURCEMODESET_INTERFACE *i = a->pMonitorSourceModeSetInterface;
   D3DKMDT_MONITOR_SOURCE_MODE *m;

   UNREFERENCED_PARAMETER(adapter);
   if (a->VideoPresentTargetId)
      return STATUS_INVALID_PARAMETER;
#ifdef GW_REFRESH
   for (unsigned slot = 0; slot < mode_count(); slot++) {
      unsigned mode = rf_slot(slot);
      NTSTATUS s = i->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m);
      if (!NT_SUCCESS(s))
         return s;
      signal_info(&m->VideoSignalInfo, mode);
      m->ColorBasis = D3DKMDT_CB_SRGB;
      m->ColorCoeffDynamicRanges.FirstChannel = m->ColorCoeffDynamicRanges.SecondChannel = m->ColorCoeffDynamicRanges.ThirdChannel = 8;
      m->Origin = D3DKMDT_MCO_DRIVER;
      m->Preference = mode ? D3DKMDT_MP_NOTPREFERRED : D3DKMDT_MP_PREFERRED;
      s = i->pfnAddMode(a->hMonitorSourceModeSet, m);
      note(L_DISPLAY, 8, (uint32_t)s, 0);
      if (!NT_SUCCESS(s)) {
         i->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m);
         if (s != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            return s;
      }
   }
   return STATUS_SUCCESS;
#else
   NTSTATUS s = i->pfnCreateNewModeInfo(a->hMonitorSourceModeSet, &m);
   if (!NT_SUCCESS(s))
      return s;
   signal_info(&m->VideoSignalInfo);
   m->ColorBasis = D3DKMDT_CB_SRGB;
   m->ColorCoeffDynamicRanges.FirstChannel = m->ColorCoeffDynamicRanges.SecondChannel = m->ColorCoeffDynamicRanges.ThirdChannel = 8;
   m->Origin = D3DKMDT_MCO_DRIVER;
   m->Preference = D3DKMDT_MP_PREFERRED;
   s = i->pfnAddMode(a->hMonitorSourceModeSet, m);
   note(L_DISPLAY, 8, (uint32_t)s, 0);
   if (!NT_SUCCESS(s))
      i->pfnReleaseModeInfo(a->hMonitorSourceModeSet, m);
   return s == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET ? STATUS_SUCCESS : s;
#endif
}

/* Not optional from WDDM 2.4 on: without it dxgkrnl fails the monitor with NOT_SUPPORTED, and the adapter with it (event 549, 0.0.22.0). */
static DXGKDDI_UPDATEMONITORLINKINFO UpdateMonitorLinkInfo;
static NTSTATUS UpdateMonitorLinkInfo(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_UPDATEMONITORLINKINFO a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_DISPLAY, 11, a->VideoPresentTargetId, a->MonitorLinkInfo.UsageHints.Value);
   if (a->VideoPresentTargetId)
      return STATUS_INVALID_PARAMETER;
   a->MonitorLinkInfo.Capabilities.Value = 0; /* plain 8 bit sRGB: no HDR, wide colour, stereo or dithering */
   RtlZeroMemory(&a->MonitorLinkInfo.DitheringSupport, sizeof(a->MonitorLinkInfo.DitheringSupport));
   return STATUS_SUCCESS;
}

static DXGKDDI_QUERYVIDPNHWCAPABILITY QueryVidPnHWCapability;
static NTSTATUS QueryVidPnHWCapability(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_QUERYVIDPNHWCAPABILITY a)
{
   UNREFERENCED_PARAMETER(adapter);
   RtlZeroMemory(&a->VidPnHWCaps, sizeof(a->VidPnHWCaps)); /* no rotation, scaling, overlay or cloning in hardware */
#ifdef GW_SCALED
   struct vidpn n;
   if (NT_SUCCESS(open_vidpn(a->hFunctionalVidPn, &n)))
      a->VidPnHWCaps.DriverScaling = n.source_pinned > 1; /* the GPU does it, not the display hardware */
   close_vidpn(&n);
#endif
   return a->SourceId || a->TargetId ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}

/* ---- scanout ---- */

/* Up to device level. An error stops Windows, so there is none: what cannot be shown is logged by show() and still completes. */
static NTSTATUS primary_flip(IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS a, uint64_t present)
{
   const struct allocation *al = primary_of(a->hAllocation);
   struct dp_image i = {.address = a->PrimarySegment == 1 ? (uint64_t)a->PrimaryAddress.QuadPart : ~0ull};

   i.present = present;
   note(L_FLIP, a->Flags.Value, a->PrimaryAddress.QuadPart, (uint64_t)a->PrimarySegment << 32 | (al ? al->stamp : 0));
   if (a->VidPnSourceId)
      return STATUS_SUCCESS;
   if (al) { /* else show() finds the owner by the mapping, or shows nothing */
      i.stamp = al->stamp;
      i.bytes = (uint64_t)al->surface.pitch * al->surface.height;
   }
#ifdef GW_REDIRECT
   rd_jobs = A.ex.tail;
   rd_last[2] = rd_last[1];
   rd_last[1] = rd_last[0];
   rd_last[0] = i.stamp;
#endif
   dp_flip(&D.dp, &i);
   return STATUS_SUCCESS;
}
static DXGKDDI_SETVIDPNSOURCEADDRESS SetVidPnSourceAddress;
static NTSTATUS SetVidPnSourceAddress(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS a)
{
   UNREFERENCED_PARAMETER(adapter);
   return primary_flip(a, 0);
}

#ifdef GW_SCALED
/* All of the panel, or all of a smaller primary: UNKNOWN in which of the two Windows counts the target. */
static int whole(const RECT *r, const struct allocation *al)
{
   return !r->left && !r->top && ((r->right == (LONG)D.fb.width && r->bottom == (LONG)D.fb.height) || (al && r->right == (LONG)al->surface.width && r->bottom == (LONG)al->surface.height));
}
#endif
/* What the copy does not do: more planes 1, part of the screen 2, immediate 4. Logged once each; the flip goes on as any other. */
static void odd_flip(const DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *a, const DXGK_MULTIPLANE_OVERLAY_PLANE3 *p)
{
   const RECT *r[] = {&p->PlaneAttributes.SrcRect, &p->PlaneAttributes.DstRect, &p->PlaneAttributes.ClipRect}, *part = r[0];
   LONG odd = a->PlaneCount > 1;
   if (p->InputFlags.Enabled) {
      for (UINT i = 0; i < ARRAYSIZE(r) && !(odd & 2); i++)
#ifdef GW_SCALED
         if (!whole(r[i], p->ContextCount ? primary_of(p->ppContextData[0]->hAllocation) : NULL)) {
#else
         if (r[i]->left || r[i]->top || r[i]->right != (LONG)D.fb.width || r[i]->bottom != (LONG)D.fb.height) {
#endif
            odd |= 2;
            part = r[i];
         }
      if (p->InputFlags.FlipImmediate || p->InputFlags.FlipImmediateNoTearing)
         odd |= 4;
   }
   if (odd & ~InterlockedOr(&D.odd_flips, odd))
      note(L_DISPLAY, 23, (uint64_t)odd << 32 | p->InputFlags.Value,
           (uint64_t)(uint16_t)part->left << 48 | (uint64_t)(uint16_t)part->top << 32 | (uint64_t)(uint16_t)part->right << 16 | (uint16_t)part->bottom);
}

/* Every flip comes here once this is registered. Like SetVidPnSourceAddress: no errors. */
static DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 SetVidPnSourceAddressWithMultiPlaneOverlay3;
static NTSTATUS SetVidPnSourceAddressWithMultiPlaneOverlay3(IN_CONST_HANDLE adapter, IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 a)
{
   UNREFERENCED_PARAMETER(adapter);
   a->OutputFlags.Value = 0;
   DXGK_MULTIPLANE_OVERLAY_PLANE3 *p = a->PlaneCount ? a->ppPlanes[0] : NULL;
   if (a->VidPnSourceId || !p)
      return STATUS_SUCCESS;
   p->OutputFlags.Value = 0;
   odd_flip(a, p);
   if (!p->InputFlags.Enabled || !p->ContextCount) {
      /* The image stays for power-on; display_disown() takes it away before a destroyed primary is freed. ID 0 must not hide a pending flip's. */
      note(L_DISPLAY, 15, (uint64_t)a->PlaneCount << 32, p->PresentId);
      if (p->PresentId) {
         dlock();
         D.dp.want.present = p->PresentId;
         D.dp.wanted++;
         dunlock();
      }
      return STATUS_SUCCESS;
   }
   const DXGK_PRIMARYCONTEXTDATA *c = p->ppContextData[0];
   DXGKARG_SETVIDPNSOURCEADDRESS f = {.PrimarySegment=c->SegmentId, .PrimaryAddress=c->SegmentAddress, .hAllocation=c->hAllocation};
   f.Flags.FlipOnNextVSync = p->InputFlags.FlipOnNextVSync;
   return primary_flip(&f, p->PresentId);
}

/* No overlays, but Windows turns the panel off with "plane 0 disabled" sent here, caps or not (NULL: 0xD1, 0.0.35.0).
 * It is an immediate flip: complete on return. CommitVidPn and the visibility make the screen black; the image stays for power-on. */
static DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY SetVidPnSourceAddressWithMultiPlaneOverlay;
static NTSTATUS SetVidPnSourceAddressWithMultiPlaneOverlay(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_DISPLAY, 15, (uint64_t)a->PlaneCount << 32 | a->VidPnSourceId, a->PlaneCount && a->pPlanes[0].Enabled);
   return STATUS_SUCCESS;
}

static DXGKDDI_SETVIDPNSOURCEVISIBILITY SetVidPnSourceVisibility;
static NTSTATUS SetVidPnSourceVisibility(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETVIDPNSOURCEVISIBILITY a)
{
   UNREFERENCED_PARAMETER(adapter);
   note(L_DISPLAY, 9, a->VidPnSourceId, a->Visible);
   if (a->VidPnSourceId)
      return STATUS_INVALID_PARAMETER;
   dp_visible(&D.dp, !!a->Visible);
   return STATUS_SUCCESS;
}

/* The timer has no blanking period: the last 4 % of the time between two ticks plays it. */
static DXGKDDI_GETSCANLINE GetScanLine;
static NTSTATUS GetScanLine(IN_CONST_HANDLE adapter, INOUT_PDXGKARG_GETSCANLINE a)
{
   uint64_t period = 10000000 / DP_HZ, line;
   UNREFERENCED_PARAMETER(adapter);
   if (a->VidPnTargetId)
      return STATUS_INVALID_PARAMETER;
#ifdef GW_REFRESH
   unsigned m = (unsigned)rf_index;
   period = rf_period(m);
   /* D.refresh comes from the precise clock: the coarse one can be behind it. */
   line = ((rf_hw.us() * 10 - (uint64_t)D.refresh) % period * rf_vt[m] / period + D.fb.height) % rf_vt[m];
#else
   line = (KeQueryInterruptTime() - (uint64_t)D.refresh) % period * (D.fb.height + D.fb.height / 24) / period;
#endif
   a->InVerticalBlank = line >= D.fb.height;
   a->ScanLine = a->InVerticalBlank ? 0 : (UINT)line;
   return STATUS_SUCCESS;
}

/* No hardware pointer: MaxPointerWidth 0. */
static DXGKDDI_SETPOINTERPOSITION SetPointerPosition;
static NTSTATUS SetPointerPosition(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETPOINTERPOSITION a)
{
   UNREFERENCED_PARAMETER(adapter);
   return a->Flags.Visible ? STATUS_NOT_SUPPORTED : STATUS_SUCCESS;
}
static DXGKDDI_SETPOINTERSHAPE SetPointerShape;
static NTSTATUS SetPointerShape(IN_CONST_HANDLE adapter, IN_CONST_PDXGKARG_SETPOINTERSHAPE a)
{
   UNREFERENCED_PARAMETER(adapter);
   UNREFERENCED_PARAMETER(a);
   return STATUS_NOT_SUPPORTED;
}

/* ---- handover and stop screen ---- */

static DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP StopAndRelease;
static NTSTATUS StopAndRelease(_In_ PVOID ctx, _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID target, _Out_ PDXGK_DISPLAY_INFORMATION info)
{
   StopDevice(ctx);
   *info = D.post; /* same framebuffer; the display thread left the panel at 60 Hz */
#ifdef GW_FLIP_SWAP
   if (fs_state == FS_ON)
      info->PhysicAddress.QuadPart = fs.address; /* the pipe did not come home: the buffer on the screen, black, same pitch and format */
#ifdef GW_REDIRECT
   if (fs_state == FS_ON)
      info->Pitch = fs.stride;
#endif
#endif
   info->TargetId = target; /* UEFI's is "uninitialized": BasicDisplay would get no target */
   return STATUS_SUCCESS;
}

/* Any IRQL, other processors stopped. */
static DXGKDDI_SYSTEM_DISPLAY_ENABLE SystemDisplayEnable;
static NTSTATUS SystemDisplayEnable(_In_ PVOID ctx, _In_ D3DDDI_VIDEO_PRESENT_TARGET_ID target, _In_ PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS flags,
                                    _Out_ UINT *width, _Out_ UINT *height, _Out_ D3DDDIFORMAT *format)
{
   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(target);
   UNREFERENCED_PARAMETER(flags);
   *width = D.fb.width;
   *height = D.fb.height;
   *format = D3DDDIFMT_X8R8G8B8;
   if (!D.fb.map)
      return STATUS_UNSUCCESSFUL;
   D.dp.running = 0; /* no lock: its owner may be a stopped processor */
   return STATUS_SUCCESS;
}
static DXGKDDI_SYSTEM_DISPLAY_WRITE SystemDisplayWrite;
static VOID SystemDisplayWrite(_In_ PVOID ctx, _In_ PVOID source, _In_ UINT width, _In_ UINT height, _In_ UINT stride, _In_ UINT x, _In_ UINT y)
{
   UNREFERENCED_PARAMETER(ctx);
   if (D.fb.map)
      dp_write(&D.fb, source, width, height, stride, x, y);
#ifdef GW_FLIP_SWAP
   for (UINT i = 0; i < ARRAYSIZE(fs_fb); i++) /* no register here: into every buffer the pipe may show */
      if (fs_fb[i].map)
         dp_write(&fs_fb[i], source, width, height, stride, x, y);
#ifdef GW_REDIRECT
   for (UINT i = 0; i < ARRAYSIZE(rd_buf); i++)
      if (rd_buf[i].base)
         dp_write(&(struct dp_fb){rd_buf[i].map, 1220, 2712, RD_PITCH}, source, width, height, stride, x, y);
#endif
#endif
}

/* ---- surfaces ---- */

static D3DDDIFORMAT d3dddi_format(uint32_t dxgi)
{
   switch (dxgi) {
   case 87: case 91: return D3DDDIFMT_A8R8G8B8;
   case 88: case 93: return D3DDDIFMT_X8R8G8B8;
   case 28: case 29: return D3DDDIFMT_A8B8G8R8;
   case 24: return D3DDDIFMT_A2B10G10R10;
   case 10: return D3DDDIFMT_A16B16G16R16F;
   }
   return D3DDDIFMT_UNKNOWN;
}

/* What Windows itself creates: the shared primary, and copies of it for GDI and for reading back. All linear, 32 bits per pixel; the copies are cached. */
static NTSTATUS standard_surface(DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *a)
{
   struct gw_surface s = {.magic = GW_SURFACE_MAGIC, .flags = GW_CACHED};
   D3DDDIFORMAT f = D3DDDIFMT_A8R8G8B8;
   UINT *pitch = NULL;

   switch (a->StandardAllocationType) {
   case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
      s.flags = GW_PRIMARY; /* never cached: CreateAllocation */
      s.width = a->pCreateSharedPrimarySurfaceData->Width;
      s.height = a->pCreateSharedPrimarySurfaceData->Height;
      f = a->pCreateSharedPrimarySurfaceData->Format;
      break;
   case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
      s.width = a->pCreateShadowSurfaceData->Width;
      s.height = a->pCreateShadowSurfaceData->Height;
      f = a->pCreateShadowSurfaceData->Format;
      pitch = &a->pCreateShadowSurfaceData->Pitch;
      break;
   case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
      s.width = a->pCreateStagingSurfaceData->Width;
      s.height = a->pCreateStagingSurfaceData->Height;
      pitch = &a->pCreateStagingSurfaceData->Pitch;
      break;
   case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
      switch (a->pCreateGdiSurfaceData->Type) {
      case D3DKMDT_GDISURFACE_TEXTURE: case D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE:
      case D3DKMDT_GDISURFACE_STAGING: case D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE: break;
      default: return STATUS_NOT_SUPPORTED; /* lookup table, memory of the caller, other adapters */
      }
      s.width = a->pCreateGdiSurfaceData->Width;
      s.height = a->pCreateGdiSurfaceData->Height;
      f = a->pCreateGdiSurfaceData->Format;
      pitch = &a->pCreateGdiSurfaceData->Pitch;
      break;
   default:
      return STATUS_NOT_SUPPORTED;
   }
   s.format = f == D3DDDIFMT_A8R8G8B8 ? 87 : f == D3DDDIFMT_X8R8G8B8 ? 88 : f == D3DDDIFMT_A8B8G8R8 ? 28 : 0;
   if (s.width > DP_MAX_SIZE)
      return STATUS_INVALID_PARAMETER;
   s.pitch = dp_pitch(s.width);
   s.bytes = ALIGN_UP_BY((uint64_t)s.pitch * ALIGN_UP_BY((uint64_t)s.height, 4), 0x10000); /* the GPU writes whole blocks of 4 rows: gs_valid() of the user-mode driver */
   if (!surface_ok(&s, sizeof(s), &s))
      return STATUS_INVALID_PARAMETER;
   if (pitch)
      *pitch = s.pitch;
   if (a->pAllocationPrivateDriverData) {
      if (a->AllocationPrivateDriverDataSize < sizeof(s))
         return STATUS_BUFFER_TOO_SMALL;
      RtlCopyMemory(a->pAllocationPrivateDriverData, &s, sizeof(s));
   }
   a->AllocationPrivateDriverDataSize = sizeof(s);
   a->ResourcePrivateDriverDataSize = 0;
   return STATUS_SUCCESS;
}

static NTSTATUS describe_surface(DXGKARG_DESCRIBEALLOCATION *a)
{
   const struct gw_surface *s = &((const struct allocation *)a->hAllocation)->surface;
   if (!s->magic)
      return STATUS_INVALID_PARAMETER; /* a plain buffer */
   a->Width = s->width;
   a->Height = s->height;
   a->Format = d3dddi_format(s->format);
   a->MultisampleMethod.NumSamples = 1;
   a->MultisampleMethod.NumQualityLevels = 0;
#ifdef GW_REFRESH
   a->RefreshRate.Numerator = s->flags & GW_PRIMARY ? 452428800 : 0;
   a->RefreshRate.Denominator = s->flags & GW_PRIMARY ? 1370 * rf_vt[rf_index] : 0;
#else
   a->RefreshRate.Numerator = s->flags & GW_PRIMARY ? DP_HZ : 0;
   a->RefreshRate.Denominator = s->flags & GW_PRIMARY ? 1 : 0;
#endif
   a->PrivateDriverFormatAttribute = 0;
   a->Flags.Value = 0;
   a->Rotation = s->rotation ? (D3DDDI_ROTATION)s->rotation : D3DDDI_ROTATION_IDENTITY; /* another one than the desktop has: Windows never shows it, black screen (0.0.115.0) */
   return STATUS_SUCCESS;
}

/* The allocation outlives every handle opened on it: no state of our own per device. Geometry comes from there, never from the caller's copy. */
static HANDLE open_surface(D3DKMT_HANDLE h, uint32_t *kind)
{
   DXGKARGCB_GETHANDLEDATA g = {.hObject = h, .Type = DXGK_HANDLE_ALLOCATION};
   DXGKARGCB_RELEASEHANDLEDATA r = {.Type = DXGK_HANDLE_ALLOCATION};
   const struct allocation *al = A.dxgk.DxgkCbAcquireHandleData(&g, &r.ReleaseHandle); /* DxgkCbGetHandleData gives a WDDM 2 driver NULL */
   *kind = !al ? 2 : !!(al->surface.flags & GW_PRIMARY);
   if (!al)
      return NULL;
   HANDLE surface = al->surface.magic ? (HANDLE)al : NULL;
   A.dxgk.DxgkCbReleaseHandleData(r); /* the open itself keeps the allocation alive */
   return surface;
}

static int rect_ok(const RECT *r, uint32_t w, uint32_t h)
{
   return r->left >= 0 && r->top >= 0 && r->left < r->right && r->top < r->bottom && (uint32_t)r->right <= w && (uint32_t)r->bottom <= h;
}
static int blue_first(uint32_t f) { return f == 87 || f == 88 || (f >= 90 && f <= 93); }
static int copies(uint32_t f) { return blue_first(f) || (f >= 27 && f <= 29); }

/* Same size, 32 bits per pixel, same channel order. Refused with NOT_SUPPORTED: scaling, colour keys, sRGB conversion, rotation, stereo,
 * copy within one surface. Composition does not need them (DESIGN.md section 6). */
static NTSTATUS present(DXGKARG_PRESENT *a)
{
   uint32_t *p = a->pDmaBuffer, space = a->DmaSize / 4, base = 0;
   const DXGK_PRESENTALLOCATIONINFO *from = &a->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX], *to = &a->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX];
   DXGK_PRESENTFLAGS f = a->Flags;

   if (a->pDmaBufferPrivateData && a->DmaBufferPrivateDataSize >= sizeof(uint32_t)) /* not a list of IBs: KERNEL_MADE */
      *(uint32_t *)a->pDmaBufferPrivateData = 0;
   if (f.Flip) { /* the work is in SetVidPnSourceAddress; no buffer at all is normal */
      if (p && space >= 2) {
         *p++ = gg_pkt7(0x10 /* CP_NOP */, 1);
         *p++ = 0;
         a->pDmaBuffer = p;
      }
      return STATUS_SUCCESS;
   }
   int fill = f.ColorFill;
   f.Blt = f.ColorFill = f.RedirectedFlip = 0;
   if (f.Value || !p || (!fill && !a->Flags.Blt))
      return STATUS_NOT_SUPPORTED;
   const struct allocation *d = to->hDeviceSpecificAllocation, *s = fill ? NULL : from->hDeviceSpecificAllocation;
   if (!d || !to->AllocationVirtualAddress || !copies(d->surface.format) || !rect_ok(&a->DstRect, d->surface.width, d->surface.height))
      return STATUS_NOT_SUPPORTED;
   if (fill ? !blue_first(d->surface.format)
            : !s || s == d || !from->AllocationVirtualAddress || !copies(s->surface.format) || !rect_ok(&a->SrcRect, s->surface.width, s->surface.height) ||
              a->SrcRect.right - a->SrcRect.left != a->DstRect.right - a->DstRect.left || a->SrcRect.bottom - a->SrcRect.top != a->DstRect.bottom - a->DstRect.top ||
              blue_first(s->surface.format) != blue_first(d->surface.format))
      return STATUS_NOT_SUPPORTED;

   for (UINT i = 0; i < (a->SubRectCnt ? a->SubRectCnt : 1); i++) {
      const RECT r = a->SubRectCnt ? a->pDstSubRects[i] : a->DstRect;
      if (r.left < a->DstRect.left || r.top < a->DstRect.top || r.right > a->DstRect.right || r.bottom > a->DstRect.bottom || r.left > r.right || r.top > r.bottom)
         return STATUS_INVALID_PARAMETER;
      struct dp_rect c = {.w = r.right - r.left, .h = r.bottom - r.top, .dst_pitch = d->surface.pitch};
      uint32_t size = c.w * c.h;
      if (base + size < base)
         return STATUS_INVALID_PARAMETER;
      if (a->MultipassOffset < base + size) {
         uint32_t done = a->MultipassOffset - base;
         c.dst = to->AllocationVirtualAddress + (uint64_t)r.top * c.dst_pitch + (uint64_t)r.left * 4;
         if (s) {
            c.src_pitch = s->surface.pitch;
            c.src = from->AllocationVirtualAddress + (uint64_t)(r.top - a->DstRect.top + a->SrcRect.top) * c.src_pitch +
                    (uint64_t)(r.left - a->DstRect.left + a->SrcRect.left) * 4;
         }
         int all = dp_blt(&p, &space, &c, a->Color, &done);
         a->MultipassOffset = base + done;
         a->pDmaBuffer = p;
         if (!all)
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
      }
      base += size;
   }
   return STATUS_SUCCESS;
}
