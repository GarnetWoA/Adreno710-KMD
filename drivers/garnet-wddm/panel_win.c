/* Four fixed uncached mappings, DSI alone writable. B.mutex serializes all access. */
#define STAGE_B
#include "panel_plan.h"
static const unsigned panel_pages[] = {GCC_PAGE, GDSC_PAGE, DISPCC_PAGE, DSI_PAGE};
static volatile ULONG *panel_map[4];
static void io_close(void)
{
   for (unsigned j = 0; j < 4; j++) if (panel_map[j]) {
      MmUnmapIoSpace((PVOID)panel_map[j], PAGE_SIZE);
      panel_map[j] = NULL;
   }
}
static int io_open(void)
{
#ifdef GW_REFRESH
   if (rf_panel.dead) return 0;
#endif
   for (unsigned j = 0; j < 4; j++) {
      PHYSICAL_ADDRESS pa = {.QuadPart = panel_pages[j]};
      panel_map[j] = MmMapIoSpaceEx(pa, PAGE_SIZE, PAGE_NOCACHE | (j == 3 ? PAGE_READWRITE : PAGE_READONLY));
      if (!panel_map[j]) { io_close(); return 0; }
   }
   return 1;
}
static int io_read(void *ctx, unsigned page, unsigned off, unsigned *v)
{
   UNREFERENCED_PARAMETER(ctx);
   for (unsigned j = 0; j < 4; j++) if (page == panel_pages[j]) {
      *v = READ_REGISTER_ULONG(panel_map[j] + off / 4);
      return 1;
   }
   return 0;
}
static int io_write(unsigned off, unsigned v)
{
   if (off == 0x90) __dsb(_ARM64_BARRIER_SY);
   WRITE_REGISTER_ULONG(panel_map[3] + off / 4, v);
   return 1; /* MMIO bus faults cannot be caught here. */
}
static ULONGLONG io_time(void)
{
   ULONGLONG qpc;
   return KeQueryInterruptTimePrecise(&qpc) / 10;
}
static void io_pause(unsigned us)
{
   /* Busy wait: a sleep can last a whole frame (15.6 ms tick), and the send must follow the frame closely. */
   for (; us > 50; us -= 50) KeStallExecutionProcessor(50);
   KeStallExecutionProcessor(us);
}
/* Saved at once: a crash in the next access must leave the stage on disk. After the first good send only faults: the slider sends many. */
static void io_log(unsigned stage, unsigned reason, unsigned long long info)
{
   if (B.valid && stage < 100 && (!reason || reason == BL_DONE)) return;
   bl_restore();
   note(L_CALL, 0x5100 + stage, reason, info);
#ifndef GW_FLIP_TRIAL
   save_journal();
#endif
}
#include "panel.c"
