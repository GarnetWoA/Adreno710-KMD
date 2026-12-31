#ifndef GARNET_COPY_H
#define GARNET_COPY_H
#include "display.h"
#include "colour.h"
#include "exec.h"

/* Executor only, aperture locked. wait returns zero on timeout.
 * 1 copied, 0 CPU fallback, -1 fatal: DMA may still be live, never release pages. */
int gpu_copy(struct ex *x, const struct dp_fb *fb, uint64_t pa, const uint64_t *pfns, uint32_t pitch, int (*wait)(void), const struct colour_tables *colour
#ifdef GW_SCALED
   , const struct dp_scale *scale /* NULL = native; else colour is never NULL and scale->colour says if it applies */
#endif
   );
#endif
