/* Host tests of display.c (test.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "display.h"
#include "../garnet-gpu/core.h"
#define CHECK(x) do { if (!(x)) { printf("test_display.c:%d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* mmu.c is linked in for its packets only */
int hw_root_entry(uint32_t slot, uint32_t i, uint64_t d) { (void)slot; (void)i; (void)d; return 1; }
void hw_tables_written(const void *p, uint32_t n) { (void)p; (void)n; }

static struct dp d;
static int locked, shows, blacks, vsyncs, show_result = 1;
static struct dp_image on_screen;
static uint64_t told;
static void (*during_show)(void);

static void lock(void) { CHECK(!locked); locked = 1; }
static void unlock(void) { CHECK(locked); locked = 0; }
static int show(const struct dp_image *i)
{
   CHECK(!locked);
   shows++;
   if (during_show)
      during_show();
   if (show_result)
      on_screen = *i;
   return show_result;
}
static void black(void) { CHECK(!locked); blacks++; memset(&on_screen, 0, sizeof(on_screen)); }
static void vsync(void)
{
   uint64_t a;
   if (!dp_vsync(&d, &a, &(uint64_t){0}))
      return;
   vsyncs++;
   told = a;
   if (show_result && d.visible && d.active && d.have)
      CHECK(on_screen.address == a); /* complete only what is on the screen */
}
static const struct dp_os os = {lock, unlock, show, black, vsync};

static struct dp_image image(uint64_t a) { return (struct dp_image){a, 4096, 8, 8, 32, 0, 0, 0}; }
static void flip(uint64_t a) { struct dp_image i = image(a); dp_flip(&d, &i); }
static void fresh(void)
{
   memset(&d, 0, sizeof(d));
   memset(&on_screen, 0, sizeof(on_screen));
   d.os = &os;
   d.visible = 1;
   dp_active(&d, 1);
   d.dirty = 0;
   shows = blacks = vsyncs = 0;
   show_result = 1;
   told = ~0ull;
   during_show = NULL;
   dp_run(&d, 1);
   dp_interrupts(&d, 1);
}
static void flip_new(void) { flip(0x3000); }
static void flip_same(void) { flip(0x1000); }
static void stop_now(void) { dp_run(&d, 0); }

static void flips(void)
{
   fresh();
   dp_tick(&d);
   CHECK(!shows && vsyncs == 1 && told == 0); /* before the first flip: time passes, UEFI picture stays */
   flip(0x1000);
   uint64_t a;
   CHECK(dp_vsync(&d, &a, &(uint64_t){0}) && a == 0); /* asked, not shown: not told */
   dp_tick(&d);
   CHECK(shows == 1 && told == 0x1000);
   dp_tick(&d);
   CHECK(shows == 1 && vsyncs == 3); /* nothing new: no copy */

   flip(0x2000);
   flip(0x3000);
   dp_tick(&d);
   CHECK(shows == 2 && told == 0x3000); /* the newest one wins */

   flip(0x1000);
   during_show = flip_new; /* a flip that arrives during the copy */
   dp_tick(&d);
   CHECK(on_screen.address == 0x1000 && told == 0x1000);
   during_show = NULL;
   dp_tick(&d);
   CHECK(told == 0x3000 && on_screen.address == 0x3000);

   /* the same buffer again: its address is on the screen, its new pixels are not */
   flip(0x1000);
   dp_tick(&d);
   vsyncs = 0;
   flip(0x1000);
   CHECK(!dp_vsync(&d, &a, &(uint64_t){0}));
   during_show = flip_same;
   shows = 0;
   dp_tick(&d);
   CHECK(shows == 1 && !vsyncs);
   during_show = NULL;
   dp_tick(&d);
   CHECK(shows == 2 && vsyncs == 1 && told == 0x1000);

   /* with a PresentId Windows cannot take the old picture for the new one: every tick is told, with the ID really shown */
   struct dp_image i = image(0x1000);
   uint64_t id;
   i.present = 5;
   dp_flip(&d, &i);
   dp_tick(&d);
   i.present = 6;
   dp_flip(&d, &i);
   CHECK(dp_vsync(&d, &a, &id) && id == 5);
   dp_tick(&d);
   CHECK(dp_vsync(&d, &a, &id) && id == 6);

   dp_interrupts(&d, 0);
   vsyncs = 0;
   flip(0x6000);
   dp_tick(&d);
   CHECK(!vsyncs && on_screen.address == 0x6000); /* shown even when nobody wants the interrupt */
   dp_interrupts(&d, 1);
   dp_tick(&d);
   CHECK(told == 0x6000);
}

static void draw_now(void) { dp_damage(&d); }
static void refresh(void)
{
   fresh();
   flip(0x1000);
   dp_tick(&d);
   dp_damage(&d);
   dp_tick(&d);
   dp_tick(&d);
   CHECK(shows == 2);
   dp_damage(&d);
   during_show = draw_now; /* drawn while the copy ran: once more */
   dp_tick(&d);
   during_show = NULL;
   dp_tick(&d);
   dp_tick(&d);
   CHECK(shows == 4);
   for (int i = 0; i < 60; i++)
      dp_tick(&d);
   CHECK(shows == 5); /* once a second for drawing nobody reported */

   show_result = 0; /* cannot be shown: the flip completes at once, the copy is tried until it works */
   shows = vsyncs = 0;
   flip(0x5000);
   dp_tick(&d);
   CHECK(told == 0x5000 && vsyncs == 1 && d.failed == 1);
   dp_tick(&d);
   CHECK(shows == 2 && vsyncs == 2 && d.failed == 2);
   show_result = 1;
   dp_tick(&d);
   dp_tick(&d);
   CHECK(shows == 3 && on_screen.address == 0x5000);
}

static void forget_now(void) { dp_forget(&d, 0x9000, 0x1000); }
static void lifetime(void)
{
   fresh();
   flip(0x1000);
   dp_tick(&d);
   dp_forget(&d, 0x2000, 0x1000); /* a neighbour */
   dp_forget(&d, 0, 0x1000);
   dp_damage(&d);
   dp_tick(&d);
   CHECK(shows == 2);
   dp_forget(&d, 0x1000, 0x1000);
   dp_visible(&d, 0);
   dp_tick(&d);
   dp_visible(&d, 1);
   dp_tick(&d);
   for (int i = 0; i < 100; i++)
      dp_tick(&d);
   CHECK(shows == 2 && blacks == 1); /* the pages may belong to somebody else by now */

   flip(0x2000);
   dp_forget(&d, 0x2fff, 1); /* taken away before it was shown: completes unseen */
   dp_tick(&d);
   CHECK(shows == 2 && told == 0x2000);

   struct dp_image i = image(0x3000);
   i.stamp = 5;
   dp_flip(&d, &i);
   dp_drop(&d, 6);
   dp_tick(&d);
   CHECK(shows == 3);
   i.stamp = 0; /* without a handle: every other primary may be destroyed, before and after it is bound */
   dp_flip(&d, &i);
   dp_drop(&d, 6);
   uint64_t at;
   CHECK(dp_unbound(&d, &at) && at == 0x3000);
   dp_bind(&d, 0x4000, 6, 4096); /* for an older flip */
   CHECK(dp_unbound(&d, &at));
   dp_bind(&d, 0x3000, 5, 4096);
   CHECK(!dp_unbound(&d, &at));
   dp_drop(&d, 6);
   dp_tick(&d);
   CHECK(shows == 4);
   dp_drop(&d, 5);
   dp_damage(&d);
   dp_tick(&d);
   CHECK(shows == 4);

   flip(0x4000);
   during_show = forget_now; /* something else went away between the start of the tick and the copy */
   i = d.want;
   i.epoch = d.epoch;
   CHECK(dp_live(&d, &i));
   dp_tick(&d);
   CHECK(!dp_live(&d, &i));
   dp_run(&d, 0);
   i.epoch = d.epoch;
   CHECK(!dp_live(&d, &i));
}

static void visibility(void)
{
   fresh();
   flip(0x1000);
   dp_tick(&d);
   dp_visible(&d, 0);
   dp_tick(&d);
   dp_tick(&d);
   CHECK(blacks == 1 && shows == 1);
   flip(0x2000);
   dp_tick(&d);
   CHECK(shows == 1 && blacks == 1 && told == 0x2000); /* hidden flips complete */
   dp_visible(&d, 1);
   dp_tick(&d);
   CHECK(shows == 2 && on_screen.address == 0x2000);

   struct dp_image queued = d.want;
   queued.epoch = d.epoch;
   CHECK(dp_live(&d, &queued));
   dp_active(&d, 0); /* powered off: the same picture returns */
   CHECK(!dp_live(&d, &queued));
   dp_tick(&d);
   CHECK(blacks == 2);
   dp_active(&d, 1);
   dp_tick(&d);
   CHECK(shows == 3 && on_screen.address == 0x2000);
   dp_bind(&d, 0x2000, 9, 4096);
   dp_active(&d, 0);
   dp_drop(&d, 0); /* no path any more: it does not */
   dp_active(&d, 1);
   dp_tick(&d);
   CHECK(shows == 3);
   flip(0x3000);
   dp_tick(&d);
   CHECK(shows == 4 && on_screen.address == 0x3000);

   fresh();
   d.active = d.taken = 0;
   flip(0x1000);
   dp_visible(&d, 0);
   dp_tick(&d);
   CHECK(!shows && !blacks && told == 0x1000); /* before the first commit nothing is ours to draw */
}

static void stopping(void)
{
   fresh();
   flip(0x1000);
   dp_run(&d, 0); /* with a flip pending */
   dp_tick(&d);
   CHECK(!shows && !vsyncs && !d.have);
   dp_visible(&d, 0);
   dp_tick(&d);
   CHECK(!blacks); /* the framebuffer may be unmapped by now */
   fresh();
   flip(0x1000);
   during_show = stop_now;
   dp_tick(&d);
   CHECK(shows == 1 && !vsyncs); /* nothing is told after the stop */
}

static void hold_now(void) { dp_hold(&d, 1); }
static void holding(void) /* the GPU is being reset: Windows takes all memory away, time goes on */
{
   uint64_t at, id;
   fresh();
   struct dp_image i = image(0x1000);
   i.present = 7;
   dp_flip(&d, &i);
   dp_tick(&d);
   dp_hold(&d, 1);
   i = image(0x2000);
   i.present = 8;
   dp_flip(&d, &i);
   vsyncs = 0;
   dp_tick(&d);
   CHECK(shows == 1 && vsyncs == 1 && dp_vsync(&d, &at, &id) && id == 7);
   i.epoch = d.epoch;
   CHECK(!dp_live(&d, &i)); /* a copy that was already on its way */
   dp_hold(&d, 0);
   CHECK(dp_live(&d, &i));
   dp_tick(&d);
   CHECK(shows == 2 && on_screen.address == 0x2000 && dp_vsync(&d, &at, &id) && id == 8);
   dp_hold(&d, 1);
   dp_hold(&d, 0);
   dp_tick(&d);
   CHECK(shows == 3); /* drawn again without a new flip */

   i = image(0x3000);
   i.present = 9;
   dp_flip(&d, &i);
   during_show = hold_now;
   show_result = 0;
   dp_tick(&d);
   CHECK(dp_vsync(&d, &at, &id) && id == 8); /* refused in the middle: still pending */
   show_result = 1;
   during_show = NULL;
   dp_hold(&d, 0);
   dp_tick(&d);
   CHECK(on_screen.address == 0x3000 && dp_vsync(&d, &at, &id) && id == 9);
}

static struct gw_surface good(void)
{
   return (struct gw_surface){GW_SURFACE_MAGIC, GW_PRIMARY, 5120ull * 2712, 1220, 2712, 5120, 87, 0, 0};
}
static void surfaces(void)
{
   struct dp_fb fb = {NULL, 1220, 2712, 4880};
   struct gw_surface s;
   CHECK(dp_pitch(1220) == 5120 && dp_pitch(64) == 256 && dp_pitch(65) == 512);
#define BAD(change) do { s = good(); change; CHECK(!dp_primary_ok(&s, &fb)); } while (0)
#define FINE(change) do { s = good(); change; CHECK(dp_primary_ok(&s, &fb)); } while (0)
   FINE(;);
   FINE(s.format = 88);
   FINE(s.bytes += 4096);
   BAD(s.format = 28); /* red first cannot go to this panel */
   BAD(s.width = 1219);
   BAD(s.height = 2711);
   BAD(s.pitch = 4992; s.bytes = 1 << 25); /* gs_valid() takes it, the screen does not */
   BAD(s.bytes = 5120ull * 2711);
   fb = (struct dp_fb){NULL, 8192, 4096, 32768};
   BAD(s.width = 8192; s.height = 4096; s.pitch = 32768; s.bytes = 1 << 27); /* more than one copy can map */

   CHECK(dp_fb_ok(1220, 2712, 4880));
   CHECK(!dp_fb_ok(0, 0, 0) && !dp_fb_ok(1220, 0, 4880) && !dp_fb_ok(1220, 2712, 4876) && !dp_fb_ok(0x40000001, 1, 4) && !dp_fb_ok(8, 8, 1u << 31));
}

static void aperture(void)
{
   struct dp_page t[8] = {{0, 0}};
   uint64_t in[4] = {0x11, 0x12, 0x100000013, 0x14}, out[4];
   int primary;
   CHECK(dp_map(t, 8, 4, 4, in, 9, &primary) && !primary && t[4].pfn == 0x11 && t[7].stamp == 9 && !t[6].stamp);
   CHECK(!dp_map(t, 8, 5, 4, in, 9, &primary) && !dp_map(t, 8, 9, 0, in, 9, &primary) && !dp_map(t, 8, ~0ull, 2, in, 9, &primary) && t[5].pfn == 0x12);
   CHECK(dp_pages(t, 8, 0x4000, 0x1001, 9, out) && out[0] == 0x11 && out[1] == 0x12);
   CHECK(!dp_pages(t, 8, 0x4000, 0x2001, 9, out)); /* a hole */
   CHECK(!dp_pages(t, 8, 0x4004, 4, 9, out) && !dp_pages(t, 8, 0x7000, 0x1001, 9, out) && !dp_pages(t, 8, ~0xfffull, 0x1000, 9, out));
   CHECK(!dp_pages(t, 8, 0x4000, 4, 8, out) && !dp_pages(t, 8, 0, 4, 0, out)); /* another mapping, no mapping */
   CHECK(dp_map(t, 8, 5, 1, in, 10, &primary) && primary); /* the tail now belongs to somebody else */
   CHECK(!dp_pages(t, 8, 0x4000, 0x1001, 9, out) && dp_pages(t, 8, 0x4000, 0x1000, 9, out));
   CHECK(dp_map(t, 8, 4, 2, NULL, 0, &primary) && primary && !t[4].pfn && !t[5].stamp && t[7].pfn);
   CHECK(dp_map(t, 8, 0, 2, in, 0, &primary) && !primary && !dp_pages(t, 8, 0, 4, 0, out)); /* not a primary */
}

#ifdef GW_SCALED
static uint32_t noise(uint32_t x, uint32_t y) { x = (x * 0x9e3779b1u) ^ (y * 0x85ebca6bu); return x ^ x >> 13; }
static void scaled(void)
{
   const struct dp_fb fb = {NULL, 1220, 2712, 4880}, small = {NULL, 1000, 2000, 4000};
   static const uint32_t sizes[2][2] = {{1080, 2400}, {720, 1600}};
   struct dp_scale s;
   struct dp_image i = {.width = 1220, .height = 2712, .pitch = 5120};
   uint32_t w, h;
   CHECK(!dp_scale(&s, &fb, &i));
   CHECK(dp_size(&fb, 0, &w, &h) && w == 1220 && h == 2712 && !dp_size(&fb, 3, &w, &h));
   CHECK(dp_size(&small, 0, &w, &h) && !dp_size(&small, 1, &w, &h)); /* never larger than the panel */
   for (int k = 0; k < 2; k++) {
      CHECK(dp_size(&fb, k + 1, &w, &h) && w == sizes[k][0] && h == sizes[k][1]);
      struct gw_surface g = {GW_SURFACE_MAGIC, GW_PRIMARY, (uint64_t)dp_pitch(w) * h, w, h, dp_pitch(w), 87, 0, 0};
      CHECK(dp_primary_ok(&g, &fb));
      g.bytes--;
      CHECK(!dp_primary_ok(&g, &fb));
      g.bytes++, g.height = sizes[!k][1];
      g.bytes *= 2;
      CHECK(!dp_primary_ok(&g, &fb)); /* sizes do not mix */
      i = (struct dp_image){.width = w, .height = h, .pitch = dp_pitch(w)};
      CHECK(dp_scale(&s, &fb, &i) && s.pitch == i.pitch && s.height == h);
      size_t bytes = (size_t)i.pitch * (h - 1) + w * 4; /* the last row has no padding: ASan sees a read past it */
      uint32_t *src = malloc(bytes), out[32], one;
      for (uint32_t y = 0; y < h; y++)
         for (uint32_t x = 0; x < i.pitch / 4 && (y < h - 1 || x < w); x++)
            src[y * (i.pitch / 4) + x] = x < w ? noise(x, y) : 0xdeadbeef;
#define PIXEL(x, y) src[(y) * (i.pitch / 4) + (x)]
      double sum[4] = {0};
      uint32_t count = 0;
      for (uint32_t y = 0; y < 2712; y += y < 8 || y > 2700 ? 1 : 97)
         for (uint32_t x = 0; x < 1220; x += 32) {
            uint32_t n = 1220 - x < 32 ? 1220 - x : 32;
            dp_scale_part(&s, (uint8_t *)src, x, y, n, out);
            for (uint32_t j = 0; j < n; j++) {
               dp_scale_part(&s, (uint8_t *)src, x + j, y, 1, &one);
               CHECK(one == out[j]);
               double at[2] = {(x + j + .5) * w / 1220 - .5, (y + .5) * h / 2712 - .5}, f[2];
               uint32_t p[2];
               for (int c = 0; c < 2; c++) {
                  double max = (c ? h : w) - 1;
                  at[c] = at[c] < 0 ? 0 : at[c] > max ? max : at[c];
                  p[c] = (uint32_t)at[c] < (uint32_t)max ? (uint32_t)at[c] : (uint32_t)max - 1;
                  f[c] = at[c] - p[c];
               }
               for (int c = 0; c < 32; c += 8) {
#define V(dx, dy) (PIXEL(p[0] + dx, p[1] + dy) >> c & 255)
                  double want = (V(0, 0) * (1 - f[0]) + V(1, 0) * f[0]) * (1 - f[1]) + (V(0, 1) * (1 - f[0]) + V(1, 1) * f[0]) * f[1];
                  double off = (out[j] >> c & 255) - want;
                  sum[c / 8] += off;
                  CHECK(off < 5 && off > -5); /* noise: the worst case of an 8 bit weight and a Q19 step */
               }
               count++;
            }
         }
      for (int c = 0; c < 4; c++)
         CHECK(sum[c] / count < .25 && sum[c] / count > -.25); /* rounded, not cut: no channel gets darker */
      dp_scale_part(&s, (uint8_t *)src, 0, 0, 1, &one);
      CHECK(one == PIXEL(0, 0));
      dp_scale_part(&s, (uint8_t *)src, 1219, 2711, 1, &one);
      CHECK(one == PIXEL(w - 1, h - 1));
      for (size_t j = 0; j < bytes / 4; j++)
         src[j] = 0xff0180fe;
      for (uint32_t x = 0; x < 1220; x++) {
         dp_scale_part(&s, (uint8_t *)src, x, x * 2, 1, &one);
         CHECK(one == 0xff0180fe); /* a plain area keeps its exact colour */
      }
      free(src);
   }
}
#endif

/* AddressSanitizer guards both ends of the heap blocks. */
static void framebuffer(void)
{
   for (uint32_t w = 6; w <= 10; w++)
      for (uint32_t h = 3; h <= 7; h++) {
         struct dp_fb fb = {NULL, 8, 5, 40};
         struct dp_image i = {0, 0, w, h, w * 4 + 8, 0, 0, 0};
         i.bytes = (uint64_t)i.pitch * h - 8; /* the last row has no padding */
         uint8_t *src = malloc(i.bytes);
         size_t n = 40 * 5 - 8;
         fb.map = malloc(n);
         memset(src, 0x5a, i.bytes);
         memset(fb.map, 1, n);
         dp_blit(&fb, src, &i);
         for (uint32_t y = 0; y < 5; y++)
            for (uint32_t x = 0; x < (y < 4 ? 40u : 32u); x++)
               CHECK(fb.map[y * 40 + x] == (y < h && x < (w < 8 ? w : 8) * 4 ? 0x5a : 1));
         i.bytes = i.pitch + 3; /* never past the end of the source, whatever the geometry says */
         uint8_t *small = malloc(i.bytes);
         memset(small, 2, i.bytes);
         dp_blit(&fb, small, &i);
         free(small);
         for (uint32_t x = 0; x < 11; x++)
            for (uint32_t y = 0; y < 8; y++)
               dp_write(&fb, src, w, h, w * 4, x, y);
         dp_write(&fb, src, ~0u, h, w * 4, 1, 1);
         dp_write(&fb, src, w, h, w * 4, ~0u, ~0u);
         dp_clear(&fb);
         CHECK(!fb.map[0] && !fb.map[n - 1]);
         free(src);
         free(fb.map);
      }
}

/* Runs the packets on a small memory: every buffer size must give the same picture. */
static uint32_t gpu[4096];
static void run(const uint32_t *p, const uint32_t *end)
{
   while (p < end) {
      uint32_t op = *p >> 16 & 0x7f, n = *p & 0x3fff;
      if (op == 0x75)
         memmove((uint8_t *)gpu + p[4], (uint8_t *)gpu + p[2], p[1] * 4);
      else if (op == 0x3d)
         memcpy((uint8_t *)gpu + p[1], p + 3, (n - 2) * 4);
      p += n + 1;
   }
   CHECK(p == end);
}
static void blits(void)
{
   for (int fill = 0; fill < 2; fill++)
      for (uint32_t size = 7; size < 40; size++) {
         struct dp_rect r = {0x2004, fill ? 0 : 0x104, 64, 48, 9, 6};
         uint32_t done = 0, buffer[40], passes = 0;
         for (uint32_t i = 0; i < 4096; i++)
            gpu[i] = i;
         for (int all = 0; !all;) {
            uint32_t *p = buffer, space = size;
            all = dp_blt(&p, &space, &r, 0xabcd, &done);
            CHECK(p <= buffer + size && ++passes < 200);
            run(buffer, p);
         }
         CHECK(done == 54);
         for (uint32_t i = 0; i < 1024; i++) {
            uint32_t x = i % 16, y = i / 16, in = x >= 1 && x < 10 && y < 6;
            CHECK(gpu[0x800 + i] == (in ? fill ? 0xabcd : 0x41 + y * 12 + x - 1 : 0x800 + i));
         }
      }
}

int main(void)
{
   flips();
   refresh();
   lifetime();
   visibility();
   stopping();
   holding();
   surfaces();
   aperture();
   framebuffer();
#ifdef GW_SCALED
   scaled();
#endif
   blits();
   puts("display ok");
   return 0;
}
