/* refresh.h against the fake controller. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "refresh_fake.h"
static struct rf r;
static void init(void) { fake_reset(); assert(rf_init(&r,&rf_hw) && !writes); }
static void restored(void) {
   assert(!r.mode && !r.dead && !gamma && period==16667 && fake_read(RF_INTF+0x170)==0x1731b6);
   assert(fake_read(RF_DSI+4)==0x1f3 && fake_read(RF_DSI+0x84)==0x80001004 && fake_read(RF_DSI+0x3c)==0x14000000);
   assert(fake_read(RF_DSI+0x4c)==12 && !fake_read(RF_DSI+0x15c) && !fake_read(RF_DSI+0x1ec));
}
/* Polls like the display thread until the watchdog speaks or ms pass. */
static int watch(unsigned ms) {
   for (unsigned t=0;t<ms;t++) {
      fake_delay(1000);
      unsigned before=writes;
      if (rf_sample(&r)<0) {
         assert(!r.disabled && !r.dead && writes==before);
         rf_recover(&r);
         return -1;
      }
   }
   return 0;
}
int main(void) {
   init(); assert(!rf_set(&r,3) && !writes);
   fake_reset(); pause_us=90000;
   assert(rf_init(&r,&rf_hw) && !pause_us && !writes);
   assert(rf_set(&r,1) && period==11110 && r.mode==1);
   assert(rf_set(&r,2) && period==8333 && r.mode==2);
   assert(rf_period(2)==83333 && rf_period(1)==111101 && rf_period(0)==166667);
   for (unsigned i=0;i<6;i++) {
      fake_delay(8333); assert(rf_sample(&r)==1 && rf_sample(&r)==0);
      assert(r.wait_us<=8334 && r.wait_us>0);
   }
   assert(rf_set(&r,0)); restored();
   init(); assert(rf_set(&r,2)); unsigned n=writes;
   for (unsigned i=1;i<=n;i++) {
      init(); assert(rf_set(&r,1)); fail=writes+i;
      assert(!rf_set(&r,2) && r.disabled); restored(); assert(!rf_set(&r,1));
   }
   init(); assert(rf_set(&r,1)); video_miss=1; uint64_t before=clock_us;
   assert(!rf_set(&r,2) && trigger==2 && clock_us-before<300000); restored();
   init(); video_miss=2; assert(!rf_set(&r,2) && !trigger && r.dead);
   init(); no_done=1; assert(!rf_set(&r,2) && trigger==2); restored();
   init(); dsi_error=1; assert(!rf_set(&r,2) && trigger==2); restored();
   init(); bad_rate=1; assert(!rf_set(&r,2)); restored();
   for (unsigned m=1;m<=2;m++) {
      init(); pause_kick=1; pause_phase=rf_period(m)/5-200; pause_us=2500;
      assert(rf_set(&r,m) && r.mode==m && !r.disabled && !pause_us);
      pause_kick=2; pause_phase=33000; pause_us=85000;
      assert(rf_set(&r,0) && !pause_us && !r.disabled); restored();
      init(); bad_rate=1; pause_kick=2; pause_phase=33000; pause_us=7500;
      assert(!rf_set(&r,m) && r.disabled && !pause_us); restored();
      init(); pause_us=90000;
      assert(rf_set(&r,m) && !r.disabled && !pause_us);
      /* Many short gaps are only a busy CPU. Without end they still end the wait. */
      init(); pause_kick=1; pause_us=600; pause_more=40;
      assert(rf_set(&r,m) && r.mode==m && !r.disabled && !pause_us);
      init(); pause_kick=1; pause_us=600; pause_more=1000000; before=clock_us;
      assert(!rf_set(&r,m) && r.disabled && clock_us-before<900000); restored();
   }
   /* A late thread is not a missing vsync: the frame counter moved. */
   init(); assert(rf_set(&r,2)); fake_delay(50000); assert(rf_sample(&r)==1 && r.mode==2 && !r.disabled);
   /* Vsync stops for 45 ms and comes back: 60 Hz again. */
   init(); assert(rf_set(&r,2)); stall_until=clock_us+45000; assert(watch(40)<0); restored();
   /* The active window missed in several frames in a row: at the start and at a change of rate. */
   fake_reset(); dodge=6; assert(rf_init(&r,&rf_hw) && !dodge && !writes);
   dodge=6; assert(rf_set(&r,2) && r.mode==2 && !r.disabled && !dodge);
   /* Line counter beyond the frame we programmed. */
   init(); assert(rf_set(&r,2)); fake_delay(50000); assert(rf_sample(&r)==1); period=8400; elapsed=8334; assert(rf_sample(&r)>=0 && r.line==2752); /* last line */
   init(); assert(rf_sample(&r)>=0); { unsigned f; period=16700; elapsed=16667; assert(rf_pos(&r,&f) && r.line==5504); }
   init(); assert(rf_set(&r,2)); period=16667; elapsed=12000; assert(rf_sample(&r)<0 && !r.disabled); rf_recover(&r); restored();
   /* Vsync never comes back: no more register access. */
   init(); assert(rf_set(&r,2)); stuck=1; assert(watch(60)<0 && r.dead);
   init(); off=1; assert(!rf_set(&r,1) && !writes && r.dead);
   init(); *reg(RF_DSI+0x1e8)=1; assert(!rf_init(&r,&rf_hw) && !writes);
   if (fake_bad) { printf("test_refresh.c: fake expectation at refresh_fake.h:%u\n",fake_bad); return 1; }
   printf("refresh: 3 modes, %u injected write failures, watchdog PASS\n",n);
   return 0;
}
