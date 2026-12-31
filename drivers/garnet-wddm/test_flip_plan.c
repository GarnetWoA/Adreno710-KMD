/* flip_plan.h against a pipe that latches at the frame start. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "flip_plan.h"
static unsigned frame, flush, shadow[2], live[2], used, off, stuck, fail, writes, elapsed, torn, ignore, late;
static void edge(void) {
   frame++;
   if (late) { late=0; return; } /* flush after the fetch start: one more frame */
   if (flush && !stuck) { flush=0; if (!ignore) { live[0]=shadow[0]; live[1]=shadow[1]; } used=live[0]; }
}
static int gates(void) { return !off; }
static unsigned rd(unsigned a) {
   assert(!off);
   switch (a) {
   case RF_INTF+0xac: return frame;
   case RF_CTL+0x18: return flush;
   case FL_VIG0+0x14: return shadow[0];
   case FL_VIG0+0x24: return shadow[1];
   case FL_VIG0+0xa4: return used;
   }
   assert(0);
}
static int wr(unsigned a,unsigned v) {
   assert(!off);
   if (++writes==fail) return 0;
   if (a==RF_CTL+0x18) { assert(v==1); flush|=v; }
   else { if (flush && !stuck) torn++; if (a==FL_VIG0+0x14) shadow[0]=v; else if (a==FL_VIG0+0x24) shadow[1]=v; else assert(0); }
   return 1;
}
static uint64_t us(void) { return 0; }
static void delay(unsigned n) { for (elapsed+=n;elapsed>=16667;elapsed-=16667) edge(); }
static const struct rf_io io={gates,rd,wr,us,delay};
static struct fp f;
static void reset(void) { frame=~0u; flush=off=stuck=fail=writes=elapsed=torn=ignore=late=0; shadow[0]=live[0]=used=FP_BASE; shadow[1]=live[1]=FP_STRIDE; fp_init(&f,&io); }
#define A (FP_BASE+FP_HOME)
#define B (A+0xd40000u)
int main(void) {
   struct fp_want good={A,0xd40000,1220,2712,5120,87,0,1,0}, w=good;
   assert(fp_direct(&w)); w.address=B; assert(fp_direct(&w));
   w.address=B+0xd40000u; assert(!fp_direct(&w)); /* a third one does not fit */
   w=good; w.address=FP_BASE; assert(!fp_direct(&w));
   w=good; w.address+=4096; assert(!fp_direct(&w));
   w=good; w.address=~0ull&~0xffffull; assert(!fp_direct(&w));
   w=good; w.colour=1; assert(!fp_direct(&w));
   w=good; w.contiguous=0; assert(!fp_direct(&w));
   w=good; w.cached=1; assert(!fp_direct(&w));
   w=good; w.width=1080; w.height=2400; assert(!fp_direct(&w));
   w=good; w.pitch=4880; assert(!fp_direct(&w));
   w=good; w.format=24; assert(!fp_direct(&w));
   w=good; w.bytes=5120*2711; assert(!fp_direct(&w));

   reset(); assert(fp_poll(&f)==FP_IDLE && fp_flip(&f,A,5120) && fp_poll(&f)==FP_PENDING && !fp_flip(&f,B,5120));
   edge(); assert(fp_poll(&f)==FP_DONE && fp_poll(&f)==FP_IDLE && live[0]==A && live[1]==5120);
   late=1; assert(fp_flip(&f,B,5120)); edge(); /* the counter moved, the picture did not */
   assert(fp_poll(&f)==FP_PENDING && f.address==A); edge(); assert(fp_poll(&f)==FP_DONE && f.address==B && !torn);
   assert(fp_flip(&f,A,5120) && fp_drain(&f) && !flush && live[0]==A);
   assert(fp_home(&f,1) && live[0]==FP_BASE && live[1]==FP_STRIDE && !f.lost);
   unsigned n=writes; assert(fp_home(&f,1) && writes==n);

   reset(); flush=2; assert(!fp_flip(&f,A,5120) && !writes && !f.lost); /* a rate change is on its way */
   reset(); stuck=1; assert(fp_flip(&f,A,5120));
   for (unsigned j=0;j<3;j++) { edge(); assert(fp_poll(&f)==FP_PENDING); }
   edge(); assert(fp_poll(&f)==FP_LOST && !fp_flip(&f,B,5120) && fp_poll(&f)==FP_LOST);
   assert(!fp_home(&f,1) && writes==3);
   stuck=0; edge(); assert(fp_home(&f,1) && live[0]==FP_BASE && f.lost); /* home, and stays there */
   reset(); ignore=1; assert(fp_flip(&f,A,5120)); edge(); assert(fp_poll(&f)==FP_LOST && live[0]==FP_BASE);
   reset(); assert(fp_flip(&f,A,5120)); off=1; assert(fp_poll(&f)==FP_LOST && !fp_home(&f,1));
   for (unsigned j=1;j<=3;j++) { reset(); fail=j; assert(!fp_flip(&f,A,5120) && f.lost && live[0]==FP_BASE && fp_home(&f,1) && live[0]==FP_BASE && live[1]==FP_STRIDE); }
   reset(); assert(fp_flip(&f,A,5120)); edge(); assert(fp_poll(&f)==FP_DONE && fp_home(&f,0) && f.pending); edge(); assert(live[0]==FP_BASE);
   reset(); off=1; assert(!fp_flip(&f,A,5120));
   printf("flip plan: PASS\n");
   return 0;
}
