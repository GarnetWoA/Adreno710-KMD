#ifdef GW_SCALED
#include <string.h>
#endif
#include "copy.h"
#include "colour_words.h"
_Static_assert(sizeof(struct colour_tables)==15*4096 && sizeof(colour_code)<=4096, "colour layout");
#include "../garnet-gpu/core.h"
#ifdef GW_SCALED
#include "scaled_words.h"
_Static_assert(sizeof(scaled_code) <= 4096 && sizeof(scaled_dispatch) == sizeof(colour_dispatch), "scaled layout");
static uint32_t scaled_live[sizeof(scaled_code) / 4]; /* executor only */
static void scaled_patch(const struct dp_scale *s)
{
   const uint32_t values[] = {s->step[0], s->start[0], s->last[0], s->step[1], s->start[1], s->last[1], s->pitch};
   _Static_assert(sizeof(values) == sizeof(scaled_at), "scaled literals");
   memcpy(scaled_live, scaled_code, sizeof(scaled_code));
   for (unsigned i = 0; i < sizeof(values) / 4; i++)
      scaled_live[scaled_at[i]] = values[i];
   if (!s->colour) /* store and end before the tables are read */
      memcpy(scaled_live + SCALED_STOP, scaled_stop, sizeof(scaled_stop));
}
#endif

static uint32_t pkt4(uint32_t reg, uint32_t n)
{
   return 0x40000000 | reg << 8 | (!__builtin_parity(reg) << 27) | n | (!__builtin_parity(n) << 7);
}

/* A7xx short events: color/depth clean, invalidate both, drain resolves, UCHE flush, WFI. */
static uint32_t *flush(uint32_t *p)
{
   static const uint32_t events[] = {0x21, 0x20, 0x19, 0x18, 0x1a, 0x31, 0x33};
   for (unsigned i = 0; i < sizeof(events)/sizeof(events[0]); i++) {
      *p++ = gg_pkt7(0x46, 1);
      *p++ = events[i];
   }
   *p++ = gg_pkt7(0x26, 0);
   return p;
}

/* Turnip r2d_setup_common, r2d_{src,dst}_buffer and r2d_coords, FD710 sysmem. */
static uint32_t stream(uint32_t *out, const struct dp_fb *fb, uint32_t pitch, uint32_t passes)
{
   uint32_t *p = out, w = fb->width, dp = passes * fb->pitch;
   *p++ = gg_pkt7(0x17, 1); *p++ = 0x08000001; /* BR, sync */
   p = flush(p);
   *p++ = pkt4(0x8e07, 1); *p++ = 0x68;
   *p++ = pkt4(0x88e5, 1); *p++ = 0x20000000; /* one CCU, 256 KiB depth */
   *p++ = pkt4(0x8c01, 1); *p++ = 0;
   *p++ = pkt4(0x8c00, 1); *p++ = 0xf03000;
   *p++ = pkt4(0x8400, 1); *p++ = 0xf03000;
   *p++ = pkt4(0xb2d2, 1); *p++ = 1u << 29;
   *p++ = pkt4(0xa9bf, 1); *p++ = 0xf180;
   for (uint32_t k = 0; k < passes && k < fb->height; k++) {
      uint32_t h = (fb->height - 1 - k) / passes + 1;
      uint32_t base = HW_COPY_DST + k * fb->pitch, x = (base & 63) / 4;
      if (x + w > 16384)
         return 0;
      *p++ = pkt4(0xb2c0, 5);
      *p++ = 0x500030; *p++ = w | h << 15;
      *p++ = HW_COPY_SRC + k * pitch; *p++ = 0; *p++ = pitch * passes << 3;
      *p++ = pkt4(0x8c17, 4);
      *p++ = 0x30; *p++ = base & ~63u; *p++ = 0; *p++ = dp >> 6;
      *p++ = pkt4(0x8401, 6);
      *p++ = 0; *p++ = (w - 1) << 8; *p++ = 0; *p++ = (h - 1) << 8;
      *p++ = x; *p++ = (h - 1) << 16 | (x + w - 1);
      *p++ = gg_pkt7(0x2c, 1); *p++ = 3;
   }
   return (uint32_t)(flush(p) - out);
}

int gpu_copy(struct ex *x, const struct dp_fb *fb, uint64_t pa, const uint64_t *pfns, uint32_t pitch, int (*wait)(void), const struct colour_tables *colour
#ifdef GW_SCALED
   , const struct dp_scale *scale
#endif
   )
{
   uint32_t words[2 + 2*15 + 14 + 4*20], at, wptr = x->hw->wptr;
   uint32_t passes = fb->pitch & 16 ? 4 : fb->pitch & 32 ? 2 : 1;
   uint64_t bytes = (uint64_t)fb->pitch * fb->height, src = (uint64_t)pitch * fb->height;
#ifdef GW_SCALED
   if (scale) {
      src = (uint64_t)pitch * scale->height;
      if (!colour || pitch != scale->pitch || pitch < (scale->last[0] + 2) * 4 || scale->last[1] + 2 != scale->height || scale->height >= fb->height)
         return 0;
   }
#endif
   if (!fb->width || !fb->height || fb->width > 16384 || fb->height > 16384 || (fb->pitch & 15) ||
       fb->pitch < fb->width * 4 || fb->pitch > (65535u << 6) / passes ||
#ifdef GW_SCALED
       (!scale && pitch < fb->width * 4) ||
#else
       pitch < fb->width * 4 ||
#endif
       (pitch & 127) || pitch > 0x1fffffu / passes ||
       src > DP_MAX_PRIMARY || HW_FB_BAD(pa) || bytes > 0x2b00000)
      return 0;
   uint32_t n;
   if (colour) {
      const uint32_t *dispatch=colour_dispatch;
#ifdef GW_SCALED
      if (fb->width!=1220 || fb->height!=2712 || (!scale && pitch!=5120) || fb->pitch!=4880) return 0;
      if (scale) dispatch=scaled_dispatch;
#else
      if (fb->width!=1220 || fb->height!=2712 || pitch!=5120 || fb->pitch!=4880) return 0;
#endif
      uint32_t *p=words;
      *p++=gg_pkt7(0x17,1); *p++=0x08000001;
      p=flush(p);
      _Static_assert(sizeof(colour_dispatch)+32*4<=sizeof(words), "dispatch size");
      for (unsigned j=0;j<sizeof(colour_dispatch)/4;j++) *p++=dispatch[j];
      n=(uint32_t)(flush(p)-words);
   } else n = stream(words, fb, pitch, passes);
   if (!n || gg_ring_reserve(x->hw->ring, wptr, &wptr, n + 5, &at))
      return 0;
   x->os->lock();
   int ready = !x->resetting && !x->lost && !x->preempts;
   x->os->unlock();
   if (!ready || !hw_copy_map(pfns, (uint32_t)((src + 4095) >> 12), pa, (uint32_t)(bytes + 65535) & ~65535u))
      return 0;
#ifdef GW_SCALED
   if (scale) {
      scaled_patch(scale);
      hw_colour(scaled_live, sizeof(scaled_live), colour);
   } else
#endif
   if (colour) hw_colour(colour_code,sizeof(colour_code),colour);
   volatile uint32_t *p = x->hw->ring + at;
   for (uint32_t j = 0; j < n; j++)
      *p++ = words[j];
   if (!++x->token)
      x->token++;
   *p++ = gg_pkt7(0x46, 4); *p++ = 0x08000031;
   *p++ = (uint32_t)x->hw->marker_iova; *p++ = (uint32_t)(x->hw->marker_iova >> 32); *p++ = x->token;
   uint32_t faults = hw_fault.count;
   int issued = 0;
   enum hw_result r = hw_park();
   if (r == HW_OK) {
      x->hw->wptr = wptr;
#ifdef GW_DDR_VOTE
      ex_began(x);
#endif
      r = hw_publish(wptr);
      if (r == HW_OK) {
         issued = 1;
         int more = 1; /* one more look after the deadline: this thread may just not have run */
         while ((r = hw_gate()) == HW_BUSY && more)
            more = wait();
#ifdef GW_DDR_VOTE
         ex_ended(x);
#endif
      }
   }
   int done = r == HW_OK && hw_marker() == x->token && faults == hw_fault.count;
   /* No OS fence to trigger TDR for this job. Never hand live DMA back to VidMm. */
   int idle = !issued || r == HW_OK || hw_recover(x->hw) == HW_OK;
   if (!idle || !hw_copy_unmap() || (!issued && r != HW_OK)) {
      hw_contain();
#ifdef GW_DDR_VOTE
      if (!idle)
         hw_stop(0);
#endif
      x->os->lock();
      x->lost = 1;
      x->os->unlock();
      return idle ? 0 : -1;
   }
   return done;
}
