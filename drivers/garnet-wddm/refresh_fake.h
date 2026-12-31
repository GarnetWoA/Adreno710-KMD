/* Host fake of the N16 PA controller: a mode takes effect only at a CTL kickoff. No OS headers, so the WDK test can use it.
 * A broken expectation is recorded in fake_bad (line number). */
#pragma once
#include "refresh.h"
static unsigned dodge; /* so many times the thread loses the CPU as the active window begins */
#define FAKE_CHECK(x) do { if (!(x) && !fake_bad) fake_bad = __LINE__; } while (0)
static unsigned regs[6][1024], frame, trigger, gamma, elapsed, period, stuck, no_done, dsi_error, bad_rate, writes, fail, off, phase, fake_bad;
#ifdef GW_REFRESH_TEST
static unsigned recommits, rf_case;
static void check_flush(void);
#ifdef GW_FLIP_SWAP
static void check_swap(void);
#endif
#ifdef GW_FLIP_PROBE
static void check_probe(void);
#endif
#else
static unsigned rf_case;
#endif
#ifdef GW_FLIP_TRIAL
static unsigned shadow;
static void check_trial(void);
#endif
static unsigned tick_us; /* what a 1 ms sleep really lasts */
static unsigned video_wait, video_miss, video_seen, video_block, kicks;
static uint64_t clock_us, stall_until, kick_us, busy_until; /* busy_until: another thread holds the panel gate */
static unsigned pause_kick, pause_us, pause_phase, pause_more; /* pause_more: again at so many later delays */
#ifdef GW_VSYNC_IRQ
static unsigned irq_silent, irq_in; /* INTF1 VSYNC never comes; inside the ISR, where the fake lets nothing through but its own mappings (test_irq.h) */
static void irq_deliver(void);
#define IRQ_EN (*reg(VP_MDP+0x10))
#define IRQ_STATUS (*reg(VP_MDP+0x14))
#endif
static unsigned *reg(unsigned a) {
   unsigned page = a & ~4095u;
#if defined(GW_FLIP_PROBE) || defined(GW_FLIP_SWAP)
   if (page == FL_VIG0) return &regs[3][(a & 4095)/4];
#endif
#ifdef GW_VSYNC_IRQ
   if (page == VP_MDSS || page == VP_MDP) return &regs[page==VP_MDP ? 5 : 4][(a & 4095)/4];
#endif
   FAKE_CHECK(page == RF_DSI || page == RF_INTF || page == RF_CTL);
   return &regs[page == RF_DSI ? 0 : page == RF_INTF ? 1 : 2][(a & 4095)/4];
}
#ifdef GW_FLIP_SWAP
/* VIG0 takes address and pitch when the panel fetch starts, if CTL_FLUSH bit 0 is set. */
static uint64_t pipe_free; /* a stuck flush goes on at this time, 0 = never */
static unsigned pipe_writes, pipe_stuck, pipe_ignore, pipe_late;
#ifdef GW_REDIRECT
static void half_drawn(void);
#endif
static void pipe_delay(unsigned was, unsigned now_us) {
   if (pipe_free && clock_us>=pipe_free) pipe_free=pipe_stuck=0;
   unsigned fetch=(unsigned)((*reg(RF_INTF+0x170)-1)/557*100000ull/33024);
   if ((now_us+period-fetch)/period==(was+period-fetch)/period || !*reg(RF_CTL+0x18) || pipe_stuck) return;
   if (pipe_late && (pipe_late&0x100 ? (pipe_late=(pipe_late&255)-1,0) : (pipe_late|=0x100,1))) return;
   *reg(RF_CTL+0x18)=0;
   if (!pipe_ignore) *reg(FL_VIG0+0xa4)=*reg(FL_VIG0+0x14);
#ifdef GW_REDIRECT
   half_drawn();
#endif
}
static int fs_direct_on; /* the pictures of the program go to the pipe as they are */
static int pipe_write(unsigned a, unsigned v) {
   pipe_writes++;
   FAKE_CHECK(!*reg(RF_CTL+0x18)); /* never over a pending flush */
   FAKE_CHECK(a==FL_VIG0+0x14 ? v==0xb8000000 || v==0xb8ca0000 || v==0xb99e0000 || v==0x90010000 || v==0x91010000 || v==0x92010000 /* ram_pa, rd_pa */ : a==FL_VIG0+0x24 ? v==(*reg(FL_VIG0+0x14)<0x90010000u || *reg(FL_VIG0+0x14)>=0xb8000000u || !fs_direct_on ? 4880u : 5120u) : v==1);
   *reg(a)=v;
   return 1;
}
#endif
static int fake_gates(void) {
#ifdef GW_VSYNC_IRQ
   FAKE_CHECK(!irq_in);
#endif
   return !off;
}
static uint64_t fake_us(void) { return clock_us; }
#ifdef GW_VSYNC_IRQ
static void fake_step(unsigned us);
#endif
static void fake_delay(unsigned us) {
   if (pause_us && kicks==pause_kick && (!pause_phase || clock_us-kick_us>=pause_phase)) { us+=pause_us; if (pause_more) pause_more--; else pause_us=0; }
#ifdef GW_FLIP_TRIAL
   if (trial_writes==3 && !shown_at && us==100) {
      if (scenario==5) us+=40000;
      shown_at=clock_us+us;
   }
   if (scenario==15 && trial_writes==3 && clock_us+us>=shown_at+25900) *reg(RF_CTL+24)=0;
#endif
   if (tick_us && us==1000) us=tick_us;
#ifdef GW_VSYNC_IRQ /* the interrupt comes when the counter wraps, not at the end of the delay */
   while (!stuck && clock_us>=stall_until && elapsed<period && us>period-elapsed) { unsigned part=period-elapsed; fake_step(part); us-=part; }
   fake_step(us);
}
static void fake_step(unsigned us) {
#endif
   clock_us += us;
#ifdef GW_REFRESH_TEST
   if (busy_until && clock_us>=busy_until) { busy_until=0; rf_busy=0; }
#endif
   if (stuck || clock_us < stall_until) return;
   elapsed += us;
#ifdef GW_FLIP_SWAP
   pipe_delay(elapsed-us,elapsed);
#endif
   if (elapsed>=period && video_wait && !video_block) {
      *reg(RF_DSI+0x110)|=0x10000; video_seen++; video_wait=0;
   }
   while (elapsed >= period) {
      elapsed -= period; frame++;
#ifdef GW_VSYNC_IRQ
      if (!irq_silent) IRQ_STATUS|=0x08000000;
#endif
   }
#ifdef GW_VSYNC_IRQ
   irq_deliver();
#endif
   if (dodge && elapsed>=97 && elapsed<2423) { dodge--; fake_delay(2500); }
}
static unsigned fake_read(unsigned a) {
   FAKE_CHECK(!off);
#ifdef GW_VSYNC_IRQ
   FAKE_CHECK(!irq_in && (a&~4095u)!=VP_MDP && (a&~4095u)!=VP_MDSS);
#endif
#ifdef GW_FLIP_SWAP
   if ((a&~4095u)==FL_VIG0) check_swap();
#endif
#ifdef GW_REFRESH_TEST
   if (a==RF_DSI+4) FAKE_CHECK(panel_locked && rf_busy);
#endif
#ifdef GW_FLIP_PROBE
   if ((a&~4095u)==FL_VIG0) check_probe();
#endif
   if (a == RF_INTF+0xac) return frame;
   if (a == RF_INTF+0xb0) return elapsed*33024ull/100000;
   return *reg(a);
}
static int fake_write(unsigned a, unsigned v) {
   FAKE_CHECK(!off);
#ifdef GW_REFRESH_TEST
   FAKE_CHECK(panel_locked && rf_busy);
   if (rf_case==1) check_flush();
#endif
#ifdef GW_FLIP_TRIAL
   if (a==FL_VIG0+20 || a==FL_VIG0+36 || (a==RF_CTL+24 && v==1)) {
      check_trial();
      FAKE_CHECK(!arm && multi_log && !*reg(RF_CTL+24));
      trial_writes++;
      if (trial_writes%3==1) {
         FAKE_CHECK(a==FL_VIG0+20 && v==(trial_writes==1 && scenario!=1 ? 0xb8ca0000 : 0xb8000000));
         shadow=v;
         if (trial_writes==4) duration=clock_us-shown_at;
      } else if (trial_writes%3==2) FAKE_CHECK(a==FL_VIG0+36 && v==4880);
      else {
         FAKE_CHECK(a==RF_CTL+24 && v==1);
         *reg(FL_VIG0+20)=shadow;
         *reg(FL_VIG0+164)=shadow;
         if (trial_writes==3) {
            if (scenario==14) *reg(FL_VIG0+164)=0xb8000000; /* CURRENT frozen at home */
            if (scenario==15 || scenario==16) *reg(RF_CTL+24)=1; /* late or stuck */
         }
         if (trial_writes==6) {
            if (scenario==6 || scenario>=17) *reg(FL_VIG0+164)=0xb8ca0000;
            if (scenario==7) *reg(RF_CTL+24)=1;
            if (scenario==8) *reg(FL_VIG0+36)=5120;
            if (scenario==11) *reg(FL_VIG0+20)=0xb8ca0000;
            if (scenario==12) stall_until=clock_us+30000;
         }
      }
      return 1;
   }
#endif
#ifdef GW_VSYNC_IRQ
   FAKE_CHECK(!irq_in && (a&~4095u)!=VP_MDP && (a&~4095u)!=VP_MDSS);
   FAKE_CHECK((a&~4095u)!=RF_DSI || !IRQ_EN); /* the rate changes with the interrupt off */
#endif
   if (++writes == fail) return 0;
#ifdef GW_FLIP_SWAP
   if ((a&~4095u)==FL_VIG0 || (a==RF_CTL+0x18 && v==1)) return pipe_write(a,v);
   if (*reg(FL_VIG0+0xa4)) FAKE_CHECK(!*reg(RF_CTL+0x18) && *reg(FL_VIG0+0xa4)==0xb8000000); /* a rate change begins with the pipe at home */
#endif
   if (a == RF_DSI+0x110) { if (v&0x10000) { video_wait=1; video_block=video_miss; if (video_miss) video_miss--; }
      *reg(a) &= ~(v & 0x1010001); return 1; } /* DONE and ERROR are write-one-to-clear */
   if (a == RF_DSI+0x17c && v) { FAKE_CHECK((v & ~0xff00u) == 0x8015006c); gamma = (v >> 8) & 255; phase = 1; }
   if (a == RF_DSI+0x90) {
      FAKE_CHECK(video_seen>trigger && !video_wait);
      FAKE_CHECK(phase == 1 && v == 1 && fake_read(RF_DSI+0x15c) == 0x30006 && fake_read(RF_DSI+0x4c) == 4);
      FAKE_CHECK(fake_read(RF_DSI+0x3c) == 0x10000000 && fake_read(RF_DSI+0x84) == 4 && (fake_read(RF_DSI+4)&7) == 7);
      FAKE_CHECK(!(fake_read(RF_DSI+0x110)&1)); trigger++; phase = 2;
      if (no_done) no_done--; else if (dsi_error) { dsi_error--; *reg(RF_DSI+0x110) |= 0x1000000; } else *reg(RF_DSI+0x110) |= 1;
   }
   if (a == RF_DSI+0x2c) { FAKE_CHECK(phase == 2 && !fake_read(RF_DSI+0x15c)); phase = 3; }
   if (a == RF_INTF+0x170) {
      if (rf_case==4 || (rf_case==1 && kicks<2 && phase!=3)) { FAKE_CHECK(v==(kicks ? 0x1731b6u : 0x2eb619u)); phase=5; }
      else { FAKE_CHECK(phase == 3); phase++; }
   }
   if (a == RF_INTF+12) { FAKE_CHECK(phase == 4); phase++; }
   if (a == RF_CTL+0x110) { FAKE_CHECK(phase == 5 && v == 2); phase++; }
   if (a == RF_CTL+0x18) {
      unsigned vt = (fake_read(RF_DSI+0x2c)>>16)+1;
      FAKE_CHECK(phase == 6 && v == 0x80000000 && fake_read(RF_INTF+12) == vt*557);
      FAKE_CHECK((fake_read(RF_DSI+0x2c)&65535) == 556 && vt == (gamma == 2 ? 2752u : gamma ? 3669u : 5504u));
      kicks++;
      kick_us=clock_us;
      if (rf_case!=4 && !(rf_case==1 && kicks<=2)) FAKE_CHECK(fake_read(RF_INTF+0x170) == (gamma ? (vt-8)*557+1 : 0x1731b6));
      period = bad_rate && gamma ? 13000 : (vt*100000+16512)/33024;
      *reg(RF_CTL+0x110) = 0; phase = 0; elapsed = 0; return 1;
   }
   *reg(a) = v; return 1;
}
static const struct rf_io rf_hw = {fake_gates,fake_read,fake_write,fake_us,fake_delay};
/* The state UEFI leaves (PLAN.md, firmware dump). */
static void fake_reset(void) {
   kick_us=pause_kick=pause_us=pause_phase=pause_more=0;
   video_wait=video_miss=video_seen=video_block=kicks=0;
   period=16667; elapsed=2000; frame=0; clock_us=stall_until=0; phase=off=stuck=bad_rate=no_done=dsi_error=trigger=fail=writes=0;
   *reg(RF_DSI+8)=8;
   *reg(RF_DSI+4)=0x1f3; *reg(RF_DSI+0x84)=0x80001004; *reg(RF_DSI+0x3c)=0x14000000;
   *reg(RF_DSI+0x4c)=12; *reg(RF_DSI+0x28)=0xaa80010; *reg(RF_DSI+0x2c)=0x157f022c;
   *reg(RF_DSI+0x1e8)=0; *reg(RF_DSI+0x15c)=0; *reg(RF_DSI+0x1ec)=0;
   *reg(RF_DSI+0x110)=0x10001; *reg(RF_INTF)=1; *reg(RF_INTF+4)=0x80800000;
   *reg(RF_INTF+8)=0x22d0010; *reg(RF_INTF+12)=0x2ec780; *reg(RF_INTF+0x170)=0x1731b6;
   *reg(RF_INTF+0x1c)=0x22d0; *reg(RF_INTF+0x24)=0x172f87; *reg(RF_CTL+0xf4)=2;
   *reg(RF_CTL+0x18)=0; *reg(RF_CTL+0x110)=0; gamma=0;
#ifdef GW_FLIP_SWAP
   pipe_writes=0; *reg(FL_VIG0+0xa4)=0;
#endif
#ifdef GW_VSYNC_IRQ
   IRQ_EN=0; IRQ_STATUS=0x08000100; *reg(VP_MDSS+0x10)=*reg(VP_MDP+8)=*reg(VP_MDP+0x1c)=*reg(RF_INTF+0x1c0)=*reg(RF_INTF+0x800)=0;
#endif
#ifdef GW_REFRESH_TEST
   /* Stage C, 2026-12-25. The portable tests also exercise a different restore profile. */
   *reg(RF_DSI)=0x20060000; *reg(RF_DSI+4)=0x1f7; *reg(RF_DSI+8)=0x2008; *reg(RF_DSI+12)=0x1210;
   *reg(RF_DSI+0x10)=0x02009130; *reg(RF_DSI+0x4c)=4; *reg(RF_DSI+0x84)=0x80000004;
   *reg(RF_DSI+0x110)=0x10000; *reg(RF_DSI+0x11c)=0x23f; *reg(RF_DSI+0x120)=0x8067c3;
#endif
}
