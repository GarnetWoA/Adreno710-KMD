/* Layout and validation of struct gw_surface (GGW2). Plain C, no Windows headers: host/surface_test.c runs it on Linux. */
#ifndef GARNET_SURFACE_H
#define GARNET_SURFACE_H
#include "garnet_wddm_abi.h"
#include <stddef.h>
#include <string.h>

#define GS_PITCH_ALIGN 256u /* what we create; Turnip needs 64 and 16 pixels */
#define GS_MAX_DIM 16384u
#define GS_BYTES_ALIGN 0x10000u /* a clear reads the whole 64 KiB block around its target */

/* Bytes per texel of the color formats that can be shared or presented (DXGI_FORMAT), 0: none. */
static inline uint32_t gs_cpp(uint32_t f)
{
   if (f >= 1 && f <= 4) return 16;                                /* R32G32B32A32 */
   if (f >= 9 && f <= 14) return 8;                                /* R16G16B16A16 */
   if ((f >= 23 && f <= 39) || (f >= 41 && f <= 43)) return 4;     /* RGB10A2, RG11B10F, RGBA8, RG16, R32; 40 is D32 */
   if ((f >= 48 && f <= 54) || (f >= 56 && f <= 59)) return 2;     /* RG8, R16; 55 is D16 */
   if (f >= 60 && f <= 65) return 1;                               /* R8, A8 */
   if (f == 85 || f == 86) return 2;                               /* B5G6R5, B5G5R5A1 */
   if (f == 87 || f == 88 || (f >= 90 && f <= 93)) return 4;       /* BGRA8, BGRX8; 89 is XR_BIAS */
   return 0;
}

static inline uint64_t gs_align(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }

static inline int gs_describe(struct gw_surface *s, uint32_t w, uint32_t h, uint32_t format, int primary)
{
   uint32_t cpp = gs_cpp(format);
   memset(s, 0, sizeof(*s));
   if (!cpp || !w || !h || w > GS_MAX_DIM || h > GS_MAX_DIM)
      return 0;
   s->magic = GW_SURFACE_MAGIC;
   s->flags = primary ? GW_PRIMARY | GW_CACHED : 0; /* the miniport reads primaries with the CPU; the GPU snoops */
   s->width = w;
   s->height = h;
   s->format = format;
   s->pitch = (uint32_t) gs_align((uint64_t) w * cpp, GS_PITCH_ALIGN);
   /* The GPU moves blocks of 16x4 texels between tile memory and linear surfaces: whole rows of blocks must be mapped. */
   s->bytes = gs_align(s->pitch * gs_align(h, 4), GS_BYTES_ALIGN);
   return s->bytes <= GW_VA_END / 2;
}

/* Private data that came back from the kernel, possibly from another process or from a standard allocation of Windows. */
static inline int gs_valid(const void *data, size_t size, struct gw_surface *s)
{
   if (!data || size != sizeof(*s))
      return 0;
   memcpy(s, data, sizeof(*s));
   uint32_t cpp = gs_cpp(s->format);
   if (s->magic != GW_SURFACE_MAGIC || s->flags & ~(GW_CACHED | GW_PRIMARY) || s->modifier || s->rotation > 4 || !cpp || !s->width || !s->height ||
       s->width > GS_MAX_DIM || s->height > GS_MAX_DIM)
      return 0;
   uint32_t align = cpp > 4 ? 16 * cpp : 64;
   return !(s->pitch % align) && s->pitch >= (uint64_t) s->width * cpp && s->pitch <= GS_MAX_DIM * 32u && !(s->bytes % GG_PAGE_SIZE) &&
          s->bytes >= s->pitch * gs_align(s->height, 4) && s->bytes <= GW_VA_END / 2;
}
#endif
