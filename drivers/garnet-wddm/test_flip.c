/* flip.h against a fake pipe. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "flip.h"
static unsigned ctl[1024], pipe0[1024], reads, gates_left, wrote, logged, mismatched, moving;
static int gates(void) { if (!gates_left) return 0; gates_left--; return 1; }
static unsigned rd(unsigned a) {
   unsigned page=a&~4095u;
   assert(page==RF_CTL || page==FL_VIG0);
   assert((a&4095)<=0xfc); /* firmware dump coverage */
   reads++;
   if (moving && a==moving) return page==RF_CTL ? ctl[(a&4095)/4]++ : pipe0[(a&4095)/4]++;
   return (page==RF_CTL ? ctl : pipe0)[(a&4095)/4];
}
static int wr(unsigned a,unsigned v) { (void)a; (void)v; wrote++; return 0; }
static uint64_t us(void) { return 0; }
static void delay(unsigned n) { (void)n; }
static const struct rf_io io={gates,rd,wr,us,delay};
static void lg(unsigned at,unsigned v,unsigned want) { (void)at; logged++; mismatched+=v!=want; }
static void reset(void) {
   memset(ctl,0,sizeof(ctl)); memset(pipe0,0,sizeof(pipe0));
   reads=wrote=logged=mismatched=moving=0; gates_left=1000;
   /* The firmware dump, on its own: not taken from the table under test. */
   ctl[0]=0x01000005; ctl[0x14/4]=0xf0000000; ctl[0xe8/4]=1; ctl[0xf4/4]=2; ctl[0xfc/4]=0x10000;
   pipe0[0]=pipe0[3]=0x0a9804c4; pipe0[0x14/4]=pipe0[0xa4/4]=0xb8000000; pipe0[0x24/4]=4880; pipe0[0x30/4]=0x237ff;
   pipe0[0x34/4]=0x03020001; pipe0[0x38/4]=0x80000000; pipe0[0x44/4]=0xc0000101; pipe0[0x48/4]=0x87; pipe0[0x6c/4]=1;
}
int main(void) {
   reset(); assert(fl_probe_ctl(&io,lg)==FL_OK && fl_probe_pipe(&io,lg)==FL_OK && !mismatched && logged==19 && reads==38 && !wrote);
   reset(); ctl[0xfc/4]=1; assert(fl_probe_ctl(&io,lg)==FL_CTL && mismatched==1);
   reset(); ctl[0x18/4]=1; assert(fl_probe_ctl(&io,lg)==FL_CTL);
   reset(); ctl[0x14/4]=0; assert(fl_probe_ctl(&io,lg)==FL_OK && mismatched==1); /* logged, not fatal */
   reset(); pipe0[0x24/4]=5120; assert(fl_probe_pipe(&io,lg)==FL_PIPE);
   reset(); pipe0[0xa4/4]=0; assert(fl_probe_pipe(&io,lg)==FL_PIPE);
   reset(); moving=FL_VIG0+0x14; assert(fl_probe_pipe(&io,lg)==FL_MOVING && logged==14);
   for (unsigned n=0;n<26;n++) { /* clock lost at any point: no read after it */
      reset(); gates_left=n; assert(fl_probe_pipe(&io,lg)==FL_GATES && reads==n);
   }
   printf("flip probe: PASS\n");
   return 0;
}
