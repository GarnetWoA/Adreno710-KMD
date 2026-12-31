/* Real flip, stage 5 (build word flip-swap). Every picture is copied into the one of two buffers behind the UEFI picture that is not shown, then
 * the pipe is flipped to it. Pitch and format are those of the UEFI picture, so scaling and night light work as before. Windows memory
 * management knows nothing of it. Included by refresh_thread.h. All state below belongs to the holder of the panel gate (rf_enter). Registers
 * are written only with the panel mutex too: while a brightness ramp has it, the picture is drawn into the buffer that is shown.
 * Log: DISPLAY 35 0 armed | 35 1 mode: about to read the pipe | 35 2 result (flip.h, 0 = go) | 35 3 mode: first flip seen on the pipe |
 * 36 SRC0_ADDR<<32|wanted, FLUSH<<32|CURRENT (~0: clocks off): flip lost, copies from now on | 37 flips, late ones: back on the UEFI picture. */
#include "flip_plan.h"
#ifndef FS_WAIT_US
#define FS_WAIT_US 60000000 /* installation and first drawing are over; time to disable a driver that cannot do it */
#endif
enum { FS_OFF, FS_WAIT, FS_ON };
static struct fp fs;
static int fs_state, fs_homed, fs_told, fs_owed; /* pipe on the UEFI picture; loss logged; a VSync waits for the flip */
static unsigned fs_newest; /* buffer with the newest picture, 0: the UEFI one has it too */
static unsigned fs_count, fs_late;
static uint64_t fs_due;

#ifdef GW_REDIRECT
static unsigned fs_directs, fs_waits, fs_early; /* flips without a copy; looks at a picture that was not finished; told before shown */
static unsigned fs_claim, fs_claim_jobs; /* told to Windows, goes to the pipe once finished: index of its buffer, 0 none */
/* 1, 2: the buffers of the copy. 3..5: a primary itself (vidpn.c, rd_buf). */
static unsigned fs_index(unsigned address) {
   for (unsigned j=0;j<ARRAYSIZE(rd_buf);j++) if (rd_buf[j].base && rd_buf[j].pa==address) return j+3;
   return address==fs_at[0] ? 1 : address==fs_at[1] ? 2 : 0;
}
static int fs_uses(uint64_t pa) {
   return (fs_claim && rd_buf[fs_claim-3].pa==pa) || (fs_state==FS_ON && !fs_homed && (fs.address==pa || fs.next==pa));
}
#else
static unsigned fs_index(unsigned address) { return address==fs_at[0] ? 1 : address==fs_at[1] ? 2 : 0; }
#endif
static int fs_own(void) {
   LARGE_INTEGER zero={0};
   return KeWaitForSingleObject(rf_mutex(),Executive,KernelMode,FALSE,&zero)==STATUS_SUCCESS;
}
#ifdef GW_RAM_SCAN
/* Experiment: can the pipe read ordinary RAM? The second buffer moves there. DISPLAY 41: its address, 0 = no memory, the reserved one stays. */
#define FS_RAM (FP_HOME+0x10000u) /* room to start at a multiple of 64 KiB */
static uint8_t *fs_ram;
static uint8_t *fs_ram_map(void) {
   PHYSICAL_ADDRESS lo={0},hi={.QuadPart=0xffffffff},none={0}; /* SRC0_ADDR has 32 bits */
   fs_at[1]=0xb99e0000;
   hw_fb_ram=0;
   fs_ram=MmAllocateContiguousMemorySpecifyCache(FS_RAM,lo,hi,none,MmWriteCombined);
   uint8_t *map=NULL;
   if (fs_ram) {
      uint64_t pa=MmGetPhysicalAddress(fs_ram).QuadPart, at=(pa+0xffff)&~0xffffull;
      map=fs_ram+(at-pa);
      RtlZeroMemory(map,FP_HOME);
      hw_fb_ram=at;
      fs_at[1]=(unsigned)at;
   }
   note(L_DISPLAY,41,hw_fb_ram,0);
   return map;
}
#endif
static void fs_unmap(void) {
   for (unsigned j=0;j<2;j++) {
      uint8_t *map=fs_fb[j].map;
      fs_fb[j].map=NULL; /* first: the stop screen may come in between */
#ifdef GW_RAM_SCAN
      if (j && fs_ram) {
         if (fs_homed) MmFreeContiguousMemorySpecifyCache(fs_ram,FS_RAM,MmWriteCombined); /* else the pipe may still read it: lost until the next boot */
         fs_ram=NULL;
         continue;
      }
#endif
      if (map) MmUnmapIoSpace(map,FP_STRIDE*2712);
   }
}
/* Before the display thread exists. */
static void fs_init(void) {
   fp_init(&fs,&rf_hw);
   fs_state=FS_OFF; fs_homed=1;
   fs_told=fs_owed=0; fs_count=fs_late=fs_to=fs_newest=0;
#ifdef GW_REDIRECT
   fs_directs=fs_waits=fs_early=fs_claim=0;
#endif
#ifdef GW_FLIP_PIPELINE
   fs_reported=D.dp.done;
#endif
   if (!rf_panel.disabled && D.fb.width==1220 && D.fb.height==2712 && D.fb.pitch==FP_STRIDE && D.post.PhysicAddress.QuadPart==FP_BASE) {
      fs_state=FS_WAIT;
      fs_due=rf_hw.us()+FS_WAIT_US;
      for (unsigned j=0;j<2;j++) {
         fs_fb[j]=D.fb;
#ifdef GW_RAM_SCAN
         if (j && (fs_fb[j].map=fs_ram_map())!=NULL) continue;
#endif
         PHYSICAL_ADDRESS p={.QuadPart=fs_at[j]};
         fs_fb[j].map=MmMapIoSpaceEx(p,FP_STRIDE*2712,PAGE_READWRITE | PAGE_WRITECOMBINE);
         if (!fs_fb[j].map) fs_state=FS_OFF;
      }
   }
   note(L_DISPLAY,35,0,fs_state);
}
static void fs_note(unsigned at, unsigned value, unsigned want) { if (value!=want) note(L_DISPLAY,31,at,(uint64_t)want<<32 | value); }
/* Once. The pipe must be as the firmware left it. No log flush here: this thread owes Windows its VSync, and a slow disk right after a boot
 * stopped it long enough for a GPU reset (TDR 0x117, 0.0.74.0). The logger saves the log. */
static void fs_start(void) {
   note(L_DISPLAY,35,1,rf_panel.mode);
   int result=fl_probe_ctl(&rf_hw,fs_note);
   if (!result) result=fl_probe_pipe(&rf_hw,fs_note);
   note(L_DISPLAY,35,2,result);
   fs_state=result ? FS_OFF : FS_ON;
}
/* Lost with the pipe away from home: nobody knows which buffer it reads next. All three get the newest picture, so that what Windows was told is on
 * the screen, and what comes home later is not old. From then on fs_show() draws into all three. No register: the panel gate is enough. */
static void fs_spread(void) {
   if (!fs_newest) return;
#ifdef GW_REDIRECT
   if (fs_newest>2) {
      const struct dp_image own={.width=1220,.height=2712,.pitch=RD_PITCH,.bytes=RD_BYTES};
      dp_blit(&D.fb,rd_buf[fs_newest-3].map,&own);
      for (unsigned j=0;fs.lost && j<2;j++) dp_blit(&fs_fb[j],rd_buf[fs_newest-3].map,&own);
      fs_newest=0;
      return;
   }
#endif
   const struct dp_image newest={.width=1220,.height=2712,.pitch=FP_STRIDE,.bytes=FP_STRIDE*2712};
   dp_blit(&D.fb,fs_fb[fs_newest-1].map,&newest);
   if (fs.lost) dp_blit(&fs_fb[2-fs_newest],fs_fb[fs_newest-1].map,&newest);
   fs_newest=0;
}
/* Both locks. The pipe goes back to the UEFI picture, which gets the newest picture first. 0 = it is not there: nothing may change the panel. After a
 * loss: tried again at every tick until it is there. */
static int fs_home(void) {
#ifdef GW_REDIRECT
   if (fs_claim) { fs_claim=0; dp_damage(&D.dp); } /* the next tick shows it */
#endif
   if (fs_state!=FS_ON || fs_homed) return 1;
   fp_drain(&fs);
   unsigned newest=fs_newest;
   fs_spread();
   if (fs.lost && !fs_told) {
      int on=rf_hw.gates();
      fs_told=1;
      note(L_DISPLAY,36,on ? (uint64_t)rf_hw.read(FL_VIG0+0x14)<<32 | fs.next : fs.next,
           on ? (uint64_t)rf_hw.read(RF_CTL+0x18)<<32 | rf_hw.read(FL_VIG0+0xa4) : ~0ull);
   }
   fs_homed=fp_home(&fs,1);
   if (!fs_homed) {
      if (!fs_told) { fs_told=1; note(L_DISPLAY,36,FP_BASE,~0ull); }
      if (!fs.lost) { fs.lost=1; fs_newest=newest; fs_spread(); }
      if (rf_hw.gates()) {
         unsigned at=rf_hw.read(FL_VIG0+0xa4);
         if (at==FP_BASE || fs_index(at)) fs.address=at;
#ifdef GW_REDIRECT
         fs.stride=fs_index(fs.address)>2 ? RD_PITCH : FP_STRIDE;
#endif
      }
   } else note(L_DISPLAY,37,fs_count,fs_late);
#ifdef GW_REDIRECT
   note(L_DISPLAY,45,fs_directs,(uint64_t)fs_early<<32 | fs_waits);
#endif
   dp_damage(&D.dp);
   return fs_homed;
}
static void fs_leave(void) { rf_lock(); fs_home(); rf_unlock(); }
/* The display thread ends: a second for a late flush. What is on the screen after that goes to the next owner (StopAndRelease). */
static void fs_stop(void) {
   for (unsigned n=0;n<20 && !fs_home();n++) rf_hw.delay(50000);
}
/* A panel tick, given back later while a flip is on its way: Windows hears of a picture only when the pipe shows it, and nothing is copied before. */
static int fs_tick(int tick) {
   if (fs.pending || (fs.lost && !fs_homed)) {
      enum fp_state s=fp_poll(&fs);
      if (s==FP_PENDING) {
         fs_late+=tick && fs_owed;
         fs_owed|=tick;
         rf_panel.wait_us=500;
         return 0;
      }
      if (s==FP_LOST) {
         fs_spread();
         if (fs_own()) {
            fs_home();
            KeReleaseMutex(rf_mutex(),FALSE);
         }
      } else if (!fs_count++) note(L_DISPLAY,35,3,rf_panel.mode);
   }
   tick|=fs_owed;
   fs_owed=0;
   return tick;
}
static int fs_draw(const struct dp_image *want, int own) {
   if (own && fs_state==FS_WAIT && rf_hw.us()>=fs_due) fs_start();
   int flip=own && fs_state==FS_ON;
   fs_to=fs_index(fs.address);
#ifdef GW_REDIRECT
   if (!flip && fs_to>2) { fs_to=0; return 0; } /* a brightness ramp began just now: never draw into a picture of Windows */
#endif
   if (flip) fs_to=fs_to==1 ? 2 : 1;
   int ok=show(want);
   if (ok) fs_newest=fs_to;
   if (flip && ok) {
      fs_homed=0;
      if (!fp_flip(&fs,fs_at[fs_to-1],FP_STRIDE)) {
         fs.lost=1;
         fs_home();
      }
   }
   if (own) KeReleaseMutex(rf_mutex(),FALSE);
   return ok;
}
static int fs_show(const struct dp_image *want) {
   if (fs.lost && !fs_homed) {
      int all=1;
      for (fs_to=0;fs_to<3;fs_to++) all&=show(want);
      fs_to=0;
      return all;
   }
   int own=fs_state!=FS_OFF && !fs.lost && !rf_panel.disabled && !rf_off && fs_own();
   return fs_draw(want,own);
}
#ifdef GW_REDIRECT
static void fs_let_go(uint64_t pa) { rf_lock(); if (fs_uses(pa)) fs_home(); rf_unlock(); }
/* The buffer of a picture that can go to the pipe as it is, 0: copy it. Only the panel gate keeps the answer true (fs_let_go). */
static unsigned fs_direct(uint32_t stamp) {
   ExAcquireFastMutex(&D.pages);
   const struct allocation *al=D.colour.active ? NULL : primary_with(stamp);
   unsigned at=al && al->pa ? fs_index((unsigned)al->pa) : 0;
   ExReleaseFastMutex(&D.pages);
   return at;
}
/* Windows can say that a job of dwm is done before it is (GPU_WDDM.md). Jobs of programs that show nothing do not count. */
static int fs_unfinished(uint32_t end) {
   int busy=0;
   A.ex.os->lock();
   for (uint32_t j=A.ex.head;j!=A.ex.tail && (int32_t)(end-j)>0;j++) {
      const struct ex_entry *e=&A.ex.fifo[j%EX_FIFO];
      busy|=e->kind==EX_RUN && e->slot<HW_SLOTS && A.mmu.processes[e->slot].screen_flags;
   }
   A.ex.os->unlock();
   return busy;
}
#define FS_EARLY_US 1500u
static void fs_put(unsigned at) {
   fs_newest=at;
   fs_homed=0;
   fs_directs++;
   if (!fp_flip(&fs,(unsigned)rd_buf[at-3].pa,RD_PITCH)) {
      fs.lost=1;
      fs_home();
   }
}
/* dwm draws next into the primary of three flips ago. While that one is not on the screen, the newest picture may be told before it is shown, and
 * dwm has a whole refresh for the next one, as with the copy (fs_pipeline). Two primaries in turn, or a flip left out: told when shown. */
static int fs_ring(void) {
   uint32_t a=rd_last[0], b=rd_last[1], c=rd_last[2];
   unsigned next=a && b && c && a!=b && b!=c && a!=c ? fs_direct(c) : 0;
   return next && rd_buf[next-3].pa!=fs.address;
}
/* Under the panel gate, at a tick and once more shortly before the next: the newest picture straight to the pipe. Windows hears of it when the pipe
 * shows it, so nobody draws into what is on the screen. 0 = not a case for this: the copy goes on as always. */
static int fs_latch(int tick) {
   struct dp *d=&D.dp;
   if (fs_state!=FS_ON || fs.lost || fs.pending || fs_owed || rf_panel.disabled || rf_off) return 0;
   dlock();
   struct dp_image i=d->want;
   uint32_t flip=d->wanted;
   int have=d->have, on=d->running && d->visible && d->active, held=d->held, heard=d->done==fs_reported; /* the last picture shown was told */
   dunlock();
   if (fs_claim && on && !held) {
      if (tick) vsync();
      if (fs_unfinished(fs_claim_jobs)) fs_waits++;
      else if (fs_own()) {
         unsigned claim=fs_claim;
         fs_claim=0;
         fs_put(claim);
         KeReleaseMutex(rf_mutex(),FALSE);
      }
      return 1;
   }
   fs_claim=0;
   unsigned at=on && have && !held ? fs_direct(i.stamp) : 0, away=fs_index(fs.address)>2;
   if (!at && !away) return 0;
   unsigned to=at ? (unsigned)rd_buf[at-3].pa : 0;
   if (tick && at && to!=fs.address && heard && fs_ring() && fs_own()) {
      fs_claim_jobs=rd_jobs;
      dlock();
      int same=d->wanted==flip;
      if (same) {
         d->done=flip;
         d->shown=i.address;
         d->present=i.present;
         d->dirty=0;
         d->age=d->black=0;
      }
      dunlock();
      vsync();
      if (same) {
         fs_early++;
         if (fs_unfinished(fs_claim_jobs)) fs_claim=at;
         else fs_put(at);
      }
      KeReleaseMutex(rf_mutex(),FALSE);
      return 1;
   }
   if (at && to!=fs.address && fs_unfinished(rd_jobs)) {
      fs_waits++;
      if (tick) vsync();
      return 1;
   }
   if (!fs_own()) { /* a brightness ramp, a few frames */
      if (tick) vsync();
      return 1;
   }
   if (!at) {
      if (!on) fs_home(); /* before black() */
      KeReleaseMutex(rf_mutex(),FALSE);
      return 0;
   }
   if (tick) vsync(); /* the one before this */
   dlock();
   d->done=flip;
   d->shown=i.address;
   d->present=i.present;
   if (d->wanted==flip) d->dirty=0;
   d->age=d->black=0;
   dunlock();
   if (to!=fs.address) fs_put(at);
   KeReleaseMutex(rf_mutex(),FALSE);
   return 1;
}
#endif
#ifdef GW_FLIP_PIPELINE
/* Experimental: tell one ID before its copy. Keep the snapshot through the callback;
 * the next tick waits for this thread and the pipe. Drain ordinary completions first. */
static int fs_pipeline(void) {
   struct dp *d=&D.dp;
#ifdef GW_REDIRECT
   if (fs_index(fs.address)>2) return 0; /* told early, Windows would draw into the picture on the screen */
#endif
   if (fs_state!=FS_ON || fs.lost || fs.pending || fs_owed || rf_panel.disabled || rf_off || !fs_own()) return 0;
   dlock();
   if (!d->running || !d->interrupts || !d->visible || !d->active || d->held || !d->have || !d->dirty ||
       !d->want.present || d->want.address==d->shown || d->wanted==d->done || d->done!=fs_reported) {
      dunlock();
      KeReleaseMutex(rf_mutex(),FALSE);
      return 0;
   }
   struct dp_image i=d->want;
   i.epoch=d->epoch;
   d->done=d->wanted;
   d->shown=i.address;
   d->present=i.present;
   d->dirty=0;
   dunlock();
   vsync();
   int ok=fs_draw(&i,1);
   dlock();
   if (ok) d->age=d->black=0;
   else { d->failed++; d->dirty=1; }
   dunlock();
   return 1;
}
#endif
