/* VSync interrupt of the panel, build word vsync-irq (ISR.md in collect/gpu/display/2026-12-25-vsync-irq). Included by refresh_thread.h.
 * The interrupt only wakes the display thread. The frame counter stays the only proof of a refresh, and the timer always runs too.
 * One register bit is ours: TOP enable bit 27. The interrupt runs on a lease of at most 8: it masks its own source unless the thread renews.
 * Only the old image, proven by line 332, has none of this: no page, no register, no count, no switch. With any other line, also one that
 * cannot be read, the display block must be quiet at AddDevice or the start is refused. Only line 115 is ever armed.
 * On by default, on line 115 only. HKLM\SOFTWARE\GarnetWddm\Irq, DWORD VsyncIrq: 0 = off, ffffffff = no limit, else that many interrupts. To repeat a number, set 0 for 2 s.
 * A number whose line 51 did not reach the disk has no effect; 0 always has.
 * DISPLAY 50 at AddDevice: reason<<32 | line (0: not readable), register<<32 | its value if refused.
 * DISPLAY 51 the switch changed: VsyncIrq, interrupts so far. On disk before it has any effect.
 * DISPLAY 52 armed: VsyncIrq, lease<<32 | frame counter.
 * DISPLAY 53 off: reason<<32 | 1 if it is not proven quiet, frames<<32 | interrupts since 52. Any reason but 0: timer only until the next driver start.
 * DISPLAY 54 with 53: entries while armed that were not ours<<32 | entries while off, both since the start; armed again after the thread was away<<32 | longest ISR in 0.1 us.
 * DISPLAY 55 with 53: panel line at which the ISR ran, lowest<<32 | highest; register<<32 | value that made reason 1 or 9.
 * DISPLAY 56 entries that were not ours, when there are twice as many as told before: as the first number of 54. */
#define VI_LINE 115u
#define VI_OLD 332u /* the GPU's own, on images without the change */
#define VP_EN (VP_MDP+0x10)
#define VP_STATUS (VP_MDP+0x14)
#define VP_CLEAR (VP_MDP+0x18)
#define VP_PARENT (VP_MDSS+0x10)
#define VP_BIT 0x08000000u /* INTF1 VSYNC */
#define VI_ALWAYS 0xffffffffu
#define VI_LEASE 8u
#define VI_STUCK 0x47570115u /* bugcheck: a line that nobody can silence, 200 ms without a pause. Arguments: reason, interrupts, entries in a row, 0 */
enum { VI_OK, VI_CLOCKS, VI_STORM /* 3 in 4 ms */, VI_UNCLAIMED /* 8 in a row not ours */, VI_MASK /* enable does not go to 0 */, VI_EXTRA /* more than frames */,
   VI_LOST /* 3 frames without one */, VI_BURST /* lease used up too fast */, VI_SYNC /* dxgkrnl refused */, VI_SOURCE /* another source is on, or the parent */,
   VI_ENABLE /* enable does not go to 1 */, VI_UNRESOLVED /* off, but not proven quiet */, VI_MAP };
static const unsigned vi_pages[]={0x137000,0xaf09000,0xaf08000,VP_MDSS,VP_MDP,RF_INTF,RF_DSI};
static struct {
   PUCHAR map[ARRAYSIZE(vi_pages)]; /* AddDevice to RemoveDevice: never taken away from under the ISR */
   KDPC dpc;
   KEVENT event;
   unsigned line, at, value;
   LONG64 ms;                       /* in ticks of qpc() */
   volatile LONG inside, live, fault;
   volatile LONG64 due;             /* us; an interrupt before it does not wake the thread */
   volatile ULONG want;             /* written by the logger only */
   volatile LONG on;                /* our enable may be set, also when dead: from before it is written until it was read back as 0 */
   /* ISR, or the thread with the ISR locked out */
   volatile unsigned count, strays, spurious, lease, ended;
   unsigned run, low, high;
   LONG64 t1, t2, last, first, longest;
   /* holder of the panel gate */
   ULONG stage;
   int armed, dead, again;
   unsigned start, given, frame0, count0, frame1, count1, frame_log, count_log;
   unsigned told; ULONG asked;      /* logger */
} vi;

static volatile ULONG *vi_ptr(unsigned a) {
   unsigned j=0;
   while (vi_pages[j]!=(a&~4095u)) j++;
   return (volatile ULONG *)(vi.map[j]+(a&4095));
}
static unsigned vi_rd(unsigned a) { return READ_REGISTER_ULONG(vi_ptr(a)); }
static void vi_wr(unsigned a,unsigned v) { WRITE_REGISTER_ULONG(vi_ptr(a),v); }
/* As rf_gates(), but it never maps, so the ISR can use it, and with the bus clock GCC DISP_HF_AXI (its bit 31 may come and go). */
static int vi_gates(void) {
   static const unsigned a[]={0x137004,0xaf09000,0xaf08094,0xaf08008,0xaf08024,0xaf08028,0xaf08004,0xaf0802c,0x13700c};
   for (unsigned j=0;j<ARRAYSIZE(a);j++) {
      unsigned v=vi_rd(a[j]);
      if (j==8 ? v==~0u || !(v&1) : (v&0x80000001u)!=(j==1 ? 0x80000000u : 1u)) { vi.at=a[j]; vi.value=v; return 0; }
   }
   return 1;
}
/* 0: clocks on, and nothing on this line is enabled or waiting. Reads only. */
static unsigned vi_sources(void) {
   static const unsigned a[][2]={{VP_EN,~0u},{VP_MDP+8,~0u},{VP_MDP+0x1c,~0u},{RF_INTF+0x1c0,~0u},{RF_INTF+0x800,~0u},{RF_DSI+0x110,0x02220202},{VP_PARENT,~0u}};
   if (!vi_gates()) return VI_CLOCKS;
   for (unsigned j=0;j<ARRAYSIZE(a);j++) {
      unsigned v=vi_rd(a[j][0]);
      if (v&a[j][1]) { vi.at=a[j][0]; vi.value=v; return VI_SOURCE; }
   }
   return VI_OK;
}

/* ---- device level: no call into dxgkrnl, no mapping, no lock ---- */
/* Clocks on. ISR or thread. Mask, then clear: the other way round a VSync in between stays. */
static int vi_quiet(void) {
   vi_wr(VP_EN,0);
   int quiet=!vi_rd(VP_EN);
   vi_wr(VP_CLEAR,VP_BIT);
   KeMemoryBarrier();
   if (quiet) vi.on=0; /* last: with it 0 and not armed, vi_off() does not wait for this ISR */
   return quiet;
}
static void vi_mask(void) {
   if (!vi_quiet()) vi.fault=VI_MASK;
   vi.ended=vi_rd(RF_INTF+0xac);
   vi.live=0;
}
static BOOLEAN vi_isr(void) {
   if (vi.line==VI_OLD) return FALSE;
   LONG64 t=(LONG64)qpc();
   int mine=0;
   InterlockedIncrement(&vi.inside);
   KeMemoryBarrier(); /* inside before live: vi_off() looks the other way round */
   /* A pause of 0.1 ms ends the run. A line that stays up comes back after one pass of this ISR, about 20 register accesses, 20 us at worst
    * (ISR.md 10.6). Anything slower leaves the processor time to work. */
   if (t-vi.last>vi.ms/10) vi.run=0;
   if (vi.live && !vi_gates()) { vi.fault=VI_CLOCKS; vi.live=0; }
   if (vi.live) {
      mine=(vi_rd(VP_EN)&vi_rd(VP_STATUS)&VP_BIT)!=0;
      if (mine) {
         vi_wr(VP_CLEAR,VP_BIT);
         (void)vi_rd(VP_STATUS);
         unsigned line=vi_rd(RF_INTF+0xb0);
         if (line<vi.low) vi.low=line;
         if (line>vi.high) vi.high=line;
         vi.count++;
         if (t-vi.t2<4*vi.ms) vi.fault=VI_STORM; /* at 120 Hz three take 16.7 ms */
         vi.t2=vi.t1; vi.t1=t;
         if (!--vi.lease || vi.fault) vi_mask();
         if (vi.stage==VI_ALWAYS) KeInsertQueueDpc(&vi.dpc,NULL,NULL); /* else nobody waits for the event */
         LONG64 took=(LONG64)qpc()-t;
         if (took>vi.longest) vi.longest=took;
      } else {
         vi.spurious++;
         if (vi.run+1>=VI_LEASE) { vi.fault=VI_UNCLAIMED; vi_mask(); } /* if it was ours, the line falls */
      }
   } else vi.strays++; /* no register, also with on left set: vi_off() has returned, and the clocks may be going */
   if (mine) vi.run=0;
   else {
      if (!vi.run++) vi.first=t;
      vi.last=t;
      /* Nothing of ours is left to mask, and this processor never gets out again: say why instead of a silent hang (approved by the user). */
      if (t-vi.first>200*vi.ms) KeBugCheckEx(VI_STUCK,vi.fault,vi.count,vi.run,0);
   }
   InterlockedDecrement(&vi.inside);
   return (BOOLEAN)mine;
}
static KDEFERRED_ROUTINE vi_dpc;
static VOID vi_dpc(PKDPC dpc,PVOID ctx,PVOID a,PVOID b) {
   UNREFERENCED_PARAMETER(dpc); UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b);
   if ((LONG64)rf_hw.us()>=vi.due) KeSetEvent(&vi.event,IO_NO_INCREMENT,FALSE);
}

/* ---- the panel gate is held ---- */
static unsigned vi_rest(void) { /* the next lease */
   unsigned done=vi.count-vi.start;
   if (vi.stage==VI_ALWAYS) return VI_LEASE;
   return done>=vi.stage ? 0 : min(VI_LEASE,vi.stage-done);
}
/* Needs no call that can fail. Quiet, then live: the other way round a last interrupt would find nobody to acknowledge it.
 * After it no ISR touches a register: clocks, rate and power may change. If on is left (clocks lost while armed), the thread
 * comes back here at its next good look, also when dead: a line that rises before that has 200 ms. */
static void vi_off(int tell) {
   unsigned frames=0;
   int quiet=0;
   if (!vi.armed && !vi.on && (vi.dead || !vi.fault)) return;
   if (vi.armed || vi.on) {
      if (vi_gates()) {
         quiet=vi_quiet();
         unsigned j=0;
         while (j<4 && vi_rd(VP_PARENT)) j++;
         quiet&=j<4;
         frames=vi_rd(RF_INTF+0xac)-vi.frame_log;
      } else if (!vi.fault) vi.fault=VI_CLOCKS;
      vi.live=0;
      KeMemoryBarrier();
      for (uint64_t end=rf_hw.us()+1000000; vi.inside && rf_hw.us()<end;) rf_hw.delay(10);
      quiet&=!vi.inside;
      vi.armed=0;
      if (!quiet && !vi.fault) vi.fault=VI_UNRESOLVED;
   } else quiet=1; /* never enabled */
   if (vi.dead) return; /* told before */
   vi.dead=vi.fault!=VI_OK;
   if (!tell && !vi.dead) return;
   note(L_DISPLAY,53,(uint64_t)vi.fault<<32 | !quiet,(uint64_t)frames<<32 | (vi.count-vi.count_log));
   note(L_DISPLAY,54,(uint64_t)vi.spurious<<32 | vi.strays,(uint64_t)vi.again<<32 | (unsigned)(vi.longest*10000/vi.ms));
   note(L_DISPLAY,55,(uint64_t)vi.low<<32 | vi.high,(uint64_t)vi.at<<32 | vi.value);
}
/* These two run with the ISR locked out (DxgkCbSynchronizeExecution). */
static KSYNCHRONIZE_ROUTINE vi_arm;
static BOOLEAN vi_arm(PVOID unused) {
   UNREFERENCED_PARAMETER(unused);
   vi.fault=vi_sources();
   if (vi.fault) return TRUE;
   vi_wr(VP_CLEAR,VP_BIT);
   vi.frame0=vi.frame1=vi_rd(RF_INTF+0xac);
   vi.count0=vi.count1=vi.count;
   if (!vi.again) { vi.frame_log=vi.frame0; vi.count_log=vi.count; }
   vi.t1=vi.t2=(LONG64)qpc()-200*vi.ms;
   vi.given=vi.lease=vi_rest();
   vi.armed=1;
   vi.live=1;
   vi.on=1;
   KeMemoryBarrier();
   vi_wr(VP_EN,VP_BIT);
   if (vi_rd(VP_EN)!=VP_BIT) vi.fault=VI_ENABLE;
   return TRUE;
}
static KSYNCHRONIZE_ROUTINE vi_renew;
static BOOLEAN vi_renew(PVOID unused) {
   UNREFERENCED_PARAMETER(unused);
   if (!vi.fault && !vi_gates()) vi.fault=VI_CLOCKS;
   if (vi.fault) return TRUE;
   unsigned f=vi.live ? vi_rd(RF_INTF+0xac) : vi.ended;
   if ((int)(vi.count-vi.count0-(f-vi.frame0))>1) vi.fault=VI_EXTRA;
   else if (vi.count!=vi.count1) {
      if (!vi.live && f-vi.frame1+1<vi.given) vi.fault=VI_BURST;
      vi.count1=vi.count;
      vi.frame1=f;
   } else if (f-vi.frame1>2) vi.fault=VI_LOST; /* in a row: one that Windows held back for a frame is no reason to stop */
   if (!vi.fault && vi.live) vi.given=vi.lease=vi_rest();
   return TRUE;
}
static int vi_sync(PKSYNCHRONIZE_ROUTINE f) {
   BOOLEAN ran=FALSE;
   NTSTATUS s=A.dxgk.DxgkCbSynchronizeExecution(A.dxgk.DeviceHandle,f,NULL,0,&ran);
   if ((!NT_SUCCESS(s) || !ran) && !vi.fault) vi.fault=VI_SYNC;
   if (vi.fault) vi_off(1);
   return !vi.dead;
}
/* After a new frame was seen: clocks on, panel healthy. */
static void vi_tick(void) {
   ULONG want=vi.want;
   if (want!=vi.stage) {
      vi_off(1);
      vi.stage=want;
      vi.start=vi.count;
   }
   if (vi.dead) vi_off(0);
   if (vi.line!=VI_LINE || vi.dead) return;
   int fresh=!vi.armed;
   if (fresh) {
      if (!vi_rest()) return;
      vi.again=0; vi.low=~0u; vi.high=0; vi.longest=0;
   } else {
      if (!vi_sync(vi_renew) || vi.live) return;
      /* The lease is used up. Never renewed in place: prove it quiet, then arm with all checks. */
      int done=!vi_rest();
      vi_off(done);
      if (vi.dead || done) return;
      vi.again++;
   }
   if (vi_sync(vi_arm) && fresh) note(L_DISPLAY,52,vi.stage,(uint64_t)vi.given<<32 | vi.frame0);
}
/* The timer as always. Without a limit also the interrupt, but only from due on: before the edge there is nothing to see, and one look
 * more could send a picture to the pipe in the middle of a frame. */
static void vi_wait(PEX_TIMER timer,uint64_t delay,uint64_t due) {
   if (!vi.live || vi.stage!=VI_ALWAYS) {
      ExSetTimer(timer,-(LONGLONG)delay*10,0,NULL);
      KeWaitForSingleObject(timer,Executive,KernelMode,FALSE,NULL);
      return;
   }
   PVOID o[]={timer,&vi.event};
   uint64_t end=rf_hw.us()+delay, now;
   KeClearEvent(&vi.event);
   InterlockedExchange64(&vi.due,(LONG64)due);
   do { /* again if woken early: by a DPC of the wait before, or a timer that had fired when it was set again */
      now=rf_hw.us();
      ExSetTimer(timer,now<end ? -(LONGLONG)(end-now)*10 : -1,0,NULL);
      if (KeWaitForMultipleObjects(2,o,WaitAny,Executive,KernelMode,FALSE,NULL,NULL)==STATUS_WAIT_1 && rf_hw.us()>=due) break;
   } while (rf_hw.us()+200<end);
   InterlockedExchange64(&vi.due,MAXLONG64);
}

/* ---- AddDevice, RemoveDevice, logger: PASSIVE ---- */
static unsigned vi_find_line(PDEVICE_OBJECT pdo) { /* the interrupt that the image gives us, 0: not readable */
   union { CM_RESOURCE_LIST list; UCHAR room[1024]; } r;
   ULONG got=0;
   if (!NT_SUCCESS(IoGetDeviceProperty(pdo,DevicePropertyBootConfiguration,sizeof(r),&r,&got)) || got<sizeof(r.list) || !r.list.Count) return 0;
   const CM_PARTIAL_RESOURCE_LIST *p=&r.list.List[0].PartialResourceList;
   for (ULONG j=0;j<p->Count && (const UCHAR *)&p->PartialDescriptors[j+1]<=r.room+got;j++)
      if (p->PartialDescriptors[j].Type==CmResourceTypeInterrupt) return p->PartialDescriptors[j].u.Interrupt.Vector;
   return 0;
}
/* After dxgkrnl has disconnected the interrupt. */
static void vi_remove(void) {
   KeFlushQueuedDpcs();
   for (unsigned j=0;j<ARRAYSIZE(vi_pages);j++) {
      if (vi.map[j]) MmUnmapIoSpace(vi.map[j],4096);
      vi.map[j]=NULL;
   }
}
/* Before dxgkrnl connects the line. An error keeps it unconnected. */
static NTSTATUS vi_add(PDEVICE_OBJECT pdo) {
   LARGE_INTEGER hz;
   unsigned bad=VI_OK;
   KeQueryPerformanceCounter(&hz);
   vi.ms=hz.QuadPart/1000;
   vi.due=MAXLONG64;
   vi.told=vi.at=vi.value=0;
   KeInitializeDpc(&vi.dpc,vi_dpc,NULL);
   KeInitializeEvent(&vi.event,SynchronizationEvent,FALSE);
   vi.line=vi_find_line(pdo);
   if (vi.line!=VI_OLD) {
      for (unsigned j=0;j<ARRAYSIZE(vi_pages);j++) {
         PHYSICAL_ADDRESS p={.QuadPart=vi_pages[j]};
         vi.map[j]=MmMapIoSpaceEx(p,4096,PAGE_NOCACHE | (vi_pages[j]==VP_MDP ? PAGE_READWRITE : PAGE_READONLY));
         if (!vi.map[j]) bad=VI_MAP;
      }
      if (!bad) bad=vi_sources();
   }
   note(L_DISPLAY,50,(uint64_t)bad<<32 | vi.line,(uint64_t)vi.at<<32 | vi.value);
   if (!bad) return STATUS_SUCCESS;
   save_journal();
   vi_remove();
   return STATUS_DEVICE_CONFIGURATION_ERROR;
}
static void vi_poll(void) { /* once per second */
   if (vi.line==VI_OLD) return;
   ULONG want=VI_ALWAYS; /* no key or no value: on */
   NTSTATUS s=RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE,L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm\\Irq",
      (RTL_QUERY_REGISTRY_TABLE[]){
         {.Flags=RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_TYPECHECK,
          .Name=L"VsyncIrq",.EntryContext=&want,.DefaultType=REG_DWORD<<RTL_QUERY_REGISTRY_TYPECHECK_SHIFT}, {0}
      },NULL,NULL);
   if (!NT_SUCCESS(s) && s!=STATUS_OBJECT_NAME_NOT_FOUND) want=0; /* wrong type, or not readable */
   unsigned strays=vi.strays, spurious=vi.spurious;
   if (strays+spurious>2*vi.told) {
      vi.told=strays+spurious;
      note(L_DISPLAY,56,(uint64_t)spurious<<32 | strays,0);
   }
   if (want==vi.asked) return;
   vi.asked=want; /* once: a refused number is not tried again every second */
   int kept=note_kept(L_DISPLAY,51,want,vi.count);
   journal.n=0; /* write it here, even if another thread has just saved this line */
   kept&=write_journal(); /* if the next step hangs, the last line on disk names it */
   if (kept || !want) vi.want=want;
}
