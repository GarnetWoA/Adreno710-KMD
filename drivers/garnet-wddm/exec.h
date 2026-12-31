/* Submission FIFO, fences, preemption and reset of the single 3D node. Portable: the OS side is struct ex_os, the GPU side is hw.h.
 * Design: collect/2026-12-23-wddm-exec/DESIGN.md sections 4, 6 and 7, with its amendments. */
#ifndef GARNET_EXEC_H
#define GARNET_EXEC_H
#include "../garnet-gpu/hw.h"
#include "garnet_wddm_abi.h"

#define EX_FIFO 64u        /* HwQueuePacketCap is 8, so it never fills */
#define EX_PREEMPTS 4u
#define EX_MARKER_POLLS 1000u /* about 0.5 s; polls between "GPU idle" and "marker visible in memory" */

enum ex_kind { EX_RUN, EX_EMPTY /* no GPU work */, EX_REJECTED /* INVALID_PARAMETER was returned: retired in order, never notified */ };
enum ex_notify { EX_COMPLETED, EX_PREEMPTED, EX_REPLAY };
enum ex_next { EX_SLEEP, EX_POLL, EX_COPY };

/* Optional per job timing (off: ex.times NULL). Times are os->clock() ticks, gpu[] are 19.2 MHz always-on ticks read by the CP.
 * fence 0 = a display copy on the executor. The reader takes no lock: the newest record may be torn. */
#define EX_TIMES 1024u
struct ex_time {
   uint64_t queued, start, installed, published, unseen /* last look without the marker */, seen /* first with it */, noticed, parked, notified, gpu[2];
   uint32_t fence, depth /* jobs in the FIFO at start, this one included */;
};
struct ex_times { uint32_t n, reserved; uint64_t hz; struct ex_time e[EX_TIMES]; };

struct ex_os {
   void (*lock)(void);
   void (*unlock)(void);
   /* Under the lock. Tells dxgkrnl; 0 = it could not be told, then nothing is retired. */
   int (*notify)(enum ex_notify what, uint32_t fence, uint32_t last_completed);
   /* Executor, tables installed: before start (0), idle (1), still busy at 1 s (2). */
   void (*check)(int after, uint32_t fence, const struct gg_ib *ibs, uint32_t count);
   uint64_t (*clock)(void); /* needed only with ex.times */
};

struct ex_ticket { uint64_t *completed, value; int replay, offscreen; };
struct ex_entry { uint32_t fence, kind, slot, count; struct ex_ticket ticket; };

struct ex {
   const struct ex_os *os;
   struct hw_info *hw;
   struct gg_ib (*ibs)[GG_MAX_IBS]; /* [EX_FIFO] */
   struct ex_entry fifo[EX_FIFO];
   uint32_t head, tail;             /* free running */
   struct { uint32_t fence, tail; } preempt[EX_PREEMPTS];
   uint32_t preempts;
   uint32_t token, idle_polls;
   uint32_t last_completed, last_accepted;
   int running, resetting, acked, lost, abandon;
   struct ex_times *times;
   struct ex_time now;        /* the job on the GPU */
   uint64_t queued[EX_FIFO];
#ifdef GW_DISPLAY
   int copy; /* one display waiter; claimed only at a job boundary */
#endif
#ifdef GW_DDR_VOTE
   uint32_t vote; /* bandwidth index waiting for a job boundary, 0 = none */
   int stop; /* emergency: hw_stop at the next step, job or not */
#endif
};

#ifdef GW_DISPLAY
int ex_request(struct ex *x);
int ex_cancel_copy(struct ex *x);
#endif
/* Any thread, <= DISPATCH. */
void ex_submit(struct ex *x, enum ex_kind kind, uint32_t fence, uint32_t slot, const struct gg_ib *ibs, uint32_t count, struct ex_ticket ticket);
void ex_forget(struct ex *x, uint64_t *completed);
void ex_preempt(struct ex *x, uint32_t fence);
#ifdef GW_DDR_VOTE
void ex_vote(struct ex *x, uint32_t index); /* the last one before the boundary counts */
void ex_unvote(struct ex *x); /* drops a waiting raise */
void ex_stop(struct ex *x);
#endif
/* 1 = the job on the GPU uses this slot (any slot for 0) and its translations may be live. Also during a reset, until it is proven idle or
 * contained. */
int ex_busy(struct ex *x, uint32_t slot);
/* The executor contains the GPU if job number head (x->head) is still on it. */
void ex_abandon(struct ex *x, uint32_t head);

/* Executor thread only. */
enum ex_next ex_step(struct ex *x);

/* Reset path: begin, wait for ex_acked, then finish. finish: 1 = the GPU is proven idle, clean and parked, reset if it was hung or LOST;
 * every accepted fence counts as done. 0 = no recovery: contained as far as possible, LOST until reboot. */
void ex_reset_begin(struct ex *x);
int ex_acked(struct ex *x);
int ex_reset_finish(struct ex *x);
void ex_restart(struct ex *x);
#endif
