/* Private data between the Garnet user-mode driver and the WDDM miniport, v1. No pointers, same layout for every client.
 * Reuses struct gg_ib and struct gg_query_out of the KMDF ABI. */
#ifndef GARNET_WDDM_ABI_H
#define GARNET_WDDM_ABI_H
#include "../garnet-gpu/garnet_gpu_abi.h"

#define GW_MAGIC 0x31574747u /* "GGW1" */
#define GW_VA_END 0x80000000ull
#define GW_CACHED 1u /* CPU mapping cached, GPU snoops; only with GG_CAP_CACHED */

/* CreateAllocation, one per allocation. */
struct gw_alloc { uint32_t magic, flags /* 0 or GW_CACHED */; uint64_t bytes; };
/* Same call, when another process, DWM or the display must understand the pixels. The size tells the two apart. The KMD checks it, keeps it,
 * returns it when the allocation is opened, and fills it for the standard allocations Windows creates. First version: linear only. */
#define GW_SURFACE_MAGIC 0x32574747u /* "GGW2" */
#define GW_PRIMARY 2u                /* may be scanned out */
struct gw_surface { uint32_t magic, flags; uint64_t bytes; uint32_t width, height, pitch, format /* DXGI_FORMAT */, modifier /* 0 = linear */, rotation /* of the display mode a primary is for: DXGI_DDI_MODE_ROTATION = D3DDDI_ROTATION; 0 = none */; };
/* SubmitCommandVirtual: header, then count IBs. Without private data the DMA buffer itself is the only IB. */
struct gw_submit { uint32_t magic, count /* high half: command buffers reset before their job was done, since the last submission */; };
/* Optional between header and IBs, identified by exact private size. */
struct gw_progress { uint64_t value, early; };
/* gg_ib.reserved: this sum of the IB as submitted, 0 = none. Never 0 itself. */
#define GW_SUM_START 0x811c9dc5u
static inline uint32_t gw_ib_sum(uint32_t sum, const uint32_t *w, uint32_t n)
{
   while (n--)
      sum = (sum ^ *w++) * 0x01000193u;
   return sum ? sum : 1;
}
/* DXGKQAITYPE_UMDRIVERPRIVATE returns struct gg_query_out. */
#endif
