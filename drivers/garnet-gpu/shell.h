/* Seam between the KMDF shell and the hardware layer (hw_fake.c until M2). */
#ifndef GARNET_GPU_SHELL_H
#define GARNET_GPU_SHELL_H
#include <ntifs.h>
#include "core.h"

#define GG_TAG 'upGG'

extern const struct gg_ops gg_hw_ops;
extern const uint32_t gg_hw_caps; /* extra gg_query_flags */

/* Bring-up, without the lock. Sets core ring and marker_iova. Returns 0 or a gg_reason. */
uint32_t gg_hw_start(struct gg_core *c, uint32_t *stage, int *wrote_hw, uint32_t *wptr);

#ifdef GG_RESET
/* PASSIVE, lock held, state READY. 0 = the GPU is lost. */
int gg_hw_reset(struct gg_core *c, struct gg_reset_out *out, uint32_t op);
#endif

/* START must stop: leaving S0, or already LOST. Checked between bring-up stages. */
int gg_shell_stopping(void);

void gg_shell_release(void *ctx, struct gg_bo *bo);
#endif
