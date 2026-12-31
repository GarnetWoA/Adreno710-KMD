/* Host tests of exec.c: a fake GPU behind hw.h and a fake dxgkrnl that checks what it is told. T-numbers: DESIGN.md section 9. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "exec.h"
#include "../garnet-gpu/core.h"

#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* ---- GPU ---- */
static struct {
   uint32_t ring[GG_RING_DWORDS], slot, rptr, wptr, marker, runs, ran[256], ibs;
   int run_steps;      /* gates until the job is done */
   int left, busy, fault, hang, lost, marker_lag, contained, refuse_install, dead, resets;
   uint32_t pending, ib_ran[256];
} gpu;
static struct hw_info info;

static void gpu_poll(void)
{
   if (!gpu.busy || gpu.hang || --gpu.left > 0)
      return;
   /* The envelope as the CP sees it. */
   uint32_t r = gpu.rptr;
   while (r != gpu.wptr) {
      uint32_t h = gpu.ring[r], op = h >> 16 & 0x7f, n = h & 0x3fff;
      CHECK(h == gg_pkt7(op, n));
      if (op == 0x10) { r = (r + n + 1) % GG_RING_DWORDS; continue; }
      if (op == 0x3f) { /* every field follows from the job number, see ib() */
         uint32_t n = gpu.ring[r + 1] >> 12;
         CHECK(n && !(gpu.ring[r + 1] & 0xfff) && gpu.ring[r + 2] == (n ^ 0x5a) && gpu.ring[r + 3] == n % 1000 + 1);
         gpu.ib_ran[gpu.ibs++ % 256] = n;
      }
      if (op == 0x46 && n == 4) {
         CHECK(gpu.ring[r + 1] == 0x08000031 && gpu.ring[r + 2] == 0xc1010200 && gpu.ring[r + 4]);
         gpu.pending = gpu.ring[r + 4];
      }
      r = (r + n + 1) % GG_RING_DWORDS;
   }
   gpu.rptr = r;
   gpu.busy = 0;
   if (!gpu.marker_lag) gpu.marker = gpu.pending;
}
enum hw_result hw_install(uint32_t slot)
{
   if (gpu.lost || gpu.refuse_install) return HW_LOST;
   if (gpu.busy) return HW_BUSY;
   gpu.slot = slot;
   return HW_OK;
}
enum hw_result hw_publish(uint32_t wptr)
{
   CHECK(!gpu.busy && gpu.slot);
   if (gpu.lost) return HW_LOST;
   gpu.wptr = wptr; gpu.busy = 1; gpu.left = gpu.run_steps; gpu.ran[gpu.runs++ % 256] = gpu.slot;
   return HW_OK;
}
uint32_t hw_marker(void)
{
   if (!gpu.busy && gpu.marker_lag > 0 && !--gpu.marker_lag) gpu.marker = gpu.pending;
   return gpu.marker;
}
static void (*in_gate)(void);
enum hw_result hw_gate(void)
{
   if (in_gate) { void (*f)(void) = in_gate; in_gate = 0; f(); } /* another thread */
   if (gpu.lost) return HW_LOST;
   gpu_poll();
   if (gpu.fault) { gpu.lost = 1; return HW_LOST; }
   return gpu.busy ? HW_BUSY : HW_OK;
}
void hw_contain(void) { gpu.contained = 1; gpu.lost = 1; gpu.slot = 0; }

enum hw_result hw_recover(struct hw_info *c)
{
   if (gpu.dead) { gpu.lost = 1; return HW_LOST; }
   gpu.resets++;
   gpu.slot = gpu.rptr = gpu.wptr = gpu.marker = gpu.busy = gpu.fault = gpu.hang = gpu.lost = gpu.marker_lag = 0;
   c->wptr = 0;
   return HW_OK;
}

#ifdef GW_DDR_VOTE
struct hw_ddr hw_ddr = {.set = 2};
static uint32_t votes, voted;
static enum hw_result vote_result;
static int vote_locked(void);
static int vote_sets; /* the fake GMU keeps the level */
static uint32_t stops;
int hw_stop(int test) { CHECK(!test && gpu.contained && gpu.lost && !vote_locked()); stops++; return 1; }
enum hw_result hw_ddr_vote(uint32_t index)
{
   CHECK(!gpu.busy && !gpu.slot && !gpu.lost && !vote_locked()); /* idle, parked, no spin lock */
   votes++; voted = index;
   if (vote_sets) hw_ddr.set = index;
   return vote_result;
}
#endif

/* ---- dxgkrnl ---- */
static struct { int what; uint32_t fence, last; } told[4096];
static uint32_t ntold;
static int locked, deaf;
static uint64_t ticks;
static int looks;
uint64_t hw_now(void) { return ticks; }
void hw_early(struct hw_info *h) { CHECK(h == &info && !locked && gpu.busy); looks++; }
static struct ex x;
static struct gg_ib store[EX_FIFO][GG_MAX_IBS];

static void lock(void) { CHECK(!locked); locked = 1; }
static void unlock(void) { CHECK(locked); CHECK(!x.lost || !gpu.busy || gpu.contained); locked = 0; }
static int notify(enum ex_notify what, uint32_t fence, uint32_t last)
{
   CHECK(locked);
   CHECK(gpu.slot == 0 && !gpu.busy); /* parked before any report */
   if (deaf) return 0;
   told[ntold].what = what; told[ntold].fence = fence; told[ntold++].last = last;
   return 1;
}
static uint32_t checks[3];
static void check(int after, uint32_t fence, const struct gg_ib *ibs, uint32_t count)
{
   CHECK(!locked && !!gpu.busy == (after == 2) && gpu.slot);
   CHECK(fence == x.fifo[x.head % EX_FIFO].fence && ibs == x.ibs[x.head % EX_FIFO] && count);
   checks[after]++;
   CHECK(checks[0] >= checks[1]);
}
#ifdef GW_DDR_VOTE
static int vote_locked(void) { return locked; }
#endif
static uint64_t clock_now;
static uint64_t qpc(void) { return ++clock_now; }
static const struct ex_os os = {lock, unlock, notify, check, qpc};

static void reset(void)
{
   memset(&gpu, 0, sizeof(gpu)); memset(&x, 0, sizeof(x));
   gpu.run_steps = 2;
   info = (struct hw_info){.ring = gpu.ring, .marker_iova = 0xc1010200};
   x.os = &os; x.hw = &info; x.ibs = store;
   ntold = 0; deaf = 0;
}
static struct gg_ib ib(uint32_t n) { return (struct gg_ib){(uint64_t)(n ^ 0x5a) << 32 | n << 12, n % 1000 + 1, 0}; }
static uint32_t job(uint32_t fence, uint32_t slot) { return (fence & 0xfff) << 6 | slot; }
static void run(uint32_t fence, uint32_t slot)
{
   struct gg_ib one = ib(job(fence, slot));
   ex_submit(&x, EX_RUN, fence, slot, &one, 1, (struct ex_ticket){0});
}
static void drain(void) { for (int i = 0; i < 10000 && ex_step(&x) == EX_POLL; i++); }
static int is(uint32_t i, int what, uint32_t fence, uint32_t last) { return i < ntold && told[i].what == what && told[i].fence == fence && told[i].last == last; }

static void copies(void)
{
   reset();
   run(17, 1);
   CHECK(ex_step(&x) == EX_POLL);
   CHECK(ex_request(&x) && ex_step(&x) == EX_POLL && ex_cancel_copy(&x));
   CHECK(ex_step(&x) == EX_SLEEP && ntold == 1);
   CHECK(ex_request(&x));
   run(18, 2);
   CHECK(ex_step(&x) == EX_COPY && !ex_cancel_copy(&x) && !locked && !gpu.busy);
   CHECK(x.last_completed == 17 && x.last_accepted == 18 && ntold == 1);
   ex_preempt(&x, 91);
   CHECK(ex_step(&x) == EX_SLEEP && ntold == 2 && is(1, EX_PREEMPTED, 91, 17));
   CHECK(ex_request(&x));
   ex_reset_begin(&x);
   CHECK(ex_step(&x) == EX_SLEEP && ex_cancel_copy(&x) && !ex_request(&x));
   CHECK(ex_reset_finish(&x));
   ex_restart(&x);
   CHECK(ex_request(&x) && ex_step(&x) == EX_COPY);
   ex_reset_begin(&x);
   CHECK(!ex_acked(&x) && !ex_request(&x));
   CHECK(ex_step(&x) == EX_SLEEP && ex_acked(&x) && ntold == 2);
   reset();
   x.lost = 1;
   CHECK(!ex_request(&x));
}

static void begin(void) { ex_reset_begin(&x); }
static void tagged(uint32_t f, uint64_t *done, uint64_t value, int replay)
{
   struct gg_ib one = ib(job(f, 1));
   ex_submit(&x, EX_RUN, f, 1, &one, 1, (struct ex_ticket){done, value, replay, 0});
}
static void replays(void)
{
   uint64_t a = 0, b = 0, next = 0x100000001ull;
   reset();
   tagged(1, &a, 1, 0);
   ex_step(&x);
   tagged(2, &a, 1, 1); /* accepted while the first is running */
   tagged(3, &b, 1, 1);
   CHECK(!a && !b);
   drain();
   CHECK(gpu.runs == 2 && a == 1 && b == 1 && is(1, EX_REPLAY, 2, 1) && is(2, EX_COMPLETED, 3, 3));
   tagged(4, &a, next, 0);
   ex_preempt(&x, 20); drain();
   CHECK(a == 1 && gpu.runs == 2);
   tagged(5, &a, next, 1); drain();
   CHECK(a == next && gpu.runs == 3);
   tagged(6, &a, 1, 1); tagged(7, &a, next, 0); drain();
   CHECK(gpu.runs == 4 && x.last_completed == 7);
   tagged(8, &a, next+1, 0);
   begin(); ex_step(&x); CHECK(ex_reset_finish(&x)); ex_restart(&x);
   tagged(9, &a, next+1, 1); drain();
   CHECK(gpu.runs == 5 && a == next+1);
   tagged(10, &a, next+2, 0); ex_step(&x);
   tagged(11, &a, next+2, 1);
   tagged(12, &a, next, 1);
   ex_forget(&x, &a); a = 0;
   drain();
   CHECK(!a && gpu.runs == 6 && x.last_completed == 12);
}
#ifdef GW_DDR_VOTE
static void ddr_votes(void)
{
   /* asked during a job, with more behind it: sent once, between the two */
   reset();
   gpu.run_steps = 3; run(1, 1); run(2, 1); ex_step(&x);
   ex_vote(&x, 3); ex_vote(&x, 4);
   CHECK(ex_step(&x) == EX_POLL && !votes);
   while (gpu.runs == 1) ex_step(&x);
   CHECK(votes == 1 && voted == 4 && ntold == 1 && gpu.runs == 2);
   drain();
   CHECK(votes == 1 && ntold == 2);
   /* the way back needs no job */
   ex_vote(&x, 2);
   CHECK(ex_step(&x) == EX_SLEEP && votes == 2 && voted == 2);
   /* not while the reset owns the hardware */
   ex_reset_begin(&x); ex_vote(&x, 4);
   CHECK(ex_step(&x) == EX_SLEEP && ex_acked(&x) && votes == 2);
   CHECK(ex_reset_finish(&x)); ex_vote(&x, 2); ex_restart(&x); drain();
   CHECK(votes == 3 && voted == 2);
   /* no answer: LOST, the job behind it is not started, the reset brings it back */
   stops = 0;
   vote_result = HW_LOST; ex_vote(&x, 4); run(3, 1); drain();
   CHECK(stops == 1 && votes == 4 && x.lost && gpu.runs == 2 && ntold == 2);
   ex_vote(&x, 2); drain(); CHECK(votes == 4);
   vote_result = HW_OK; ex_reset_begin(&x); ex_step(&x);
   CHECK(ex_reset_finish(&x) && !x.lost && votes == 4);
   ex_restart(&x); run(4, 1); drain();
   CHECK(votes == 5 && voted == 2 && ntold == 3);
   /* a waiting raise can be dropped, the way back not */
   reset(); votes = 0; ex_vote(&x, 4); ex_unvote(&x); ex_step(&x); CHECK(!votes);
   ex_vote(&x, 2); ex_unvote(&x); ex_step(&x); CHECK(votes == 1 && voted == 2);
   /* a raise decided before a reset is refused, however late it arrives; one decided after it counts */
   reset(); votes = 0;
   uint32_t seen = ex_vote_seen(&x);
   ex_reset_begin(&x); ex_step(&x); CHECK(ex_reset_finish(&x)); ex_vote_over(&x); ex_restart(&x);
   ex_raise(&x, 4, seen); ex_step(&x); CHECK(votes == 1 && voted == 2);
   ex_raise(&x, 4, ex_vote_seen(&x)); ex_step(&x); CHECK(votes == 2 && voted == 4);
   ex_raise(&x, 4, ex_vote_seen(&x)); ex_vote_over(&x); ex_step(&x); CHECK(votes == 3 && voted == 2); /* it was waiting */
   /* emergency: in the middle of an endless job, nothing is told and nothing follows */
   reset(); stops = 0;
   gpu.hang = 1; run(1, 1); run(2, 1); ex_step(&x);
   CHECK(ex_step(&x) == EX_POLL && !stops);
   hw_ddr.set = 5;
   ex_stop(&x);
   CHECK(ex_step(&x) == EX_SLEEP && stops == 1 && x.lost && !ntold && !ex_busy(&x, 0));
   drain(); CHECK(stops == 1 && gpu.runs == 1);
   /* also with the GPU idle, and when it is lost already */
   reset(); stops = 0; ex_stop(&x); CHECK(ex_step(&x) == EX_SLEEP && stops == 1 && x.lost);
   ex_stop(&x); CHECK(ex_step(&x) == EX_SLEEP && stops == 2);
   /* a reset owns the hardware: only acknowledged, the stop waits for its end */
   for (int back = 0; back < 2; back++) { /* back at 2 there is nothing left to stop */
      hw_ddr.set = 5; reset(); stops = 0; ex_reset_begin(&x); ex_stop(&x);
      CHECK(ex_step(&x) == EX_SLEEP && ex_acked(&x) && !stops && !x.lost);
      if (back) hw_ddr.set = 2;
      CHECK(ex_reset_finish(&x)); ex_restart(&x);
      CHECK(ex_step(&x) == EX_SLEEP && stops == !back && x.lost == !back);
   }
   reset(); stops = 0; ex_stop(&x); CHECK(ex_step(&x) == EX_SLEEP && !stops && !x.lost); /* asked for just after the reset */
   /* a reset that fails ends in the stop, but not while the executor may be on the hardware */
   reset(); stops = 0; gpu.dead = 1; gpu.hang = 1; run(1, 1); ex_step(&x); ex_reset_begin(&x);
   CHECK(!ex_reset_finish(&x) && !gpu.contained && !stops && !x.lost && ex_busy(&x, 1)); /* its pages stay taken */
   ex_step(&x); CHECK(ex_acked(&x) && gpu.runs == 1); /* an executor that comes back starts nothing */
   reset(); stops = 0; gpu.dead = 1; gpu.hang = 1; run(1, 1); ex_step(&x); ex_reset_begin(&x); ex_step(&x);
   CHECK(!ex_reset_finish(&x) && gpu.contained && stops == 1);
}
#endif
#ifdef GW_DDR_VOTE
/* Dynamic clock. hz 1000000: one tick is 1 us, and each look at the clock costs one more. */
static uint32_t auto_fence;
static void auto_on(void)
{
   reset(); votes = 0; vote_sets = 1; vote_result = HW_OK; hw_ddr.set = 2; x.gov.hz = 1000000;
   ex_vote(&x, EX_AUTO); ex_step(&x);
   CHECK(votes == 1 && voted == HW_345 && hw_ddr.set == HW_345 && x.gov.on);
}
/* Rounds of one job of us, then nothing for gap us. */
static void load(uint32_t rounds, uint32_t us, uint32_t gap)
{
   while (rounds--) {
      run(++auto_fence, 1); CHECK(ex_step(&x) == EX_POLL);
      uint32_t now = votes; clock_now += us;
      if (us > 1000) { gpu.left = 2; CHECK(ex_step(&x) == EX_POLL && votes == now); } /* never during a job */
      drain(); CHECK(!x.lost);
      clock_now += gap; ex_step(&x);
   }
}
static void auto_clock(void)
{
   /* idle: down after 1 s, not before; then nothing more to say */
   auto_on();
   for (int i = 0; i < 9; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 1);
   for (int i = 0; i < 2; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 2 && voted == HW_295);
   for (int i = 0; i < 50; i++) { clock_now += 1000000; ex_step(&x); }
   CHECK(votes == 2);
   /* load: up after 0.2 s, in more than one look; the idle time before it does not delay it */
   load(9, 10000, 100); CHECK(votes == 2);
   load(5, 10000, 100); CHECK(votes == 2);
   load(8, 10000, 100); CHECK(votes == 3 && voted == HW_345);
   load(500, 10000, 100); CHECK(votes == 3);
   /* one long job is enough */
   auto_on(); for (int i = 0; i < 11; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(voted == HW_295); load(1, 900000, 0); CHECK(votes == 3 && voted == HW_345);
   /* 30 %: whatever the level is, it stays. A steady load never swings */
   auto_on(); load(500, 3000, 7000); CHECK(votes == 1);
   for (int i = 0; i < 11; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 2); load(500, 3000, 7000); CHECK(votes == 2);
   for (uint32_t busy = 0; busy <= 100; busy += 5) { /* the same work takes 345 / 295 of the time at 295 */
      auto_on();
      for (int i = 0; i < 1000; i++) { uint32_t us = busy * 100 * (hw_ddr.set == HW_295 ? 345 : 295) / 345; if (us) load(1, us, us < 10000 ? 10000 - us : 0); else { clock_now += 10000; ex_step(&x); } }
      CHECK(votes <= 2);
   }
   /* quiet and busy in turn, as bad as it gets: at most 2 votes in 1.2 s */
   auto_on();
   uint64_t from = clock_now;
   while (clock_now - from < 60000000) if (hw_ddr.set == HW_295) load(1, 100000, 0); else { clock_now += 100000; ex_step(&x); }
   CHECK(votes > 20 && votes <= 101);
   /* a pause under 1 s is no reason */
   auto_on(); for (int i = 0; i < 20; i++) { load(20, 10000, 0); for (int k = 0; k < 8; k++) { clock_now += 100000; ex_step(&x); } }
   CHECK(votes == 1);
   /* display copies count */
   auto_on(); for (int i = 0; i < 50; i++) { ex_began(&x); clock_now += 40000; ex_ended(&x); clock_now += 60000; ex_step(&x); }
   CHECK(votes == 1);
   /* the end: any other vote, from either level, for good */
   for (int slow = 0; slow < 2; slow++) {
      auto_on(); if (slow) for (int i = 0; i < 11; i++) { clock_now += 100000; ex_step(&x); }
      CHECK(hw_ddr.set == (slow ? HW_295 : HW_345));
      uint32_t n = votes; ex_vote(&x, 2); ex_step(&x); CHECK(votes == n + 1 && voted == 2 && !x.gov.on);
      load(100, 10000, 0); for (int i = 0; i < 50; i++) { clock_now += 100000; ex_step(&x); }
      CHECK(votes == n + 1);
   }
   /* a recovery that went back to 2 behind it, or a first vote refused: off */
   auto_on(); hw_ddr.set = 2; for (int i = 0; i < 50; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 1 && !x.gov.on);
   /* a reset takes it back, in the middle of a job too */
   auto_on(); gpu.hang = 1; run(1, 1); ex_step(&x); ex_reset_begin(&x); ex_step(&x); CHECK(ex_reset_finish(&x)); hw_ddr.set = 2; ex_vote_over(&x); ex_restart(&x);
   for (int i = 0; i < 50; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 2 && voted == 2 && !x.gov.on && !x.lost);
   /* the GMU does not answer a change: no job after it */
   auto_on(); stops = 0; vote_result = HW_LOST; for (int i = 0; i < 11; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(stops == 1 && x.lost && votes == 2); run(2, 1); drain(); CHECK(!gpu.runs && votes == 2);
   vote_result = HW_OK;
   /* the normal state: starts by itself, only at level 2, and comes back after a trial of another level */
   reset(); votes = 0; hw_ddr.set = 2; x.gov.hz = 1000000; x.gov.wanted = 1;
   ex_step(&x); CHECK(votes == 1 && hw_ddr.set == HW_345 && x.gov.on);
   for (int i = 0; i < 11; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 2 && hw_ddr.set == HW_295);
   ex_vote(&x, 5); ex_step(&x); CHECK(votes == 3 && hw_ddr.set == 5 && !x.gov.on);
   load(50, 10000, 0); for (int i = 0; i < 50; i++) { clock_now += 100000; ex_step(&x); }
   CHECK(votes == 3 && hw_ddr.set == 5);
   ex_vote(&x, 2); ex_step(&x); CHECK(votes == 4 && hw_ddr.set == 2); ex_step(&x); CHECK(votes == 5 && hw_ddr.set == HW_345 && x.gov.on);
   ex_vote(&x, EX_AUTO); ex_unvote(&x); CHECK(x.vote == EX_AUTO); ex_step(&x); CHECK(x.gov.on && x.gov.wanted);
   stops = 0; ex_stop(&x); CHECK(!x.stop); /* 295 and 345 are no emergency */
   /* off for good after a reset, a recovery of a copy, or a GMU that says nothing: no loss, and no more votes */
   for (int how = 0; how < 3; how++) {
      reset(); votes = 0; hw_ddr.set = 2; hw_ddr.result = HW_DDR_ACK; x.gov.hz = 1000000; x.gov.wanted = 1; ex_step(&x); CHECK(votes == 1);
      if (!how) { ex_reset_begin(&x); ex_step(&x); CHECK(ex_reset_finish(&x)); ex_vote_over(&x); ex_restart(&x); }
      else if (how == 1) hw_ddr.set = 2;
      else { hw_ddr.result = HW_DDR_FAILED; for (int i = 0; i < 11; i++) { clock_now += 100000; ex_step(&x); } CHECK(votes == 2); }
      uint32_t n = votes + !how;
      load(100, 10000, 0); for (int i = 0; i < 50; i++) { clock_now += 100000; ex_step(&x); }
      CHECK(votes == n && !x.gov.on && !x.gov.wanted && !x.lost && !stops);
   }
   hw_ddr.result = HW_DDR_ACK; vote_sets = 0; hw_ddr.set = 2;
}
#endif
int main(void)
{
   uint32_t i, f;
   replays();
   copies();
   reset();
   ticks = 12000000;
   run(7, 2); ex_step(&x);
   ticks += 9999999; ex_step(&x);
   CHECK(!looks);
   drain();
   gpu.hang = 1;
   run(8, 3); ex_step(&x);
   ticks += 10000000; ex_step(&x);
   CHECK(looks == 1 && checks[2] == 1);
   ticks += 2000000; ex_step(&x);
   CHECK(looks == 1 && checks[2] == 1);
   gpu.hang = 0; drain();
   gpu.hang = 1;
   run(9, 2); ex_step(&x);
   ex_preempt(&x, 55);
   ticks += 11000000; ex_step(&x);
   CHECK(looks == 2 && !x.lost && x.running && x.preempts);
   ex_reset_begin(&x);
   CHECK(ex_step(&x) == EX_SLEEP && looks == 2 && ex_reset_finish(&x));

   /* T1: OS IDs wrap, our token wraps and never publishes 0, order kept, FIFO index wraps too */
   reset();
   x.token = 0xfffffffd; x.head = x.tail = 0xfffffffe;
   for (i = 0, f = 0xfffffffc; i < 200; i++, f++) {
      run(f, 1 + i % 3);
      if (i % 3 == 2) drain();
   }
   drain();
   CHECK(ntold == 200 && gpu.runs == 200 && !x.lost);
   for (i = 0, f = 0xfffffffc; i < 200; i++, f++)
      CHECK(is(i, EX_COMPLETED, f, f) && gpu.ran[i] == 1 + i % 3 && gpu.ib_ran[i] == job(f, 1 + i % 3));

   /* T15: 256 IBs per job, many ring wraps */
   reset();
   static struct gg_ib many[GG_MAX_IBS];
   for (i = 0; i < GG_MAX_IBS; i++) many[i] = ib(i + 1);
   for (i = 1; i <= 100; i++) { ex_submit(&x, EX_RUN, i, 1, many, GG_MAX_IBS, (struct ex_ticket){0}); drain(); }
   CHECK(ntold == 100 && gpu.ibs == 100 * GG_MAX_IBS);
   for (i = 0; i < 256; i++) CHECK(gpu.ib_ran[(gpu.ibs - 256 + i) % 256] == GG_MAX_IBS - 255 + i);

   /* FIFO overflow is LOST, never silent */
   reset();
   for (i = 1; i <= EX_FIFO; i++) run(i, 1);
   CHECK(!x.lost);
   run(i, 1);
   CHECK(x.lost && ex_step(&x) == EX_SLEEP && !ntold);
   reset();
   for (i = 0; i < EX_PREEMPTS; i++) ex_preempt(&x, i + 1);
   CHECK(!x.lost);
   ex_preempt(&x, i + 1);
   CHECK(x.lost && x.preempts == EX_PREEMPTS);

   /* T2: preempt idle, running, queued, twice; removed entries never run and come back */
   reset();
   ex_preempt(&x, 100); ex_step(&x);
   CHECK(ntold == 1 && is(0, EX_PREEMPTED, 100, 0));
   for (i = 1; i <= 5; i++) run(i, 1);
   CHECK(ex_step(&x) == EX_POLL);
   ex_preempt(&x, 101);
   run(6, 2); /* accepted after the request: stays */
   drain();
   CHECK(ntold == 4 && is(1, EX_COMPLETED, 1, 1) && is(2, EX_PREEMPTED, 101, 1) && is(3, EX_COMPLETED, 6, 6));
   CHECK(gpu.runs == 2 && gpu.ran[1] == 2);
   for (i = 7; i <= 8; i++) run(i, 1);
   ex_preempt(&x, 102); ex_preempt(&x, 103);
   drain();
   CHECK(ntold == 6 && is(4, EX_PREEMPTED, 102, 6) && is(5, EX_PREEMPTED, 103, 6) && gpu.runs == 2);
   run(7, 1); drain(); /* a paging packet returns with its old ID */
   CHECK(is(6, EX_COMPLETED, 7, 7));

   /* T5: rejected and empty entries retire in order; a preemption counts leading rejected ones only */
   reset();
   struct ex_ticket none = {0};
   run(1, 1); ex_submit(&x, EX_REJECTED, 2, 1, NULL, 0, none); ex_submit(&x, EX_EMPTY, 3, 1, NULL, 0, none); run(4, 1);
   ex_submit(&x, EX_REJECTED, 5, 1, NULL, 0, none);
   drain();
   CHECK(ntold == 3 && is(0, EX_COMPLETED, 1, 1) && is(1, EX_COMPLETED, 3, 3) && is(2, EX_COMPLETED, 4, 4) && x.last_completed == 5);
   ex_submit(&x, EX_REJECTED, 6, 1, NULL, 0, none); run(7, 1); ex_submit(&x, EX_REJECTED, 8, 1, NULL, 0, none);
   ex_preempt(&x, 50); drain();
   CHECK(ntold == 4 && is(3, EX_PREEMPTED, 50, 6) && gpu.runs == 2);

   /* T6: forged marker while busy retires nothing; late marker is waited for, a missing one is LOST */
   reset();
   gpu.run_steps = 20; run(1, 1); ex_step(&x);
   gpu.marker = x.token;
   for (i = 0; i < 5; i++) CHECK(ex_step(&x) == EX_POLL && !ntold && ex_busy(&x, 1) && !ex_busy(&x, 2) && ex_busy(&x, 0));
   drain();
   CHECK(ntold == 1 && !ex_busy(&x, 0));
   gpu.run_steps = 1; gpu.marker_lag = 10; run(2, 1); drain();
   CHECK(ntold == 2 && !x.lost);
   for (i = 0; i < EX_MARKER_POLLS; i++) { gpu.marker_lag = 3; run(3 + i, 1); drain(); } /* the limit is per job */
   CHECK(ntold == 2 + EX_MARKER_POLLS && !x.lost);
   gpu.marker_lag = 1000000; run(3 + i, 1); drain();
   CHECK(ntold == 2 + EX_MARKER_POLLS && x.lost);

   /* T7: fault with the marker written: nothing completes, reset fails */
   reset();
   gpu.dead = 1; gpu.run_steps = 1; run(1, 1); ex_step(&x); gpu.fault = 1; drain();
   CHECK(!ntold && x.lost && x.running && !ex_busy(&x, 1) && gpu.contained); /* nobody waits for a lost GPU: it lost its pages first */
   ex_reset_begin(&x); ex_step(&x);
   CHECK(ex_acked(&x) && !ex_reset_finish(&x) && gpu.contained);
   run(2, 1); ex_restart(&x); CHECK(x.lost); drain();
   CHECK(!ntold && gpu.runs == 1); /* accepted, never run, never reported */

   /* T7b: a waiter gives up on a hung job: contained before its pages are free, never completed, a reset recovers. Only that job. */
   reset();
   gpu.run_steps = 1; run(1, 1); ex_step(&x); uint32_t old = x.head; drain(); CHECK(ntold == 1);
   gpu.run_steps = 5; run(2, 1); ex_step(&x); ex_abandon(&x, old); drain(); CHECK(ntold == 2 && !x.lost && !gpu.contained); /* too late: job 1 is done */
   run(3, 1); ex_step(&x); ex_abandon(&x, x.head); gpu.busy = 0; gpu.marker = x.token; drain(); CHECK(ntold == 3 && !x.lost); /* done at the last moment */
   run(4, 1); ex_step(&x); drain(); CHECK(ntold == 4 && !x.lost && !gpu.contained); /* the request died with its job */
   run(5, 1); ex_step(&x); gpu.hang = 1; ex_abandon(&x, x.head); CHECK(ex_busy(&x, 1));
   CHECK(ex_step(&x) == EX_SLEEP && x.lost && gpu.contained && !ex_busy(&x, 1) && ntold == 4);
   ex_reset_begin(&x); ex_step(&x); CHECK(ex_reset_finish(&x) && gpu.resets == 1 && !x.lost);
   ex_restart(&x); gpu.contained = 0; run(6, 1); drain(); CHECK(ntold == 5 && !x.lost && !gpu.contained);

   /* T8: missed wake-up, GPU idle and clean: the reset is real and work continues */
   reset();
   gpu.run_steps = 1; run(1, 1); ex_step(&x); run(2, 1); ex_preempt(&x, 60);
   CHECK(ex_busy(&x, 1)); ex_reset_begin(&x); CHECK(!ex_acked(&x) && ex_busy(&x, 1)); CHECK(ex_step(&x) == EX_SLEEP && ex_acked(&x) && ex_busy(&x, 1));
   CHECK(ex_reset_finish(&x) && !ex_busy(&x, 1) && gpu.slot == 0 && !gpu.contained && !gpu.resets && x.last_completed == 2 && !ntold);
   CHECK(ex_step(&x) == EX_SLEEP);
   ex_restart(&x); run(3, 2); drain();
   CHECK(ntold == 1 && is(0, EX_COMPLETED, 3, 3));
   ex_reset_begin(&x); CHECK(!ex_acked(&x) && !ex_reset_finish(&x)); /* an old acknowledgement does not count */

   /* T9: hung, no acknowledgement, marker missing though idle: never success without a reset */
   reset();
   gpu.dead = 1;
   run(1, 1); ex_step(&x); gpu.hang = 1; ex_reset_begin(&x); ex_step(&x);
   CHECK(!ex_reset_finish(&x) && gpu.contained && x.lost);
   reset();
   ex_reset_begin(&x);
#ifdef GW_DDR_VOTE
   CHECK(!ex_reset_finish(&x) && !gpu.contained && !gpu.resets);
#else
   CHECK(!ex_reset_finish(&x) && gpu.contained && !gpu.resets); /* the executor may be on the hardware */
#endif
   reset();
   gpu.dead = 1; gpu.run_steps = 1; gpu.marker_lag = 1000000; run(1, 1); ex_step(&x); ex_reset_begin(&x); ex_step(&x);
   CHECK(!ex_reset_finish(&x) && gpu.contained);

   /* T10: hung job, then a lost GPU: the reset drops everything accepted, reports nothing, and new work runs */
   reset();
   run(1, 1); drain(); run(2, 1); ex_step(&x); gpu.hang = 1; ex_step(&x);
   run(3, 2); ex_preempt(&x, 70);
   ex_reset_begin(&x); ex_step(&x);
   CHECK(ex_reset_finish(&x) && gpu.resets == 1 && !x.lost && !ex_busy(&x, 0) && x.last_completed == 3 && ntold == 1 && gpu.runs == 2);
   CHECK(ex_step(&x) == EX_SLEEP && ntold == 1);
   ex_restart(&x); run(4, 2); drain();
   CHECK(ntold == 2 && is(1, EX_COMPLETED, 4, 4) && gpu.ib_ran[gpu.ibs - 1] == job(4, 2));
   run(5, 1); ex_step(&x); gpu.fault = 1; drain();
   CHECK(x.lost && ntold == 2);
   run(6, 1); drain(); /* arrives after the loss: not run, but the OS counts it */
   ex_reset_begin(&x); ex_step(&x);
   CHECK(ex_reset_finish(&x) && gpu.resets == 2 && !x.lost && x.last_completed == 6 && ntold == 2);
   ex_restart(&x); ex_preempt(&x, 71); run(7, 1); drain();
   CHECK(ntold == 4 && is(2, EX_PREEMPTED, 71, 6) && is(3, EX_COMPLETED, 7, 7) && gpu.runs == 5);

   /* T11: a reset that begins while a job finishes: the next job does not start, and an idle GPU is not reset */
   reset();
   gpu.run_steps = 1; run(1, 1); ex_step(&x); run(2, 1); gpu.busy = 0; gpu.marker = x.token; in_gate = begin; ex_step(&x);
   CHECK(ntold == 1 && gpu.runs == 1 && ex_step(&x) == EX_SLEEP && ex_acked(&x));
   CHECK(ex_reset_finish(&x) && !gpu.resets && x.last_completed == 2);
   ex_restart(&x); run(3, 1); drain(); CHECK(ntold == 2 && gpu.runs == 2);

   /* dxgkrnl cannot be told; root cannot be installed */
   reset();
   run(1, 1); deaf = 1; drain();
   CHECK(x.lost && !x.last_completed);
   reset();
   gpu.refuse_install = 1; run(1, 1); drain();
   CHECK(x.lost && !gpu.runs);
   /* Timing: off leaves the envelope alone; on records each GPU job in order, with the two CP counter reads */
   static struct ex_times times;
   static uint64_t stamps[2] = {100, 200};
   reset();
   run(1, 1); drain();
   uint32_t plain = gpu.wptr;
   reset();
   info.stamps = stamps; run(1, 1); drain();
   CHECK(gpu.wptr == plain && !times.n);
   reset();
   info.stamps = stamps; x.times = &times; run(1, 1); run(2, 1); drain();
   CHECK(times.n == 2 && gpu.wptr == 2 * (plain + 9));
   const struct ex_time *t = &times.e[1];
   CHECK(t->fence == 2 && t->depth == 1 && times.e[0].depth == 2 && t->gpu[0] == 100 && t->gpu[1] == 200);
   CHECK(t->queued && t->queued < t->start && t->start < t->installed && t->installed < t->published && t->published < t->unseen);
   CHECK(t->unseen < t->seen && t->seen <= t->noticed && t->noticed < t->parked && t->parked < t->notified);
   reset();
   x.times = &times; run(3, 1); drain();
   CHECK(times.n == 3 && gpu.wptr == plain); /* no stamp memory: no extra packets */
#ifdef GW_DDR_VOTE
   ddr_votes();
   auto_clock();
#endif
   puts("EXEC PASS");
   return 0;
}
