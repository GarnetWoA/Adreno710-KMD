/* N16 PA only. Included by the opt-in display TU and the host test. */
#pragma once
#include <stdint.h>
#define RF_DSI  0x0ae94000u
#define RF_INTF 0x0ae36000u
#define RF_CTL  0x0ae16000u
struct rf_io {
   int (*gates)(void);
   unsigned (*read)(unsigned);
   int (*write)(unsigned,unsigned);
   uint64_t (*us)(void);
   void (*delay)(unsigned);
};
static const unsigned rf_vt[] = {5504,3669,2752};
static unsigned rf_period(unsigned m) { return (unsigned)((10000000ull*rf_vt[m]+165120)/330240); }
struct rf {
   const struct rf_io *io;
   unsigned ctrl, trig, len, fetch, total, period, mask, mode;
   unsigned edge, line, wait_us, mean_us;
   uint64_t last;
   int disabled, dead, injected;
};
static int rf_pos(struct rf *r, unsigned *frame) {
   const struct rf_io *i=r->io;
   unsigned f=i->read(RF_INTF+0xac);
   r->line=i->read(RF_INTF+0xb0);
   *frame=i->read(RF_INTF+0xac);
   return f==*frame && f!=UINT32_MAX && r->line<=5504; /* 60 Hz: the last line */
}
static int rf_active(struct rf *r) {
   const struct rf_io *i=r->io;
   unsigned f, first=UINT32_MAX;
   int moved=0;
   /* The window lasts 2.3 ms, and a busy CPU can miss it in several frames: 200 ms while frames go on, 40 ms if the scan stands still. */
   for (unsigned poll=0;poll<(moved ? 2000u : 400u);poll++) {
      if (!i->gates()) return 0;
      if (rf_pos(r,&f)) {
         if (first==UINT32_MAX) first=f;
         moved|=f!=first;
         if (f!=first && r->line>=32 && r->line<800) return 1;
      }
      i->delay(100);
   }
   return 0;
}
static int rf_init(struct rf *r, const struct rf_io *i) {
   *r=(struct rf){.io=i,.disabled=1};
   if (!i->gates()) return 0;
   r->ctrl=i->read(RF_DSI+4); r->trig=i->read(RF_DSI+0x84); r->len=i->read(RF_DSI+0x4c);
   r->mask=i->read(RF_DSI+0x110)&0x2220202;
   r->total=i->read(RF_DSI+0x2c); r->period=i->read(RF_INTF+12); r->fetch=i->read(RF_INTF+0x170);
   if ((r->ctrl!=0x1f3 && r->ctrl!=0x1f7) || (r->trig&~0x80001000u)!=4 || r->len>65535 ||
       i->read(RF_DSI+0x3c)!=0x14000000 || i->read(RF_DSI+0x28)!=0xaa80010 ||
       i->read(RF_DSI+0x1e8) || i->read(RF_DSI+0x100) || i->read(RF_DSI+0x104) ||
       i->read(RF_DSI+0x15c) || (i->read(RF_DSI+8)&7) || (i->read(RF_DSI+0x110)&0x1000000) ||
       r->total!=0x157f022c || r->period!=0x2ec780 || r->fetch<=2728*557 || r->fetch>=r->period ||
       i->read(RF_INTF)!=1 || !(i->read(RF_INTF+4)&0x80000000u) || i->read(RF_INTF+8)!=0x22d0010 ||
       i->read(RF_INTF+0x1c)!=0x22d0 || i->read(RF_INTF+0x24)!=0x172f87 ||
       i->read(RF_CTL+0xf4)!=2 || i->read(RF_CTL+0x18) || i->read(RF_CTL+0x110) || !rf_active(r)) return 0;
   r->last=i->us(); r->edge=i->read(RF_INTF+0xac)-1; r->disabled=0;
   return 1;
}
static int rf_cleanup(struct rf *r) {
   const struct rf_io *i=r->io;
   if (!i->gates() || (i->read(RF_DSI+8)&7)) return 0;
   if (!i->write(RF_DSI+0x110,r->mask|0x1000001) || !i->write(RF_DSI+0x15c,0) || !i->write(RF_DSI+0x1ec,1)) return 0;
   i->delay(1);
   return i->write(RF_DSI+0x1ec,0) && i->write(RF_DSI+0x4c,r->len) && i->write(RF_DSI+4,r->ctrl) &&
          i->write(RF_DSI+0x84,r->trig) && i->write(RF_DSI+0x3c,0x14000000);
}
/* IRQ bit 16 is sticky. Require a fresh video completion before entering the next active window. */
static int rf_video(struct rf *r) {
   const struct rf_io *i=r->io;
   if (!i->gates() || (i->read(RF_DSI+8)&7) || i->read(RF_CTL+0x18) ||
       (i->read(RF_DSI+0x110)&0x1000000)) return 0;
   if (!i->write(RF_DSI+0x110,r->mask|0x10000)) return 0;
   if ((i->read(RF_DSI+0x110)&0x10000) &&
       (!i->write(RF_DSI+0x110,r->mask|0x10000) || (i->read(RF_DSI+0x110)&0x10000))) return 0;
   uint64_t start=i->us();
   do {
      i->delay(100);
      if (!i->gates()) return 0;
      unsigned irq=i->read(RF_DSI+0x110);
      if (irq&0x1000000) return 0;
      if (irq&0x10000) return rf_active(r) && !(i->read(RF_DSI+8)&7);
   } while (i->us()-start<70000);
   return 0;
}
static int rf_gamma(struct rf *r, unsigned m) {
   const struct rf_io *i=r->io;
   if (!rf_video(r)) return 0;
   if (!i->write(RF_DSI+0x110,r->mask|1) || (i->read(RF_DSI+0x110)&1) ||
       !i->write(RF_DSI+0x3c,0x10000000) || !i->write(RF_DSI+0x84,4) || !i->write(RF_DSI+4,r->ctrl|5) ||
       !i->write(RF_DSI+0x15c,0x30006) || !i->write(RF_DSI+0x17c,0x8015006c|(m<<8)) ||
       !i->write(RF_DSI+0x17c,0) || !i->write(RF_DSI+0x4c,4) || !i->write(RF_DSI+0x90,1)) return 0;
   uint64_t start=i->us();
   for (;;) {
      if (!i->gates()) return 0;
      unsigned irq=i->read(RF_DSI+0x110);
      if (irq&0x1000000) return 0;
      if (irq&1) break;
      if (i->us()-start>=200000) return 0;
      i->delay(100);
   }
   return rf_cleanup(r);
}
static int rf_latch(struct rf *r, unsigned m, unsigned fetch, int fetch_only, int inject) {
   const struct rf_io *i=r->io;
   unsigned vt=rf_vt[m], total=m ? ((vt-1)<<16)|(r->total&65535) : r->total;
   unsigned period=m ? vt*557 : r->period;
   if (!rf_active(r) || i->read(RF_CTL+0x18) || (!fetch_only && !i->write(RF_DSI+0x2c,total)) ||
       !i->write(RF_INTF+0x170,fetch) || (!fetch_only && !i->write(RF_INTF+12,period)) ||
       !i->write(RF_CTL+0x110,2) || !i->write(RF_CTL+0x18,0x80000000)) return 0;
   uint64_t start=i->us();
   unsigned f=i->read(RF_INTF+0xac), good=0, next;
   uint64_t last=0, first=0, poll=start, kicked=start;
   unsigned gaps=0;
   do {
      i->delay(100);
      if (!i->gates()) return 0;
      int valid=rf_pos(r,&next) && !i->read(RF_CTL+0x18);
      uint64_t now=i->us(), dt=now-last, expected=rf_period(m)/10;
      /* A scheduling gap hides the edge. Restart sampling, never replay the flush. A busy boot has many short gaps: 0.5 s for them. */
      if (now-poll>500) {
         if (++gaps>3 && now-kicked>500000) return 0;
         start=now;
         good=0;
         last=0;
         f=i->read(RF_INTF+0xac);
         poll=now;
         continue;
      }
      poll=now;
      if (!valid || next==f) continue;
      if (last && (next-f!=1 || dt+500<expected || dt>expected+500)) return 0;
      if (!good) first=now;
      last=now; f=next;
      if (++good==3) {
         if (inject) { r->injected=1; return 0; }
         if (i->read(RF_DSI+0x2c)!=total || i->read(RF_INTF+12)!=period || i->read(RF_INTF+0x170)!=fetch) return 0;
         r->mean_us=(unsigned)((now-first)/2);
         r->mode=m; r->edge=f-1; r->last=now; return 1;
      }
   } while (poll-start<66668);
   return 0;
}
static int rf_apply(struct rf *r,unsigned m) {
   return rf_gamma(r,m) && rf_latch(r,m,m ? (rf_vt[m]-8)*557+1 : r->fetch,0,0);
}
static void rf_recover(struct rf *r) {
   r->disabled=1;
   if (!rf_active(r) || !rf_cleanup(r) || !rf_apply(r,0)) r->dead=1;
}
static int rf_set(struct rf *r,unsigned m) {
   if (m>=3 || r->dead || (m && r->disabled)) return 0;
   if (r->mode==m || rf_apply(r,m)) return 1;
   rf_recover(r);
   return 0;
}
/* Counter wraps at sync; blank starts 16 lines after the active-height offset.
 * The watchdog is on the frame counter: a late thread sees it moved, only a stopped scan keeps it still for 4 periods. */
static int rf_sample(struct rf *r) {
   const struct rf_io *i=r->io;
   unsigned f, vt=rf_vt[r->mode];
   if (r->dead || r->disabled) return -1;
   if (!i->gates()) goto lost;
   uint64_t now=i->us();
   int late=now-r->last>4ull*rf_period(r->mode)/10;
   r->wait_us=100;
   if (!rf_pos(r,&f)) { if (late) goto lost; return 0; }
   if (r->line>vt) goto lost; /* vt itself is the last line: the hardware counts from 1 */
   unsigned edge=f-(r->line<2728);
   r->wait_us=((2728+vt-r->line-1)%vt+1)*100000/33024;
   if (edge==r->edge) { if (late) goto lost; return 0; }
   r->edge=edge; r->last=now;
   return 1;
lost:
   return -1;
}
