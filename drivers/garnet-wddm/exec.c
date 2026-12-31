#include "exec.h"
#include "../garnet-gpu/core.h"

#define PREFIX 4u
static const uint32_t prefix[PREFIX] = {0x70970001, 0x08000001, 0x70460001, 0x33}; /* thread BR, CACHE_INVALIDATE7: the caches are virtual (M3d) */

static void lose(struct ex *x) { x->lost = 1; }
static uint64_t stamp(const struct ex *x) { return x->times ? x->os->clock() : 0; }

void ex_submit(struct ex *x, enum ex_kind kind, uint32_t fence, uint32_t slot, const struct gg_ib *ibs, uint32_t count, struct ex_ticket ticket)
{
   x->os->lock();
   if (x->tail - x->head == EX_FIFO || count > GG_MAX_IBS)
      lose(x); /* cannot wait here and cannot refuse: TDR reports it */
   if (!x->lost) {
      uint32_t at = x->tail % EX_FIFO;
      x->fifo[at] = (struct ex_entry){fence, kind, slot, count, ticket};
      x->queued[at] = stamp(x);
      for (uint32_t i = 0; i < count; i++)
         x->ibs[at][i] = ibs[i];
      x->tail++;
   }
   x->last_accepted = fence; /* also when LOST: a reset counts it as done */
   x->os->unlock();
}

/* Only the FIFO under the executor lock may follow a context pointer. */
void ex_forget(struct ex *x, uint64_t *completed)
{
   x->os->lock();
   uint64_t done = *completed;
   /* A follower can reach dispatch only if the running head succeeds. */
   const struct ex_ticket *head = &x->fifo[x->head % EX_FIFO].ticket;
   if (x->running && head->completed == completed && head->value > done)
      done = head->value;
   for (uint32_t i = x->head; i != x->tail; i++) {
      struct ex_ticket *t = &x->fifo[i % EX_FIFO].ticket;
      if (t->completed == completed) {
         t->replay = t->replay && t->value <= done;
         t->completed = 0;
      }
   }
   x->os->unlock();
}

void ex_preempt(struct ex *x, uint32_t fence)
{
   x->os->lock();
   if (x->preempts == EX_PREEMPTS)
      lose(x);
   if (!x->lost) {
      x->preempt[x->preempts].fence = fence;
      x->preempt[x->preempts++].tail = x->tail;
   }
   x->os->unlock();
}

int ex_busy(struct ex *x, uint32_t slot)
{
   x->os->lock();
   int busy = x->running && !x->lost && (!slot || x->fifo[x->head % EX_FIFO].slot == slot);
   x->os->unlock();
   return busy;
}

void ex_abandon(struct ex *x, uint32_t head)
{
   x->os->lock();
   if (x->running && !x->lost && x->head == head)
      x->abandon = 1;
   x->os->unlock();
}

/* Under the lock. The head entry is done. */
static void retire(struct ex *x)
{
   const struct ex_entry *e = &x->fifo[x->head % EX_FIFO];

   const struct ex_ticket *t = &e->ticket;
   if (x->running && t->completed && t->value > *t->completed)
      *t->completed = t->value;
   int skip = e->kind == EX_RUN && !x->running;
   if (e->kind != EX_REJECTED && !x->os->notify(skip ? EX_REPLAY : EX_COMPLETED, e->fence, skip ? (uint32_t)t->value : e->fence)) {
      lose(x);
      return;
   }
   if (x->times && x->running) {
      x->now.notified = stamp(x);
      x->times->e[x->times->n % EX_TIMES] = x->now;
      x->times->n++;
   }
   x->last_completed = e->fence;
#ifdef GW_DISPLAY
   x->hw->job.ibs = 0;
#endif
   x->running = x->abandon = 0;
   x->head++;
}

/* Under the lock, nothing running: answer preemptions. Removed entries come back from the OS. */
static void answer_preempts(struct ex *x)
{
   for (uint32_t i = 0; i < x->preempts && !x->lost; i++) {
      while (x->head != x->preempt[i].tail && x->fifo[x->head % EX_FIFO].kind == EX_REJECTED)
         retire(x);
      if (!x->os->notify(EX_PREEMPTED, x->preempt[i].fence, x->last_completed))
         lose(x);
      else if ((int32_t)(x->preempt[i].tail - x->head) > 0)
         x->head = x->preempt[i].tail;
   }
   x->preempts = 0;
}

#ifdef GW_DDR_VOTE
void ex_began(struct ex *x)
{
   if (x->gov.on)
      x->gov.began = x->os->clock();
}
void ex_ended(struct ex *x)
{
   if (x->gov.on)
      x->gov.busy += x->os->clock() - x->gov.began;
}
/* Under the lock, nothing running. The level to ask for now, 0 = none. EX_AUTO: windows of 0.1 s or more; up at 50 % for 0.2 s, down under 20 % for 1 s.
 * So at most 2 votes in 1.2 s, and no steady load swings: 50 % at 295 MHz is 43 % at 345. */
static uint32_t next_vote(struct ex *x)
{
   struct ex_gov *g = &x->gov;
   uint32_t index = x->vote;
   x->vote = 0;
   if (!index && g->wanted && !g->on && hw_ddr.set == 2)
      index = EX_AUTO;
   if (index) {
      *g = (struct ex_gov){.wanted = g->wanted, .on = index == EX_AUTO, .hz = g->hz};
      if (g->on)
         g->at = x->os->clock();
      return g->on ? HW_345 : index;
   }
   if (g->on && hw_ddr.set != HW_295 && hw_ddr.set != HW_345) /* the first vote was refused, or a recovery went back to 2 */
      g->on = g->wanted = 0;
   if (!g->on)
      return 0;
   int slow = hw_ddr.set == HW_295;
   uint64_t now = x->os->clock(), window = now - g->at;
   if (window < g->hz / 10)
      return 0;
   uint64_t load = g->busy * 100 / window;
   g->held = (slow ? load >= 50 : load < 20) ? g->held + window : 0;
   g->at = now;
   g->busy = 0;
   if (g->held < (slow ? g->hz / 5 : g->hz))
      return 0;
   g->held = 0;
   return slow ? HW_345 : HW_295;
}
#endif

/* The whole ring is free: the GPU was idle at the last gate. */
static int start(struct ex *x, const struct ex_entry *e, const struct gg_ib *ibs)
{
   uint32_t at, wptr = x->hw->wptr;
   uint64_t at_gpu = x->times && x->hw->stamps ? x->hw->marker_iova + 16 : 0;

   if (hw_install(e->slot) != HW_OK || gg_ring_reserve(x->hw->ring, wptr, &wptr, PREFIX + e->count * 4 + 5 + (at_gpu ? 9 : 0), &at))
      return 0;
   x->now.installed = stamp(x);
   if (x->os->check)
      x->os->check(0, e->fence, ibs, e->count);
   if (!++x->token)
      x->token++; /* 0 is the reset value of the marker */
   volatile uint32_t *p = x->hw->ring + at;
   for (uint32_t i = 0; i < PREFIX; i++)
      *p++ = prefix[i];
   if (at_gpu) { /* CP_REG_TO_MEM, 64 bit CP_ALWAYS_ON_COUNTER */
      *p++ = gg_pkt7(0x3e, 3);
      *p++ = 0x980 | 2u << 18 | 1u << 30;
      *p++ = (uint32_t)at_gpu;
      *p++ = (uint32_t)(at_gpu >> 32);
   }
   for (uint32_t i = 0; i < e->count; i++) {
      *p++ = gg_pkt7(0x3f, 3); /* CP_INDIRECT_BUFFER_PFE */
      *p++ = (uint32_t)ibs[i].iova;
      *p++ = (uint32_t)(ibs[i].iova >> 32);
      *p++ = ibs[i].dwords;
   }
   *p++ = gg_pkt7(0x46, 4); /* CP_EVENT_WRITE CACHE_CLEAN with timestamp, no interrupt */
   *p++ = 0x08000031;
   *p++ = (uint32_t)x->hw->marker_iova;
   *p++ = (uint32_t)(x->hw->marker_iova >> 32);
   *p++ = x->token;
   if (at_gpu) { /* after the job: wait for idle, then the counter again. The CPU reads both once the GPU is idle. */
      *p++ = gg_pkt7(0x26, 0);
      *p++ = gg_pkt7(0x3e, 3);
      *p++ = 0x980 | 2u << 18 | 1u << 30;
      *p++ = (uint32_t)(at_gpu + 8);
      *p++ = (uint32_t)((at_gpu + 8) >> 32);
   }
   x->hw->wptr = wptr;
   x->idle_polls = 0;
#ifdef GW_DDR_VOTE
   ex_began(x);
#endif
   int ok = hw_publish(wptr) == HW_OK;
   x->now.published = stamp(x);
   return ok;
}

#ifdef GW_DISPLAY
int ex_request(struct ex *x)
{
   x->os->lock();
   int ok = !x->lost && !x->resetting && !x->copy;
   if (ok)
      x->copy = 1;
   x->os->unlock();
   return ok;
}

int ex_cancel_copy(struct ex *x)
{
   x->os->lock();
   int pending = x->copy;
   x->copy = 0;
   x->os->unlock();
   return pending;
}
#endif

#ifdef GW_DDR_VOTE
void ex_vote(struct ex *x, uint32_t index)
{
   x->os->lock();
   x->vote = index;
   x->os->unlock();
}
uint32_t ex_vote_seen(struct ex *x)
{
   x->os->lock();
   uint32_t seen = x->votes_over;
   x->os->unlock();
   return seen;
}
void ex_raise(struct ex *x, uint32_t index, uint32_t seen)
{
   x->os->lock();
   x->vote = seen == x->votes_over ? index : 2;
   x->os->unlock();
}
void ex_vote_over(struct ex *x)
{
   x->os->lock();
   x->votes_over++;
   x->vote = 2;
   x->gov.wanted = 0; /* the change of clock may be what hung it */
   x->os->unlock();
}
void ex_unvote(struct ex *x)
{
   x->os->lock();
   if (x->vote > 2 && x->vote <= 5)
      x->vote = 0;
   x->os->unlock();
}
void ex_stop(struct ex *x)
{
   x->os->lock();
   x->stop = hw_ddr_high(); /* a reset may have proven 2 since the guard looked */
   x->os->unlock();
}
#endif

enum ex_next ex_step(struct ex *x)
{
   x->os->lock();
   if (x->resetting)
      x->acked = 1;
#ifdef GW_DDR_VOTE
   else if (x->stop) { /* also when lost: its last job may still run. A reset that begins now waits for the next step. */
      x->stop = 0;
      x->os->unlock();
      hw_contain();
      hw_stop(0);
      x->os->lock();
      lose(x);
   }
#endif
   if (x->resetting || x->lost) {
      x->os->unlock();
      return EX_SLEEP;
   }
   if (x->running) {
      int abandon = x->abandon;
      x->os->unlock();
      if (x->times && !x->now.seen) {
         uint64_t t = stamp(x);
         if (hw_marker() == x->token)
            x->now.seen = stamp(x);
         else
            x->now.unseen = t;
      }
      /* The marker is a hint, a client can write it. Idle and clean gates decide. */
      enum hw_result r = hw_gate();
      if (r == HW_BUSY && !abandon) {
#ifdef GW_DISPLAY
         struct hw_job *j = &x->hw->job;
         if (!j->looked && hw_now() - j->started >= 10000000) {
            x->os->lock();
            int take = !x->lost && !x->resetting;
            x->os->unlock();
            if (take) { /* Preemption waits for this job; reset waits for ack. */
               j->looked = 1;
               hw_early(x->hw);
               if (x->os->check)
                  x->os->check(2, j->fence, j->ibs, j->count);
            }
         }
#endif
         return EX_POLL;
      }
      if (r == HW_OK && hw_marker() != x->token && ++x->idle_polls < EX_MARKER_POLLS)
         return EX_POLL;
#ifdef GW_DDR_VOTE
      ex_ended(x);
#endif
      x->now.noticed = stamp(x);
      if (!x->now.seen) /* the marker landed during the gate */
         x->now.seen = x->now.noticed;
      if (r == HW_OK && x->os->check) {
         const struct ex_entry *e = &x->fifo[x->head % EX_FIFO];
         x->os->check(1, e->fence, x->ibs[x->head % EX_FIFO], e->count);
      }
      /* Parked first: once the OS hears of the fence it may free the pages. */
      int done = r == HW_OK && hw_marker() == x->token && hw_park() == HW_OK;
      x->now.parked = stamp(x);
      if (done && x->times && x->hw->stamps) {
         x->now.gpu[0] = x->hw->stamps[0];
         x->now.gpu[1] = x->hw->stamps[1];
      }
      if (!done)
         hw_contain(); /* before ex_busy lets go of its pages: the job may still be running (HUPCF) */
      x->os->lock();
      if (done)
         retire(x);
      else
         lose(x);
   }
   if (!x->lost && x->preempts)
      answer_preempts(x);
#ifdef GW_DDR_VOTE
   uint32_t index = !x->lost && !x->resetting ? next_vote(x) : 0;
   if (index) { /* idle and parked; a reset that begins now waits for the next ex_step */
      x->os->unlock();
      enum hw_result voted = hw_ddr_vote(index);
      if (voted != HW_OK) { /* no job after a level nobody can prove */
         hw_contain();
         hw_stop(0);
      }
      x->os->lock();
      if (hw_ddr.result != HW_DDR_ACK) /* no vote will be sent again */
         x->gov.on = x->gov.wanted = 0;
      if (voted != HW_OK)
         lose(x);
   }
#endif
#ifdef GW_DISPLAY
   if (!x->lost && !x->resetting && x->copy) {
      x->copy = 0;
      x->os->unlock();
      return EX_COPY;
   }
#endif
   while (!x->lost && !x->resetting /* it can begin during the gates above */ && !x->running && x->head != x->tail) {
      struct ex_entry e = x->fifo[x->head % EX_FIFO];
      if (e.kind != EX_RUN || (e.ticket.replay && (!e.ticket.completed || e.ticket.value <= *e.ticket.completed))) {
         retire(x);
         continue;
      }
      x->running = 1; /* from here on page tables of this slot are in use */
      if (x->times)
         x->now = (struct ex_time){.queued = x->queued[x->head % EX_FIFO], .start = stamp(x), .fence = e.fence, .depth = x->tail - x->head};
      x->os->unlock();
      int ok = start(x, &e, x->ibs[x->head % EX_FIFO]);
#ifdef GW_DISPLAY
      if (ok)
         x->hw->job = (struct hw_job){hw_now(), x->ibs[x->head % EX_FIFO], e.count, e.fence, e.slot, x->token, 0};
#endif
      x->os->lock();
      if (!ok)
         lose(x);
   }
   enum ex_next next = x->running && !x->lost ? EX_POLL : EX_SLEEP;
#ifdef GW_IFPC_A
   int drop = next == EX_SLEEP && !x->lost && !x->resetting;
#endif
   x->os->unlock();
#ifdef GW_IFPC_A
   /* Reset cannot own hardware until the next ex_step acknowledges it. */
   extern void hw_idle_drop(void);
   if (drop) hw_idle_drop();
#endif
   return next;
}

void ex_reset_begin(struct ex *x)
{
   x->os->lock();
   x->acked = 0;
   x->resetting = 1;
   x->os->unlock();
}

int ex_acked(struct ex *x)
{
   x->os->lock();
   int a = x->acked;
   x->os->unlock();
   return a;
}

int ex_reset_finish(struct ex *x)
{
   int acked = ex_acked(x); /* without it the executor may still be on the hardware */
#ifdef GW_DDR_VOTE
   if (!acked) /* no register, no power, and no page given back: a stop screen follows (0x116) */
      return 0;
#endif
   int ok = acked && !x->lost && hw_gate() == HW_OK && (!x->running || hw_marker() == x->token) && hw_park() == HW_OK;

   if (!ok && acked)
      ok = hw_recover(x->hw) == HW_OK;
   if (!ok)
      hw_contain();
#ifdef GW_DDR_VOTE
   if (!ok)
      hw_stop(0); /* a stop screen follows and may stay for hours */
#endif
   x->os->lock();
   if (ok) {
      x->last_completed = x->last_accepted;
      x->head = x->tail;
#ifdef GW_DISPLAY
      x->hw->job.ibs = 0;
#endif
      x->running = x->abandon = 0;
      x->preempts = 0;
      x->lost = 0;
#ifdef GW_DDR_VOTE
      if (!hw_ddr_high()) /* the reset did what the stop was asked for */
         x->stop = 0;
#endif
   } else
      lose(x);
   x->os->unlock();
   return ok;
}

void ex_restart(struct ex *x)
{
   x->os->lock();
   if (!x->lost)
      x->resetting = 0;
   x->os->unlock();
}
