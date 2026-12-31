/* hw.h without hardware, for the first load (E2): no MMIO, no SCM, no interrupt. Jobs "finish" at once and execute nothing. */
#include <ntddk.h>
#include "../garnet-gpu/hw.h"
#include "../garnet-gpu/core.h"

static uint32_t ring[GG_RING_DWORDS], marker;

const int hw_keeps_state = 1;

enum hw_result hw_start(struct hw_info *out, int (*stopping)(void))
{
   UNREFERENCED_PARAMETER(stopping);
   RtlZeroMemory(out, sizeof(*out));
   out->ring = ring;
   return HW_OK;
}
int hw_root_entry(uint32_t slot, uint32_t index, uint64_t table_pa)
{
   return slot && slot < HW_SLOTS && index < 2 && !(table_pa & 0xfff) && !(table_pa >> 36);
}
void hw_tables_written(const void *va, uint32_t bytes) { UNREFERENCED_PARAMETER(va); UNREFERENCED_PARAMETER(bytes); KeMemoryBarrier(); }
enum hw_result hw_install(uint32_t slot) { return slot < HW_SLOTS ? HW_OK : HW_LOST; }
enum hw_result hw_publish(uint32_t wptr) { marker = ring[wptr - 1]; return HW_OK; } /* the envelope ends with the token */
uint32_t hw_marker(void) { return marker; }
struct hw_fault hw_fault;
enum hw_result hw_gate(void) { return HW_OK; }
int hw_peek(uint32_t va, void *to, uint32_t bytes) { UNREFERENCED_PARAMETER(va); UNREFERENCED_PARAMETER(to); UNREFERENCED_PARAMETER(bytes); return 0; }
uint32_t hw_dump(void *to, uint32_t bytes) { UNREFERENCED_PARAMETER(to); UNREFERENCED_PARAMETER(bytes); return 0; }
void hw_contain(void) { }
void hw_retire(struct hw_info *c) { UNREFERENCED_PARAMETER(c); }
enum hw_result hw_fresh(void) { return HW_OK; }
enum hw_result hw_resume(struct hw_info *out) { UNREFERENCED_PARAMETER(out); return HW_LOST; }
void hw_release(void) { }
enum hw_result hw_recover(struct hw_info *c) { c->wptr = 0; return HW_OK; }
