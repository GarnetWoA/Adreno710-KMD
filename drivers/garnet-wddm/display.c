/* Portable display half; contract in display.h, host tests in test_display.c. */
#include <string.h>
#include "display.h"
#include "mmu.h"

int dp_fb_ok(uint32_t width, uint32_t height, uint32_t pitch)
{
   return width && height && width <= DP_MAX_SIZE && height <= DP_MAX_SIZE && pitch >= width * 4 && !(pitch & 3) && pitch <= DP_MAX_SIZE * 8;
}

static uint32_t least(uint32_t a, uint32_t b) { return a < b ? a : b; }
uint32_t dp_pitch(uint32_t width) { return (width * 4 + 255) & ~255u; }

#ifdef GW_SCALED
int dp_size(const struct dp_fb *screen, unsigned i, uint32_t *w, uint32_t *h)
{
   static const uint32_t sizes[][2] = {DP_SIZES};
   *w = screen->width;
   *h = screen->height;
   if (!i)
      return 1;
   if (i > sizeof(sizes) / sizeof(sizes[0]) || sizes[i - 1][0] >= *w || sizes[i - 1][1] >= *h)
      return 0;
   *w = sizes[i - 1][0];
   *h = sizes[i - 1][1];
   return 1;
}
static int size_ok(const struct gw_surface *s, const struct dp_fb *screen)
{
   uint32_t w, h;
   for (unsigned i = 0; dp_size(screen, i, &w, &h); i++)
      if (s->width == w && s->height == h)
         return 1;
   return 0;
}
int dp_scale(struct dp_scale *s, const struct dp_fb *screen, const struct dp_image *i)
{
   const uint32_t from[2] = {i->width, i->height}, to[2] = {screen->width, screen->height};
   if (from[0] == to[0] && from[1] == to[1])
      return 0;
   *s = (struct dp_scale){.pitch = i->pitch, .height = i->height};
   for (int k = 0; k < 2; k++) { /* 4096 << 19 still fits */
      s->step[k] = (from[k] << 19) / to[k];
      s->start[k] = 0u - ((1u << 19) - s->step[k]) / 2; /* pixel centres */
      s->last[k] = from[k] - 2;
   }
   return 1;
}
/* First tap, and the weight of the second one in 1/256. */
static uint32_t tap(const struct dp_scale *s, int k, uint32_t d, uint32_t *weight)
{
   int32_t at = (int32_t)(d * s->step[k] + s->start[k]);
   uint32_t pos = at < 0 ? 0 : (uint32_t)at, first = least(pos >> 19, s->last[k]);
   *weight = least((pos - (first << 19)) >> 11, 256);
   return first;
}
static uint32_t mix(uint32_t a, uint32_t b, uint32_t w)
{
   uint32_t even = ((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w + 0x800080) >> 8 & 0xff00ff;
   uint32_t odd = ((a >> 8 & 0xff00ff) * (256 - w) + (b >> 8 & 0xff00ff) * w + 0x800080) & 0xff00ff00;
   return even | odd;
}
void dp_scale_part(const struct dp_scale *s, const uint8_t *src, uint32_t x, uint32_t y, uint32_t n, uint32_t *out)
{
   uint32_t rows[2][33], wx, wy, row = tap(s, 1, y, &wy), first = tap(s, 0, x, &wx);
   uint32_t bytes = (tap(s, 0, x + n - 1, &wx) + 2 - first) * 4;
   for (uint32_t k = 0; k < 2; k++) /* uncached: read once, in one piece */
      memcpy(rows[k], src + (size_t)(row + k) * s->pitch + (size_t)first * 4, bytes);
   for (uint32_t i = 0; i < n; i++) {
      uint32_t at = tap(s, 0, x + i, &wx) - first;
      out[i] = mix(mix(rows[0][at], rows[1][at], wy), mix(rows[0][at + 1], rows[1][at + 1], wy), wx);
   }
}
#endif

int dp_primary_ok(const struct gw_surface *s, const struct dp_fb *screen)
{
#ifdef GW_SCALED
   return (s->format == 87 || s->format == 88) && size_ok(s, screen) && s->pitch == dp_pitch(s->width) &&
          (uint64_t)s->pitch * s->height <= s->bytes && (uint64_t)s->pitch * s->height <= DP_MAX_PRIMARY;
#else
   return (s->format == 87 || s->format == 88) && s->width == screen->width && s->height == screen->height && s->pitch == dp_pitch(s->width) &&
          (uint64_t)s->pitch * s->height <= s->bytes && (uint64_t)s->pitch * s->height <= DP_MAX_PRIMARY;
#endif
}

int dp_map(struct dp_page *table, uint64_t pages, uint64_t at, uint64_t count, const uint64_t *pfn, uint32_t stamp, int *primary)
{
   *primary = 0;
   if (at > pages || count > pages - at)
      return 0;
   for (uint64_t i = 0; i < count; i++) {
      *primary |= table[at + i].stamp != 0;
      table[at + i] = pfn && pfn[i] && !(pfn[i] >> 32) ? (struct dp_page){(uint32_t)pfn[i], stamp} : (struct dp_page){0, 0};
   }
   return 1;
}

int dp_pages(const struct dp_page *table, uint64_t pages, uint64_t address, uint64_t bytes, uint32_t stamp, uint64_t *pfn)
{
   uint64_t at = address / DP_PAGE, count = (bytes + DP_PAGE - 1) / DP_PAGE;
   if (!stamp || !bytes || address % DP_PAGE || at > pages || count > pages - at)
      return 0;
   for (uint64_t i = 0; i < count; i++) {
      if (table[at + i].stamp != stamp)
         return 0;
      pfn[i] = table[at + i].pfn;
   }
   return 1;
}


void dp_blit(const struct dp_fb *fb, const uint8_t *src, const struct dp_image *i)
{
   uint32_t row = least(fb->width, i->width) * 4, rows = least(fb->height, i->height);
   for (uint32_t y = 0; y < rows && (uint64_t)y * i->pitch + row <= i->bytes; y++)
      memcpy(fb->map + (size_t)y * fb->pitch, src + (size_t)y * i->pitch, row);
}
void dp_clear(const struct dp_fb *fb)
{
   for (uint32_t y = 0; y < fb->height; y++)
      memset(fb->map + (size_t)y * fb->pitch, 0, fb->width * 4);
}
void dp_write(const struct dp_fb *fb, const uint8_t *src, uint32_t w, uint32_t h, uint32_t stride, uint32_t x, uint32_t y)
{
   if (x >= fb->width || y >= fb->height)
      return;
   w = least(least(w, fb->width - x), stride / 4);
   h = least(h, fb->height - y);
   for (uint32_t i = 0; i < h; i++)
      memcpy(fb->map + (size_t)(y + i) * fb->pitch + (size_t)x * 4, src + (size_t)i * stride, w * 4);
}

void dp_flip(struct dp *d, const struct dp_image *i)
{
   d->os->lock();
   d->want = *i;
   d->have = d->dirty = 1;
   d->wanted++;
   d->os->unlock();
}
void dp_visible(struct dp *d, int on)
{
   d->os->lock();
   d->visible = on;
   d->dirty = 1;
   d->os->unlock();
}
void dp_active(struct dp *d, int on)
{
   d->os->lock();
   d->active = on;
   d->taken |= on;
   d->dirty = 1;
   d->os->unlock();
}
void dp_damage(struct dp *d)
{
   d->os->lock();
   d->dirty = 1;
   d->os->unlock();
}
void dp_forget(struct dp *d, uint64_t address, uint64_t bytes)
{
   d->os->lock();
   uint64_t size = d->want.bytes ? d->want.bytes : 1; /* 0: not known yet, the first page decides */
   if (d->want.address < address + bytes && address < d->want.address + size)
      d->have = 0;
   d->epoch++;
   d->os->unlock();
}
int dp_unbound(struct dp *d, uint64_t *address)
{
   d->os->lock();
   int unbound = d->have && !d->want.stamp;
   *address = d->want.address;
   d->os->unlock();
   return unbound;
}
void dp_bind(struct dp *d, uint64_t address, uint32_t stamp, uint64_t bytes)
{
   d->os->lock();
   if (d->have && !d->want.stamp && d->want.address == address) { /* not if a newer flip came in */
      d->want.stamp = stamp;
      d->want.bytes = bytes;
   }
   d->os->unlock();
}
void dp_drop(struct dp *d, uint32_t stamp)
{
   d->os->lock();
   if (!stamp || d->want.stamp == stamp)
      d->have = 0;
   d->epoch++;
   d->os->unlock();
}
int dp_live(struct dp *d, const struct dp_image *i)
{
   d->os->lock();
   int live = d->running && d->active && d->visible && !d->held && i->epoch == d->epoch;
   d->os->unlock();
   return live;
}
void dp_hold(struct dp *d, int on)
{
   d->os->lock();
   d->held = on;
   d->dirty = 1;
   d->os->unlock();
}
void dp_interrupts(struct dp *d, int on)
{
   d->os->lock();
   d->interrupts = on;
   d->os->unlock();
}
void dp_run(struct dp *d, int on)
{
   d->os->lock();
   d->running = on;
   if (!on) {
      d->have = 0;
      d->epoch++;
   }
   d->os->unlock();
}

void dp_tick(struct dp *d)
{
   d->os->lock();
   struct dp_image i = d->want;
   uint32_t flip = d->wanted;
   int run = d->running, on = d->visible && d->active, have = d->have;
#ifdef GW_REFRESH
   int draw = on && have && !d->held && (d->dirty || ++d->age >= d->hz);
#else
   int draw = on && have && !d->held && (d->dirty || ++d->age >= DP_HZ); /* once a second in any case: the CPU can draw without telling us */
#endif
   int black = d->taken && !on && !d->black;
   i.epoch = d->epoch;
   d->dirty = 0; /* before the copy: what is drawn during it counts for the next one */
   d->os->unlock();
   if (!run)
      return;
   int ok = 1;
   if (draw)
      ok = d->os->show(&i);
   else if (black)
      d->os->black();
   d->os->lock();
   if (black)
      d->black = 1;
   if (draw && ok) {
      d->age = 0;
      d->black = 0;
   }
   if (!ok) { /* again at the next tick, but the flip completes: a late frame, not a timeout that stops Windows */
      d->failed++;
      d->dirty = 1;
   }
   if (flip != d->done && !d->held) {
      d->done = flip;
      d->shown = i.address;
      d->present = i.present;
   }
   d->os->unlock();
   d->os->vsync();
}

int dp_vsync(struct dp *d, uint64_t *address, uint64_t *present)
{
   d->os->lock();
   /* A flip without a PresentId is told by its address: not while the same address waits with new pixels. */
   int tell = d->running && d->interrupts && !(d->wanted != d->done && !d->want.present && d->want.address == d->shown);
   *address = d->shown;
   *present = d->present;
   d->os->unlock();
   return tell;
}

int dp_blt(uint32_t **p, uint32_t *space, const struct dp_rect *r, uint32_t color, uint32_t *done)
{
   while (*done < r->w * r->h) {
      uint32_t row = *done / r->w, pass = *done % r->w;
      uint64_t to = r->dst + (uint64_t)row * r->dst_pitch;
      int all = r->src ? mmu_copy(p, space, to, r->src + (uint64_t)row * r->src_pitch, (uint64_t)r->w * 4, &pass)
                       : mmu_fill(p, space, to, (uint64_t)r->w * 4, color, &pass);
      *done = row * r->w + pass;
      if (!all)
         return 0;
   }
   return 1;
}
