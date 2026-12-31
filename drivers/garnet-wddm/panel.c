/* DSI0 command FIFO transport. Serialized by B.mutex.
 * Sequence: Linux msm/dsi/dsi_host.c dsi_set_tx_power_mode, dsi_wait4video_done, dsi_cmd_fifo_trigger, dsi_cmd_dma_tx
 * (FIFO path tested on this phone, DSI 6G 2.6). No memory DMA. CTRL is not written: firmware leaves CMD_MODE_EN set.
 * Stages in the log: 1 first reads, 2 command start, 3 frame wait, 4 setup, 5 trigger gates, 6 DONE wait,
 * 7 cleanup, 8 check, 9 next frame seen. */
/* 2-6 ms after VIDEO_DONE at every rate; at 120 Hz this is in active video. */
enum { VIDEO_US = 70000, DMA_US = 200000, POLL_US = 50, BLANK_US = 2000, LATE_US = 6000, TRIES = 8 };
#define VIDEO_DONE 0x10000u
#define DMA_DONE 1u
#define CMD_BUSY 7u
#define CONTENTION 0x80000000u
#define LP_EMPTY 0x1000u /* commands go LP. The HS lane FIFOs carry the picture: not empty while it runs (1210, OBSERVED 0.0.38.0) */
#define FIFO_ERRORS 0xCCCC4489u /* every overflow and underflow bit of FIFO_STATUS */
#define PLL_UNLOCKED 0x10000u
/* The state firmware leaves. profile() proves it right before the writes, so restoring these restores the originals. */
#define LEFT_CMD 0x14000000u /* CMD_DMA_CTRL: low power. Read back may lie (Linux): never gate on it after a write */
#define LEFT_LEN 4u
#define LEFT_TRIG 0x80000004u

static struct panel_state {
   int armed, pending, dead, mapped;
   unsigned stage, off, val, data;
   unsigned long long clear;
} panel;
static unsigned panel_fail(unsigned reason)
{
   bl_restore();
   if (!panel.dead) io_log(panel.stage, reason, (unsigned long long)panel.off << 32 | panel.val);
   panel.dead = 1;
   if (panel.mapped) io_close();
   panel.mapped = 0;
   return reason;
}
static int panel_check(unsigned count)
{
   REPLY r;
   run_plan(&r, count, io_read, NULL);
   if (r.reason) {
      io_log(100 + r.stop, r.reason, panel.stage);
      return 0;
   }
   return 1;
}
static int clocks(void) { return panel_check(10); } /* the targets before DSI_PAGE */
static int rd(unsigned off, unsigned *v)
{
   *v = 0;
   int ok = io_read(NULL, DSI_PAGE, off, v) && *v != ~0u;
   panel.off = off;
   panel.val = *v;
   return ok;
}
static int want(unsigned off, unsigned mask, unsigned value)
{
   unsigned v;
   return rd(off, &v) && (v & mask) == value;
}
static int same(unsigned off, unsigned value) { return want(off, ~0u, value); }
static int fifo_idle(void) { return want(0x00c, LP_EMPTY | FIFO_ERRORS, LP_EMPTY) && want(0x120, PLL_UNLOCKED, 0); }
/* The probe's gates and values, plus the rest of the firmware state the sequence relies on. */
static int profile(void)
{
   return panel_check(NTARGET) && same(0x000, 0x20060000) && same(0x004, 0x1f7) && same(0x010, 0x02009130) &&
      same(0x11c, 0x23f) && same(0x03c, LEFT_CMD) && same(0x04c, LEFT_LEN) && same(0x084, LEFT_TRIG) &&
      want(0x008, CONTENTION | CMD_BUSY, 0) && want(0x110, ~VIDEO_DONE, 0) && same(0x1dc, 0) && fifo_idle();
}
static int put(unsigned off, unsigned v) { return clocks() && io_write(off, v); }
static int set_reg(unsigned off, unsigned v) { return put(off, v) && same(off, v); }
/* Only with the command engine idle: before the trigger, or after a clean DONE. */
static int restore(void)
{
   if (!set_reg(0x15c, 0) || !put(0x1ec, 1)) return 0;
   io_pause(1);
   return put(0x1ec, 0) && set_reg(0x04c, LEFT_LEN) && set_reg(0x084, LEFT_TRIG) && put(0x03c, LEFT_CMD);
}
static unsigned abort_setup(void)
{
   panel_fail(BL_ERROR); /* logs the cause and unmaps */
   if ((panel.mapped = io_open()) && clocks() && want(0x008, CMD_BUSY, 0)) restore();
   if (panel.mapped) io_close();
   panel.mapped = 0;
   return BL_ERROR;
}
/* Every wait ends on time or, with a stopped timer, on the iteration cap. */
static unsigned wait_frame(void)
{
   unsigned irq;
   /* A frame can end right after the clear: that one is fresh. A bit that a second clear does not remove is not. */
   panel.clear=io_time();
   if (!put(0x110, VIDEO_DONE) || !rd(0x110, &irq) || (irq & ~VIDEO_DONE)) return BL_ERROR;
   if (irq && (!put(0x110, VIDEO_DONE) || !want(0x110, ~0u, 0))) return BL_ERROR;
   unsigned long long until = io_time() + VIDEO_US;
   for (unsigned n = 0; n < VIDEO_US / POLL_US; n++) {
      unsigned long long poll=io_time();
      if (!clocks() || !rd(0x110, &irq) || (irq & ~VIDEO_DONE)) return BL_ERROR;
      if (irq) return BL_DONE;
      if (poll>=until) break;
      panel.clear=poll; /* sticky VIDEO_DONE could be as old as the last empty poll */
      io_pause(POLL_US);
   }
   return BL_TIMEOUT;
}
static unsigned wait_dma(void)
{
   unsigned irq = 0, s = 0, fifo = 0, clk = 0;
   unsigned long long until = io_time() + DMA_US;
   for (unsigned n = 0; n < DMA_US / POLL_US; n++) {
      if (!clocks() || !rd(0x110, &irq) || (irq & ~(VIDEO_DONE | DMA_DONE)) || !rd(0x008, &s) || (s & CONTENTION))
         return BL_ERROR;
      if ((irq & DMA_DONE) && !(s & CMD_BUSY)) { /* a lane may drain a little later: poll on; a failed read is a fault */
         if (!rd(0x00c, &fifo) || !rd(0x120, &clk)) return BL_ERROR;
         if ((fifo & (LP_EMPTY | FIFO_ERRORS)) == LP_EMPTY && !(clk & PLL_UNLOCKED)) return BL_DONE;
      }
      if (io_time()>=until) break;
      io_pause(POLL_US);
   }
   return !(irq & DMA_DONE) ? BL_TIMEOUT : s & CMD_BUSY ? BL_BUSY : BL_RESIDUE;
}
int panel_ready(void)
{
   if (panel.dead) return 0;
   panel.stage = 1;
   io_log(1, 0, 0); /* on disk before the first MMIO read */
   if (panel.pending || !(panel.mapped = io_open()) || !profile()) {
      panel_fail(BL_ERROR);
      return 0;
   }
   io_close();
   panel.mapped = 0;
   panel.armed = 1;
   return 1;
}
unsigned panel_lp(ULONG header, ULONG data, unsigned deadline_ms)
{
   unsigned v = (data & 0xff00) | ((data >> 16) & 255), r;
   if (panel.dead) return BL_ERROR;
   panel.stage = 2;
   panel.data = data;
   if (!panel.armed || panel.pending || deadline_ms != DMA_US / 1000 || header != 0xc0390003 ||
       (data & 0xff0000ff) != 0xff000051 || v < 52 || v > 2047)
      return panel_fail(BL_ERROR);
   io_log(2, 0, data);
   if (!(panel.mapped = io_open()) || !profile()) return panel_fail(BL_ERROR);
   for (unsigned n = 1;; n++) {
   panel.stage = 3;
   r = wait_frame();
   if (r != BL_DONE) return panel_fail(r);
   unsigned long long frame = panel.clear;
   bl_boost();
   io_pause(BLANK_US); /* Linux sends 2-4 ms after the frame */
   if (!profile()) return panel_fail(BL_ERROR);
   panel.stage = 4;
   if (!set_reg(0x084, 4) || !put(0x03c, LEFT_CMD) || !set_reg(0x15c, 0x30006) || !put(0x17c, header) ||
       !put(0x17c, data) || !set_reg(0x04c, 8))
      return abort_setup();
   panel.stage = 5;
   if (!want(0x008, CONTENTION | CMD_BUSY, 0) || !want(0x110, ~VIDEO_DONE, 0) || !same(0x004, 0x1f7) ||
       !same(0x028, 0x0aa80010) || !same(0x02c, PANEL_TOTAL) || !same(0x100, 0) || !same(0x104, 0) || !same(0x1e8, 0) ||
       !same(0x084, 4) || !same(0x15c, 0x30006) || !same(0x04c, 8))
      return abort_setup();
   if (!clocks()) return abort_setup();
   if (io_time() - frame < LATE_US) { /* last check after the clock reads */
      if (!io_write(0x090, 1)) return abort_setup();
      bl_restore();
      break;
   }
   bl_restore();
   if (!restore()) return abort_setup();
   if (n == TRIES) {
      io_log(5, BL_LATE, io_time() - frame);
      io_close();
      panel.mapped = 0;
      return BL_LATE;
   }
   }
   panel.stage = 6;
   r = wait_dma();
   if (r != BL_DONE) return panel_fail(r); /* triggered: no more writes */
   panel.pending = 1;
   io_close();
   panel.mapped = 0;
   return BL_DONE;
}
int panel_finish(void)
{
   unsigned irq, fifo, tpg;
   if (panel.dead) return 0;
   panel.stage = 7;
   if (!panel.pending || !(panel.mapped = io_open()) || !clocks() || !want(0x008, CMD_BUSY, 0) || !fifo_idle() ||
       !rd(0x00c, &fifo) || !rd(0x1dc, &tpg) || !rd(0x110, &irq) || (irq & ~VIDEO_DONE) != DMA_DONE)
      goto fail;
   io_log(7, 0, (unsigned long long)fifo << 32 | tpg); /* record only: unknown after a send */
   if (!put(0x110, DMA_DONE) || !restore()) goto fail;
   panel.stage = 8;
   if (!want(0x008, CONTENTION | CMD_BUSY, 0) || !want(0x110, ~VIDEO_DONE, 0) || !same(0x004, 0x1f7) || !fifo_idle())
      goto fail;
   panel.stage = 9;
   if (wait_frame() != BL_DONE) goto fail; /* the picture is still being sent */
   io_close();
   panel.mapped = panel.pending = 0;
   io_log(9, BL_DONE, panel.data);
   return 1;
fail:
   panel_fail(BL_ERROR);
   return 0;
}
