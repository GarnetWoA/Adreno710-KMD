/* Real flip, stages 3 and later: which picture may go to the pipe, and the flip itself. Portable. In the driver only with flip-swap.
 * The caller holds the panel gate (rf_enter): a rate change needs CTL_FLUSH == 0, and drains with fp_drain() first. */
#pragma once
#include "flip.h"
#define FP_BASE   0xb8000000u
#define FP_SIZE   0x02b00000u /* reservation of the UEFI image */
#define FP_HOME   0x00ca0000u /* 4880 x 2712 of UEFI, in 64 KiB blocks: never given to Windows (stop, bugcheck, copies) */
#define FP_STRIDE 4880u
#define FP_WAIT   3u          /* frames a flush may stay pending */
#define FP_CTL_VIG0 1u        /* CTL_FLUSH bit 0 */

#ifndef GW_FLIP_SWAP /* for direct flips, stage 7 */
struct fp_want { uint64_t address, bytes; unsigned width, height, pitch, format; int colour, contiguous, cached; };
/* 1 = the pipe can fetch it as it is. Anything else goes through the copy. */
static int fp_direct(const struct fp_want *w) {
   uint64_t end=w->address+w->bytes;
   return !w->colour && w->contiguous && !w->cached && w->width==1220 && w->height==2712 && w->pitch==5120 &&
          (w->format==87 || w->format==88) && w->bytes>=(uint64_t)w->pitch*w->height && !(w->address&0xffff) && end>w->address &&
          w->address>=FP_BASE+FP_HOME && end<=(uint64_t)FP_BASE+FP_SIZE;
}
#endif
enum fp_state { FP_IDLE, FP_PENDING, FP_DONE, FP_LOST };
struct fp {
   const struct rf_io *io;
   unsigned address, stride;     /* what the pipe shows */
   unsigned next, next_stride, frame;
   int pending, lost;            /* lost: no direct flip until the next driver start */
};
static void fp_init(struct fp *f, const struct rf_io *io) { *f=(struct fp){.io=io,.address=FP_BASE,.stride=FP_STRIDE}; }
static int fp_put(struct fp *f, unsigned address, unsigned stride) {
   const struct rf_io *i=f->io;
   if (!i->gates()) return 0;
   f->next=address; f->next_stride=stride; f->frame=i->read(RF_INTF+0xac);
   /* Double buffered: nothing is used before the flush, so the order and a slow thread do not matter. */
   if (!i->write(FL_VIG0+0x14,address) || !i->write(FL_VIG0+0x24,stride)) return 0;
   if (i->read(FL_VIG0+0x14)!=address || i->read(FL_VIG0+0x24)!=stride) return 0;
   f->pending=1;
   return i->write(RF_CTL+0x18,FP_CTL_VIG0);
}
/* 0 = not started: copy this frame instead. One flip at a time. */
static int fp_flip(struct fp *f, unsigned address, unsigned stride) {
   if (f->lost || f->pending || !f->io->gates() || f->io->read(RF_CTL+0x18)) return 0;
   if (fp_put(f,address,stride)) return 1;
   f->lost=1;
   return 0;
}
/* Once per tick and before the next flip. FP_DONE once per flip: only then is the old buffer free and the PresentId told. */
static enum fp_state fp_poll(struct fp *f) {
   const struct rf_io *i=f->io;
   if (f->lost) return FP_LOST;
   if (!f->pending) return FP_IDLE;
   if (!i->gates()) { f->lost=1; return FP_LOST; }
   unsigned frames=i->read(RF_INTF+0xac)-f->frame;
   if (!(i->read(RF_CTL+0x18)&FP_CTL_VIG0)) {
      f->pending=0;
      if (i->read(FL_VIG0+0xa4)!=f->next) { f->lost=1; return FP_LOST; } /* flush gone, other address in use */
      f->address=f->next; f->stride=f->next_stride;
      return FP_DONE;
   }
   if (frames>FP_WAIT) { f->lost=1; return FP_LOST; }
   return FP_PENDING;
}
/* Before a rate change, panel off or stop. Up to FP_WAIT + 1 frames at 60 Hz. */
static int fp_drain(struct fp *f) {
   for (unsigned n=0;f->pending && !f->lost && n<700;n++) {
      if (fp_poll(f)==FP_PENDING) f->io->delay(100);
   }
   return !f->pending && !f->lost;
}
/* Back to the UEFI framebuffer: stop, release, anything unexpected. Tried even when lost. No wait at the end: also for the stop screen. */
static int fp_home(struct fp *f, int wait) {
   if (wait) fp_drain(f);
   if (f->address==FP_BASE && f->stride==FP_STRIDE && !f->pending && !f->lost) return 1;
   if (!f->io->gates() || f->io->read(RF_CTL+0x18)) return 0;
   int ok=fp_put(f,FP_BASE,FP_STRIDE), lost=f->lost;
   f->lost=0;
   if (ok && wait) ok=fp_drain(f);
   f->lost|=lost | !ok;
   return ok;
}
