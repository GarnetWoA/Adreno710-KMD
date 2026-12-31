/* Display half of the full adapter: surfaces, aperture pages, flips onto the UEFI framebuffer. Portable. One source, one fixed mode.
 * Never touches the display controller. Design: collect/2026-12-24-wddm-display/DESIGN.md. */
#ifndef GARNET_DISPLAY_H
#define GARNET_DISPLAY_H
#include "garnet_wddm_abi.h"

#define DP_HZ 60u           /* assumed: UEFI does not tell the panel rate */
#define DP_MAX_SIZE 16384u
#define DP_PAGE 4096u
#define DP_MAX_PRIMARY 0x4000000u /* bytes mapped for one copy */

struct dp_fb { uint8_t *map; uint32_t width, height, pitch; }; /* 32 bits per pixel, blue first */

/* What a flip points at. address = byte offset in the aperture segment. stamp = the mapping it was made for, 0 = found out by show(). */
struct dp_image { uint64_t address, bytes; uint32_t width, height, pitch, stamp, epoch; uint64_t present; };

/* One page of the aperture. A stamp is never used twice: a new one for every allocation and after every unmap. 0 = not a primary. */
struct dp_page { uint32_t pfn, stamp; };

struct dp_os {
   void (*lock)(void); /* any IRQL, held for a few instructions */
   void (*unlock)(void);
   int (*show)(const struct dp_image *i); /* PASSIVE: pixels are on the screen when it returns; 0 = they are not */
   void (*black)(void);
   void (*vsync)(void); /* dp_vsync snapshots the completed flip at interrupt level */
};
struct dp {
   const struct dp_os *os;
   struct dp_image want;        /* newest flip */
   uint32_t wanted, done;       /* flips asked, last one acknowledged */
   uint32_t epoch;              /* changes when a mapping goes away: copies prepared before are refused */
   uint32_t age;                /* ticks since the last copy */
#ifdef GW_REFRESH
   uint32_t hz;
#endif
   uint64_t shown, present;     /* completed address and MPO3 PresentId */
   int have;                    /* want still points at live memory */
   int visible, active;         /* source visible, path committed */
   int taken, black;            /* a path was committed once: the UEFI picture is gone; black is on the screen now */
   int dirty, interrupts, running, held;
   uint32_t failed;             /* copies that did not reach the screen, all of them */
};

#ifdef GW_SCALED
/* Lower desktop sizes, stretched to the panel. A primary says its own size, so a mode change has no moment with a wrong picture. */
#ifndef DP_SIZES
#define DP_SIZES {1080, 2400}, {720, 1600}
#endif
/* Bilinear, [0] = x, [1] = y. Position of panel pixel d in the source: d * step + start, Q19, below 0 = 0. The GPU runs the same integers. */
struct dp_scale { uint32_t step[2], start[2] /* signed */, last[2] /* last first tap: size - 2 */, pitch, height; int colour; };
int dp_size(const struct dp_fb *screen, unsigned i, uint32_t *w, uint32_t *h); /* 0 = the panel itself; returns 0 past the end */
int dp_scale(struct dp_scale *s, const struct dp_fb *screen, const struct dp_image *i); /* 0 = native: nothing to scale */
void dp_scale_part(const struct dp_scale *s, const uint8_t *src, uint32_t x, uint32_t y, uint32_t n, uint32_t *out); /* n panel pixels, up to 32 */
#endif

/* On top of gs_valid(): what a primary must be to go to this screen. Pitch exactly as gs_describe() makes it. */
int dp_primary_ok(const struct gw_surface *s, const struct dp_fb *screen);
uint32_t dp_pitch(uint32_t width);
int dp_fb_ok(uint32_t width, uint32_t height, uint32_t pitch);

/* Caller serializes. dp_map: pfn NULL = unmap; *primary says if a stamped page was there. dp_pages: every page must carry the stamp. */
int dp_map(struct dp_page *table, uint64_t pages, uint64_t at, uint64_t count, const uint64_t *pfn, uint32_t stamp, int *primary);
int dp_pages(const struct dp_page *table, uint64_t pages, uint64_t address, uint64_t bytes, uint32_t stamp, uint64_t *pfn);

/* Copy of the part both have. src holds i->bytes. */
void dp_blit(const struct dp_fb *fb, const uint8_t *src, const struct dp_image *i);
void dp_clear(const struct dp_fb *fb);
void dp_write(const struct dp_fb *fb, const uint8_t *src, uint32_t w, uint32_t h, uint32_t stride, uint32_t x, uint32_t y); /* stop screen */

/* Any IRQL. A newer flip replaces one that was not shown yet. */
void dp_flip(struct dp *d, const struct dp_image *i);
void dp_visible(struct dp *d, int on);
void dp_active(struct dp *d, int on); /* path committed and powered; off keeps the image for the return */
void dp_damage(struct dp *d);         /* somebody may have drawn */
/* These bytes of the aperture lose their memory. Under the lock that show() holds. Flips still complete. */
void dp_forget(struct dp *d, uint64_t address, uint64_t bytes);
/* Under the same lock. A flip without a handle takes the stamp of the mapping found at its address; from then on only that one can end it. */
int dp_unbound(struct dp *d, uint64_t *address);
void dp_bind(struct dp *d, uint64_t address, uint32_t stamp, uint64_t bytes);
void dp_drop(struct dp *d, uint32_t stamp); /* that allocation goes away, or 0: the path does */
int dp_live(struct dp *d, const struct dp_image *i); /* show(), under that lock: nothing went away since the tick began */
/* on: the images may lose their memory at any moment (GPU reset). No copy starts, flips stay pending and VSync tells the last one shown.
 * Under the lock that show() holds. */
void dp_hold(struct dp *d, int on);
void dp_interrupts(struct dp *d, int on);
void dp_run(struct dp *d, int on); /* off: no copy starts, no VSync is told, the image is forgotten */
void dp_tick(struct dp *d);        /* display thread, once per refresh */
int dp_vsync(struct dp *d, uint64_t *address, uint64_t *present);

/* GPU copy or fill (src 0) of a rectangle of 32-bit pixels, row by row. *done = pixels so far over all
 * buffers; 0 = call again. w and h up to DP_MAX_SIZE. */
struct dp_rect { uint64_t dst, src; uint32_t dst_pitch, src_pitch, w, h; };
int dp_blt(uint32_t **p, uint32_t *space, const struct dp_rect *r, uint32_t color, uint32_t *done);
#endif
