/* M1 hardware layer: no MMIO, no SCM, no GPU. START only allocates a RAM ring.
 * A job "runs" for as many milliseconds as its last IB has dwords; above GG_WATCHDOG_MS it hangs. */
#include "shell.h"

static uint32_t ring[GG_RING_DWORDS];
static uint32_t done, token;
static uint64_t done_at;

static uint64_t ms(void) { return KeQueryInterruptTime() / 10000; }

static void set_pte(void *ctx, uint32_t page, uint64_t pte)
{
   UNREFERENCED_PARAMETER(ctx);
   UNREFERENCED_PARAMETER(page);
   UNREFERENCED_PARAMETER(pte);
}
static void barrier(void *ctx) { UNREFERENCED_PARAMETER(ctx); }
static int tlb_sync(void *ctx) { UNREFERENCED_PARAMETER(ctx); return 0; }
static int healthy(void *ctx) { UNREFERENCED_PARAMETER(ctx); return 1; }

static uint32_t marker(void *ctx)
{
   UNREFERENCED_PARAMETER(ctx);
   if (ms() >= done_at)
      done = token;
   return done;
}

/* Envelope tail: ..., last IB dwords, 5-word event ending in the token. */
static void publish(void *ctx, uint32_t wptr)
{
   UNREFERENCED_PARAMETER(ctx);
   token = ring[wptr - 1];
   done_at = ms() + ring[wptr - 6];
}

const struct gg_ops gg_hw_ops = { set_pte, barrier, tlb_sync, healthy, marker, publish, gg_shell_release };
const uint32_t gg_hw_caps = GG_CAP_FAKE_GPU;

uint32_t gg_hw_start(struct gg_core *c, uint32_t *stage, int *wrote_hw, uint32_t *wptr)
{
   UNREFERENCED_PARAMETER(stage);
   UNREFERENCED_PARAMETER(wrote_hw);
   UNREFERENCED_PARAMETER(wptr);
   c->ring = ring;
   return 0;
}
