/* Host fake of DSI0 and its clocks for panel.c. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define STAGE_B
#include "panel_plan.h"
typedef uint32_t ULONG;
enum { BL_DONE=1, BL_BUSY=2, BL_RESIDUE=4, BL_ERROR=8, BL_TIMEOUT=16, BL_LATE=32 };
enum { OK, NO_FRAME, NO_DONE, BUSY_AFTER, RESIDUE, ERROR_AFTER, UNDERFLOW, LATE, FRAME_DIES, BUSY_BEFORE, CONTEND,
       WOBBLE, TPG_LEFT, TPG_DEAF, CHANGED, EDGE, STUCK, PREEMPT, NMODES };
static unsigned reg[128], calls, fail, writes, shots, after, bad, mode, maps, stalled, loss, dsi_reads, pulses, words, idle_pauses;
static unsigned off_page, off_off, log_stage, log_reason, log_off;
static unsigned edge, boosted, delay_gate, pause_at;
static void bl_boost(void) { assert(!boosted); boosted=1; }
static void bl_restore(void) { boosted=0; }
static uint64_t now, last_frame, shot_at, shot_after_frame;
static unsigned trace[8*13+16][2], delays; /* eight late attempts, then one complete send */
static int step(void)
{
   if (bad) after++;
   if (++calls == fail) { bad = 1; return 0; }
   return 1;
}
static int io_open(void) { if (!step()) return 0; maps++; return 1; }
static void io_close(void) { assert(maps); maps--; }
static int io_read(void *ctx, unsigned page, unsigned off, unsigned *v)
{
   (void)ctx;
   assert(maps);
   if (!step()) return 0;
   *v = page == GDSC_PAGE ? 0x80000000u : 1;
   if (page == off_page && off == off_off) *v = 0;
   if (page == DISPCC_PAGE && off == 0x2c && loss && writes == loss) *v = 0;
   if (page==DISPCC_PAGE && off==0x2c && delay_gate && writes==7) { delay_gate=0; now+=7000; }
   if (page == DSI_PAGE) {
      assert(off != 0x90 && off != 0x17c && off != 0x1ec);
      dsi_reads++;
      *v = reg[off / 4];
   }
   return 1;
}
static int io_write(unsigned off, unsigned val)
{
   assert(maps && writes < sizeof(trace)/sizeof(*trace));
   if (!step()) return 0;
   trace[writes][0] = off;
   trace[writes++][1] = val;
   if (off == 0x110) reg[off / 4] &= ~val;
   if (off == 0x110 && val == 0x10000 && (mode == STUCK || (mode == EDGE && !edge++))) reg[off / 4] |= 0x10000;
   if (mode == PREEMPT && off == 0x4c && val == 8 && delays) { delays--; now += 10000; }
   if (off == 0x110) ;
   else if (off == 0x90) { shots++; shot_at = now; shot_after_frame = now - last_frame; reg[2] |= 3; }
   else if (off == 0x1ec) pulses += val;
   else if (off == 0x17c) words++;
   else if (!(mode == TPG_DEAF && off == 0x15c)) reg[off / 4] = val;
   if (mode == BUSY_BEFORE && off == 0x4c && val == 8) reg[2] |= 1;
   return 1;
}
static uint64_t io_time(void) { return now; }
static void io_pause(unsigned us)
{
   uint64_t before = now;
   assert(boosted==(us==2000));
   if (pause_at && writes==pause_at) { pause_at=0; now+=210000; }
   assert(++idle_pauses < 20000);
   if (!stalled) now += us;
   int frame = stalled || before / 16667 != now / 16667;
   if (frame && mode != NO_FRAME && !(mode == FRAME_DIES && shots)) { reg[0x110 / 4] |= 0x10000; last_frame = now / 16667 * 16667; }
   if (mode == CHANGED && !shots && (reg[0x110 / 4] & 0x10000)) reg[0x28 / 4] = 1;
   if (shots && !(reg[0x15c / 4] == 0)) {
      if (mode != NO_DONE && !(mode == LATE && now - shot_at < 200001)) reg[0x110 / 4] |= 1;
      if (mode != BUSY_AFTER) reg[2] &= ~7u;
      if (mode == RESIDUE) reg[3] &= ~0x1000u;
      if (mode == ERROR_AFTER) reg[0x110 / 4] |= 0x1000000;
      if (mode == UNDERFLOW) reg[3] |= 0x400;
      if (mode == CONTEND) reg[2] |= 0x80000000u;
      if (mode == TPG_LEFT) reg[0x1dc / 4] = 3;
      if (mode == WOBBLE) { reg[2] ^= 0x2010; reg[3] ^= 0x310; reg[0x120 / 4] ^= 0x3000; }
   }
}
static void io_log(unsigned stage, unsigned reason, unsigned long long info)
{
   if (reason && reason != BL_DONE && !log_stage && stage < 100) { log_stage = stage; log_reason = reason; log_off = info >> 32; }
   if (reason == BL_DONE) log_stage = stage;
}
#include "panel.c"
static void init(void)
{
   panel = (struct panel_state){0};
   memset(reg, 0, sizeof(reg));
   reg[0] = 0x20060000; reg[1] = 0x1f7; reg[2] = 0x2008; reg[3] = 0x00001210; reg[4] = 0x02009130;
   reg[10] = 0xaa80010; reg[11] = 0x157f022c; reg[15] = 0x14000000; reg[19] = 4;
   reg[33] = 0x80000004; reg[68] = 0x10000; reg[71] = 0x23f; reg[72] = 0x8067c3;
   calls = fail = writes = shots = after = bad = mode = stalled = loss = dsi_reads = pulses = words = idle_pauses = 0;
   off_page = off_off = log_stage = log_reason = log_off = 0;
   now = last_frame = 1000000;
}
static int lp(ULONG data) { return panel_lp(0xc0390003, data, 200); }
static int go(void) { return panel_ready() && lp(0xff330151) == BL_DONE && panel_finish(); }
static int restored(void) { return reg[0x84 / 4] == 0x80000004 && reg[0x4c / 4] == 4 && reg[0x15c / 4] == 0 && reg[0x3c / 4] == 0x14000000; }
static void refused(void)
{
   unsigned n = calls;
   assert(!panel_ready() && lp(0xff330151) != BL_DONE && !panel_finish());
   assert(calls == n && shots <= 1 && !maps);
}
int main(void)
{
   static const unsigned expected_writes[][2] = {
      {0x110, 0x10000}, {0x84, 4}, {0x3c, 0x14000000}, {0x15c, 0x30006}, {0x17c, 0xc0390003}, {0x17c, 0xff330151}, {0x4c, 8},
      {0x90, 1}, {0x110, 1}, {0x15c, 0}, {0x1ec, 1}, {0x1ec, 0}, {0x4c, 4}, {0x84, 0x80000004}, {0x3c, 0x14000000}, {0x110, 0x10000}};
   init();
   assert(go() && !maps && shots == 1 && writes == 16 && pulses == 1 && restored() && log_stage == 9);
   assert(!memcmp(trace, expected_writes, sizeof(expected_writes)));
   assert(shot_after_frame >= 2000 && shot_after_frame < 8000); /* inside the 60 Hz front porch */
   unsigned count = calls;

   /* one failed access, at every point */
   for (unsigned j = 1; j <= count; j++) {
      init();
      fail = j;
      assert(!go());
      if (!shots) assert(restored() && (!words || pulses == 1));
      refused();
   }
   /* a clock stops after the k-th write: not one more write */
   for (unsigned k = 1; k <= 16; k++) {
      init();
      loss = k;
      assert(!go() && writes == k);
      refused();
   }
   /* failures of the engine, each with the stage it must be logged at */
   static const struct { unsigned mode, stage, reason, shots; } waits[] = {
      {NO_FRAME, 3, BL_TIMEOUT, 0}, {NO_DONE, 6, BL_TIMEOUT, 1}, {BUSY_AFTER, 6, BL_BUSY, 1}, {RESIDUE, 6, BL_RESIDUE, 1},
      {ERROR_AFTER, 6, BL_ERROR, 1}, {UNDERFLOW, 6, BL_RESIDUE, 1}, {LATE, 6, BL_TIMEOUT, 1}, {FRAME_DIES, 9, BL_ERROR, 1},
      {BUSY_BEFORE, 5, BL_ERROR, 0}, {CONTEND, 6, BL_ERROR, 1}, {TPG_DEAF, 4, BL_ERROR, 0}, {CHANGED, 3, BL_ERROR, 0}};
   for (unsigned j = 0; j < sizeof(waits) / sizeof(*waits); j++) {
      init();
      mode = waits[j].mode;
      assert(!go());
      assert(log_stage == waits[j].stage && log_reason == waits[j].reason && shots == waits[j].shots);
      if (waits[j].stage == 6) assert(writes == 8 && !pulses); /* triggered: hands off */
      if (waits[j].mode == BUSY_BEFORE) assert(writes == 7 && !pulses); /* not idle: hands off */
      if (waits[j].mode == TPG_DEAF) assert(restored() && pulses == 1);
      if (waits[j].mode == CHANGED) assert(writes == 1);
      if (waits[j].mode == FRAME_DIES) assert(restored());
      refused();
   }
   /* a frame that ends right after the clear is no fault; a bit that never clears is */
   init(); mode = EDGE; edge = 0;
   assert(go() && shots == 1);
   init(); mode = STUCK;
   assert(!go() && !shots && log_stage == 3);
   refused();
   /* the thread loses the CPU before the trigger: wait for another frame, eight times at most, never late. Then it is no fault: the next send works */
   init(); mode = PREEMPT; delays = 2;
   assert(go() && shots == 1 && pulses == 3 && restored() && shot_after_frame < 8000);
   init(); mode = PREEMPT; delays = 8;
   assert(!go() && !shots && restored() && log_stage == 5 && log_reason == BL_LATE);
   assert(writes==104 && panel.armed && !panel.pending && !panel.mapped && !panel.dead && !maps);
   assert(go() && shots == 1 && restored());
   assert(writes==120);
   init(); delay_gate=1;
   assert(go() && pulses==2 && shots==1 && shot_after_frame<6000);
   init(); mode=PREEMPT; delays=1; loss=8;
   assert(!go() && panel.dead && log_reason==BL_ERROR && !shots && !boosted);
   refused();
   for (unsigned j=1;j<=16;j++) if (j==1 || j==8 || j==16) {
      init(); pause_at=j;
      assert(go() && shots==1 && shot_after_frame<6000 && restored());
   }
   /* a stopped timer ends on the iteration cap */
   for (unsigned m = NO_FRAME; m <= NO_DONE; m++) {
      init();
      mode = m;
      stalled = 1;
      assert(!go() && log_reason == BL_TIMEOUT);
      refused();
   }
   /* live status bits that change are not a fault */
   init();
   mode = WOBBLE;
   assert(go() && go() && shots == 2);
   /* an unknown leftover in the FIFO status: the first send stands, the next is refused before any write */
   init();
   mode = TPG_LEFT;
   assert(go());
   writes = log_stage = 0;
   assert(lp(0xff330151) != BL_DONE && !writes && log_stage == 2 && log_off == 0x1dc);
   /* any clock or power gate off: DSI is never read */
   for (unsigned j = 0; j < 10; j++) {
      if (targets[j].kind == LIVE) continue;
      init();
      off_page = targets[j].page;
      off_off = targets[j].off;
      assert(!go() && !writes && !dsi_reads);
      refused();
   }
   /* a state the probe would not confirm, or that the sequence does not expect: no write */
   static const unsigned wrong[][2] = {
      {0x000, 0x20050000}, {0x004, 0x1f6}, {0x008, 0x2009}, {0x00c, 0x00000210}, {0x010, 0}, {0x028, 1}, {0x02c, 1},
      {0x03c, 0x10000000}, {0x04c, 8}, {0x084, 4}, {0x100, 1}, {0x104, 1}, {0x110, 0x1010000}, {0x11c, 0}, {0x120, 0x10000},
      {0x15c, 1}, {0x1dc, 1}, {0x1e8, 1}};
   for (unsigned j = 0; j < sizeof(wrong) / sizeof(*wrong); j++) {
      init();
      reg[wrong[j][0] / 4] = wrong[j][1];
      assert(!panel_ready() && !writes);
      refused();
      /* and the same when it appears after panel_ready */
      init();
      assert(panel_ready());
      reg[wrong[j][0] / 4] = wrong[j][1];
      assert(lp(0xff330151) != BL_DONE && !writes);
      refused();
   }
   for (unsigned j = 0; j < NTARGET; j++) if (targets[j].page == DSI_PAGE) {
      init();
      reg[targets[j].off / 4] = ~0u;
      assert(!go() && !writes);
      refused();
   }
   /* arguments: black, above normal range, wrong packet */
   static const ULONG data[] = {0xff000051, 0xff330051, 0xff000851, 0xff330152};
   for (unsigned j = 0; j < 4; j++) {
      init();
      assert(panel_ready() && lp(data[j]) != BL_DONE && !writes);
      refused();
   }
   init(); assert(panel_ready() && panel_lp(0xc0390004, 0xff330151, 200) != BL_DONE && !writes); refused();
   init(); assert(panel_ready() && panel_lp(0xc0390003, 0xff330151, 201) != BL_DONE && !writes); refused();
   init(); assert(lp(0xff330151) != BL_DONE && !calls); refused(); /* never without panel_ready */
   printf("PANEL PASS: %u I/O fault points, 16 clock losses, %zu wait faults\n", count, sizeof(waits) / sizeof(*waits));
}
