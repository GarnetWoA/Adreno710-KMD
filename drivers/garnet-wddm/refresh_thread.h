/* Included after vsync(). Commit and copy run under the same passive gate. */
static int rf_enter(void) {
   /* By time, not by count: a 1 ms sleep can last a clock tick. */
   for (uint64_t end=rf_hw.us()+16667;;) {
      if (!InterlockedCompareExchange(&rf_busy,1,0)) return 1;
      if (rf_hw.us()>=end) return 0;
      rf_hw.delay(1000);
   }
}
static void rf_leave(void) { InterlockedExchange(&rf_busy,0); }
#ifdef GW_BRIGHTNESS
static PKMUTEX rf_mutex(void);
#else
static PKMUTEX rf_mutex(void) { static KMUTEX mutex; return &mutex; }
#endif
static void rf_lock(void) {
   KeWaitForSingleObject(rf_mutex(),Executive,KernelMode,FALSE,NULL);
   while (!rf_enter()) {}
}
/* The display thread must keep ticking while a brightness ramp owns the panel. */
static int rf_try(void) {
   LARGE_INTEGER zero={0};
   if (KeWaitForSingleObject(rf_mutex(),Executive,KernelMode,FALSE,&zero)!=STATUS_SUCCESS) return 0;
   if (rf_enter()) {
#ifdef GW_FLIP_TRIAL
      if (!ft_lost) return 1;
      rf_leave();
#else
      return 1;
#endif
   }
   KeReleaseMutex(rf_mutex(),FALSE);
   return 0;
}
#ifdef GW_FLIP_TRIAL
static void rf_request(void);
static int ft_request; /* consumed by the lock owner that detected loss */
#endif
static void rf_unlock(void) {
#ifdef GW_FLIP_TRIAL
   int notify=ft_request;
   ft_request=0;
#endif
   rf_leave();
   KeReleaseMutex(rf_mutex(),FALSE);
#ifdef GW_FLIP_TRIAL
   if (notify) rf_request();
#endif
}
#ifdef GW_VSYNC_IRQ
#include "vsync_irq.h"
#endif
static int rf_once;
#ifdef GW_FLIP_SWAP
static unsigned rf_off;
#include "flip_swap.h"
#endif
#ifdef GW_FLIP_PROBE
static int fl_committed;
#endif
enum { RF_WAIT_US=30000000, RF_HOLD_US=15000000 }; /* the wait: installation and first drawing are over */
static const unsigned rf_steps[]={0,3,4,590,5120,6};
static unsigned rf_step, rf_off, rf_first_edge;
static uint64_t rf_since, rf_begin;
static unsigned rf_slot(unsigned slot) { return slot && rf_case==7120 ? 2 : slot; }
static int rf_publish(void) {
   int request=rf_panel.disabled && rf_count>1; /* dead too: the software tick is 60 Hz */
   unsigned m=rf_panel.dead ? 0 : rf_panel.mode; /* dead: the software tick is 60 Hz */
   if (rf_panel.disabled) InterlockedExchange(&rf_count,1);
   InterlockedExchange(&rf_index,(LONG)m);
   D.dp.hz=60+30*m;
   return request;
}
/* Display start. A panel that is not in the expected state keeps the fixed 60 Hz driver: the screen is already ours. */
static void rf_start(void) {
   rf_lock();
#ifdef GW_FLIP_TRIAL
   ft_lost=0;
#endif
   int ok=D.fb.width==1220 && D.fb.height==2712 && rf_init(&rf_panel,&rf_hw);
   if (!ok) {
      rf_panel=(struct rf){.io=&rf_hw,.disabled=1};
      rf_unmap();
   }
   rf_once=0;
   rf_step=rf_off=0;
#ifdef GW_FLIP_PROBE
   fl_committed=0;
#endif
   rf_since=0;
   rf_count=ok ? (rf_case==0 ? 3 : rf_case==790 || rf_case==7120 ? 2 : 1) : 1;
   rf_index=0;
   D.dp.hz=60;
   rf_unlock();
   note(L_DISPLAY,20,ok,0);
}
static void rf_request(void) {
#ifdef GW_REFRESH_TEST
   FAKE_CHECK(!rf_busy && !panel_locked);
   recommits++;
#else
   note(L_DISPLAY,22,(unsigned)rf_notify(),0);
#endif
}
/* One private experiment on the first powered commit. Never advertise its transient rate. */
static int rf_trial(unsigned test) {
   if (test==3) {
      if (rf_gamma(&rf_panel,0) && rf_gamma(&rf_panel,0)) return 1;
      rf_panel.disabled=1;
      if (!rf_active(&rf_panel) || !rf_cleanup(&rf_panel)) rf_panel.dead=1;
      return 0;
   }
   if (test==4) {
      int ok=rf_latch(&rf_panel,0,(5504-8)*557+1,1,0);
      if (!rf_latch(&rf_panel,0,rf_panel.fetch,1,0)) rf_panel.dead=1;
      if (!ok || rf_panel.dead) rf_panel.disabled=1;
      return !rf_panel.disabled;
   }
   if (test==6) {
      if (!rf_gamma(&rf_panel,1)) { rf_recover(&rf_panel); return 0; }
      rf_latch(&rf_panel,1,(3669-8)*557+1,0,1);
      rf_panel.mean_us=0; /* only the recovery measurement counts */
      rf_recover(&rf_panel);
      return !rf_panel.dead && rf_panel.injected && !rf_panel.mode && rf_panel.mean_us>=16166 && rf_panel.mean_us<=17166;
   }
   if (test==590 || test==5120)
      return rf_set(&rf_panel,test==590 ? 1 : 2) && rf_set(&rf_panel,0);
   return 1;
}
static void rf_result(int passed) {
   note(L_DISPLAY,15,rf_steps[rf_step],passed);
   rf_step=passed && rf_step+1<ARRAYSIZE(rf_steps) ? rf_step+1 : 0;
}
static unsigned rf_hold_mean(void) {
   unsigned frames=rf_panel.edge-rf_first_edge;
   unsigned mean=frames ? (unsigned)((rf_panel.last-rf_since)/frames) : rf_panel.mean_us;
   note(L_DISPLAY,18,rf_steps[rf_step],mean);
   rf_since=0;
   return mean;
}
static void rf_end(int complete) {
   unsigned mean=rf_hold_mean();
   unsigned expected=rf_period(rf_panel.mode)/10;
   int ok=rf_set(&rf_panel,0);
   rf_result(complete && ok && mean+500>=expected && mean<=expected+500);
}
#ifdef GW_FLIP_TRIAL
static int ft_return(void);
#endif
static void rf_cancel(void) {
   if (rf_since) rf_end(0);
   if (rf_step==1) rf_once=0; /* panel off during the wait: start over at the next powered commit */
   rf_step=0;
}
/* Both locks held for one transition only. The next frame runs normally. */
static void rf_advance(void) {
   unsigned test=rf_steps[rf_step];
   if (rf_since) {
      rf_end(1);
   } else {
      note(L_DISPLAY,16,test,0);
#ifndef GW_FLIP_TRIAL
      save_journal();
#endif
      if (test==590 || test==5120) {
         if (rf_set(&rf_panel,test==590 ? 1 : 2)) {
            rf_since=rf_panel.last;
            rf_first_edge=rf_panel.edge;
            note(L_DISPLAY,17,test,rf_panel.mean_us);
         } else rf_result(0);
      } else rf_result(rf_trial(test));
   }
   rf_publish();
}
static void rf_power(ULONG uid,int on) {
   unsigned bit=uid==DISPLAY_ADAPTER_HW_ID ? 1 : 2;
   rf_lock();
   if (on) rf_off&=~bit;
   else {
#ifdef GW_VSYNC_IRQ
      vi_off(1); /* first: the clocks may go after this */
#endif
#ifdef GW_FLIP_TRIAL
      ft_return();
#endif
#ifdef GW_FLIP_SWAP
      int home=fs_home();
#else
      const int home=1;
#endif
      rf_off|=bit;
      rf_cancel();
      if (home && D.dp.running && !rf_panel.dead && rf_panel.mode) rf_set(&rf_panel,0);
      rf_publish();
   }
   rf_unlock();
}
/* A commit of 60 Hz never fails: Windows must be able to fall back and to power off. */
static int rf_commit(unsigned m,int on) {
   rf_lock();
#ifdef GW_VSYNC_IRQ
   if (m!=rf_panel.mode) vi_off(1); /* the thread arms again at the new rate */
#endif
#ifdef GW_FLIP_TRIAL
   if (!on || m!=rf_panel.mode) ft_return();
#endif
#ifdef GW_FLIP_SWAP
   /* A rate change needs FLUSH = 0, and a failed one must leave a screen that needs no register. Not home: the panel keeps its rate. */
   if (!fs_home() && m!=rf_panel.mode) { rf_unlock(); return !m; }
#endif
   if (!on) rf_cancel();
   if (on && !rf_off && D.dp.running && !rf_panel.disabled && !rf_once) {
      rf_once=1;
      if (rf_case==1) { rf_step=1; rf_begin=rf_hw.us()+RF_WAIT_US; }
      else if (rf_case!=0) {
         int passed=rf_trial(rf_case);
         note(L_DISPLAY,15,rf_case,passed);
      }
   }
   if (on && !m && rf_since) {
      note(L_DISPLAY,19,rf_steps[rf_step],rf_panel.mode);
      rf_unlock();
      return 1;
   }
   int ok=D.dp.running && !rf_off && !rf_panel.dead && rf_set(&rf_panel,m);
   int request=rf_publish();
#ifdef GW_FLIP_PROBE
   fl_committed=on && ok;
#endif
   if (rf_panel.disabled) note(L_DISPLAY,21,rf_panel.dead,rf_panel.mode);
   rf_unlock();
   if (request) rf_request();
   return ok || !m;
}
#ifdef GW_FLIP_PROBE
#ifndef GW_FLIP_PROBE_US
#define GW_FLIP_PROBE_US 60000000 /* installation and first drawing are over */
#endif
static uint64_t fl_due;
static int fl_step; /* 0 wait, 1 CTL0, 2 VIG0, 3 over */
static void fl_note(unsigned at, unsigned value, unsigned want) { note(L_DISPLAY,31,at,(uint64_t)want<<32 | value); }
#ifdef GW_FLIP_TRIAL
#include "flip_trial.h"
#else
/* Both locks held, panel on. Once per driver start. The log is on disk before each page is touched: the last line names it. */
static void fl_advance(void) {
   note(L_DISPLAY,30,++fl_step,rf_panel.mode);
   save_journal();
   int result=fl_step==1 ? fl_probe_ctl(&rf_hw,fl_note) : fl_probe_pipe(&rf_hw,fl_note);
   note(L_DISPLAY,32,fl_step,result);
   if (result || fl_step==2) {
      fl_step=3;
      save_journal();
   }
}
#endif
#endif
#ifdef GW_WHY
/* Build words "why" and "vsync-irq", counts only. D.stats.why: refreshes no look saw (before the flip logic may hold a tick back): 1 the look before was over after its deadline and skipped one,
 * 2 woken over 4 ms late, 3 over 1 ms, 4 neither. Minus the sum of lost[]: ticks held back. 5 to 10 looks by lateness: under 0.1, 0.5, 1.5, 4, 8.3 ms, more.
 * 11 deadlines skipped, 12 of them with under 0.5 ms to go, 13 their cost in us, 14 early looks asked for, 15 polls asked for. */
static unsigned wy_edge, wy_known, wy_skip;
static uint64_t wy_late;
static void wy_look(int tick) {
   uint64_t gap=tick>0 && wy_known ? rf_panel.edge-wy_edge-1 : 0;
   dlock();
   if (gap) D.stats.why[wy_skip ? 1 : wy_late>4000 ? 2 : wy_late>1000 ? 3 : 4]+=gap;
   dunlock();
   if (tick>0) { wy_edge=rf_panel.edge; wy_known=1; }
   if (tick<0) wy_known=0;
}
static void wy_plan(uint64_t cost,uint64_t wait,uint64_t delay,uint64_t full) {
   wy_skip=cost>=wait;
   dlock();
   if (wy_skip) { D.stats.why[11]++; D.stats.why[12]+=wait<500; D.stats.why[13]+=cost; }
   if (delay<full) D.stats.why[delay==500 ? 15 : 14]++;
   dunlock();
}
static void wy_woke(uint64_t armed,uint64_t delay) {
   uint64_t t=rf_hw.us()-armed;
   wy_late=t>delay ? t-delay : 0;
   dlock();
   D.stats.why[wy_late<100 ? 5 : wy_late<500 ? 6 : wy_late<1500 ? 7 : wy_late<4000 ? 8 : wy_late<8333 ? 9 : 10]++;
   dunlock();
}
#endif
static void rf_loop(PEX_TIMER timer) {
   /* With 7 of 8 cores busy a thread of normal priority missed 195 refreshes in half a minute, this one 2 (0.0.97.0, 2026-12-28-loads). show() lowers it for a copy with the CPU. */
   KeSetPriorityThread(KeGetCurrentThread(),LOW_REALTIME_PRIORITY);
#ifdef GW_WHY
   wy_known=wy_skip=0;
#endif
#ifdef GW_FLIP_PROBE
   fl_step=0;
   fl_due=rf_hw.us()+GW_FLIP_PROBE_US;
#endif
   uint64_t next=0, copied=0; /* software tick, last tick's work: us */
   unsigned seen=0;
   int known=0, busy=0;
   while (D.dp.running) {
      int request=0, lost=0, advance=0;
      uint64_t delay=1000, asked=rf_hw.us();
#ifdef GW_VSYNC_IRQ
      uint64_t due=MAXLONG64; /* from when on an interrupt may end the wait: only after a good look at the panel */
#endif
      if (rf_enter()) {
         busy|=rf_hw.us()-asked>=1000;
         if (!D.dp.running) { rf_leave(); break; }
         if (rf_panel.disabled || rf_off) {
            known=0;
#ifdef GW_VSYNC_IRQ
            vi_off(1);
#endif
#ifdef GW_WHY
            wy_known=0;
#endif
            /* Also when dead: without VSync no flip completes and Windows stops. */
            uint64_t T=rf_period(0)/10;
            InterlockedExchange64(&D.refresh,(LONG64)(rf_panel.io->us()*10));
#ifdef GW_FLIP_SWAP
            fs_tick(0); /* home is still tried */
#endif
            vsync(); dp_tick(&D.dp);
            uint64_t now=rf_panel.io->us();
            if (!next) next=now;
            next+=T;
            if (next<=now) next+=((now-next)/T+1)*T;
            delay=next-now;
         } else {
            uint64_t start=rf_panel.io->us();
            int tick=rf_sample(&rf_panel);
#ifdef GW_WHY
            wy_look(tick);
#endif
#ifdef GW_VSYNC_IRQ
            if (tick<0) vi_off(1);
            else if (tick) vi_tick();
#endif
            if (tick<0) {
               lost=1;
            } else {
               unsigned m=rf_panel.mode;
               uint64_t age=((rf_panel.line+rf_vt[m]-2728)%rf_vt[m])*1000000ull/33024;
               InterlockedExchange64(&D.refresh,(LONG64)(start*10-age));
#ifdef GW_FLIP_SWAP
               tick=fs_tick(tick);
#endif
               if (tick) {
                  dlock();
                  if (known) D.stats.lost[busy ? 0 : copied>6000 ? 1 : 2]+=rf_panel.edge-seen-1;
                  dunlock();
                  seen=rf_panel.edge; known=1; busy=0;
               }
#ifdef GW_REDIRECT
               if (!fs_latch(tick) && tick && !fs_pipeline()) { vsync(); dp_tick(&D.dp); }
#elif defined(GW_FLIP_PIPELINE)
               if (tick && !fs_pipeline()) { vsync(); dp_tick(&D.dp); }
#else
               if (tick) { vsync(); dp_tick(&D.dp); }
#endif
               uint64_t cost=rf_panel.io->us()-start, T=rf_period(m)/10, wait=rf_panel.wait_us;
               if (tick) copied=cost;
               delay=cost<wait ? wait-cost : T-(cost-wait)%T; /* a missed blank is skipped */
#ifdef GW_VSYNC_IRQ
               due=fs_owed ? 0 : start+wait; /* a tick that waits for the pipe, or the next edge */
#endif
#ifdef GW_REDIRECT
               if (fs_index(fs.address)>2 && !fs.pending && delay>FS_EARLY_US+500) delay-=FS_EARLY_US;
               if (fs_claim && delay>500) delay=500;
#endif
#ifdef GW_WHY
               wy_plan(cost,wait,delay,cost<wait ? wait-cost : T-(cost-wait)%T);
#endif
               advance=rf_step && (rf_since ? start-rf_since>=RF_HOLD_US : start>=rf_begin);
#ifdef GW_FLIP_PROBE
               advance|=!rf_step && fl_committed && fl_step<3 && start>=fl_due;
#endif
            }
         }
         rf_leave();
      } else { /* a rate change owns the gate, maybe for seconds: VSync goes on with the last completed flip */
         busy|=rf_hw.us()-asked>=1000;
         vsync();
      }
#ifdef GW_FLIP_TRIAL
      if (ft_due && rf_hw.us()>=ft_due) ft_end(1);
      if (advance && !rf_step && fl_step<3) {
         fl_step=3;
         ft_begin();
         advance=0;
      }
#endif
      if ((lost || advance) && rf_try()) {
         if (D.dp.running && !rf_off && !rf_panel.disabled && lost && rf_sample(&rf_panel)<0) {
#ifdef GW_FLIP_TRIAL
            ft_return();
            if (ft_lost) { rf_unlock(); continue; }
#endif
            if (rf_since) { rf_hold_mean(); rf_result(0); }
            rf_step=0;
#ifdef GW_FLIP_SWAP
            if (!fs_home()) rf_panel.dead=rf_panel.disabled=1; /* no recovery with a flush in the way: software ticks */
            else
#endif
            if (rf_panel.mode) rf_recover(&rf_panel);
            else rf_panel.disabled=1; /* counter-only never writes */
            request=rf_publish();
            note(L_DISPLAY,21,rf_panel.dead,rf_panel.mode);
         } else if (D.dp.running && advance && rf_step && !rf_off && !rf_panel.disabled) {
            rf_advance();
            delay=100;
         }
#if defined(GW_FLIP_PROBE) && !defined(GW_FLIP_TRIAL)
         else if (D.dp.running && advance && fl_committed && fl_step<3 && !rf_off && !rf_panel.disabled) {
            fl_advance();
            if (fl_step==1 && D.dp.running) fl_advance(); /* keep CTL and VIG under the same lock */
         }
#endif
         rf_unlock();
      }
      if (request) rf_request();
#ifdef GW_WHY
      uint64_t armed=rf_hw.us();
#endif
#ifdef GW_VSYNC_IRQ
      vi_wait(timer,delay,due);
#else
      ExSetTimer(timer,-(LONGLONG)delay*10,0,NULL);
      KeWaitForSingleObject(timer,Executive,KernelMode,FALSE,NULL);
#endif
#ifdef GW_WHY
      wy_woke(armed,delay);
#endif
   }
#ifdef GW_FLIP_TRIAL
   if (ft_due) ft_end(0);
#endif
   rf_lock();
#ifdef GW_VSYNC_IRQ
   vi_off(1);
#endif
#ifdef GW_FLIP_SWAP
   fs_stop();
#endif
   rf_cancel();
#ifdef GW_FLIP_SWAP
   if (fs_homed)
#endif
   if (!rf_panel.dead && rf_panel.mode) { rf_set(&rf_panel,0); }
   rf_publish();
   rf_unlock();
}
static void rf_no_postcopy_irq(void) {}
