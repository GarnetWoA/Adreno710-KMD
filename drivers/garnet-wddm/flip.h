/* Real flip, stage 1: what the display pipe looks like in Windows. Reads only. Portable; host test in test_flip.c.
 * Expected values: firmware dump of the same panel (PLAN.md, question 1). */
#pragma once
#include "refresh.h"
#define FL_VIG0 0x0ae05000u
#define VP_MDSS 0x0ae00000u
#define VP_MDP  0x0ae01000u
struct fl_reg { unsigned at, want, must; }; /* must: a different value ends the plan as written */
/* CTL0 first: its page is known to answer. VIG0 is touched only if CTL0 names it as the pipe that is fetching. */
static const struct fl_reg fl_ctl[] = {
   {RF_CTL+0x018,0,1},           /* FLUSH: nothing pending */
   {RF_CTL+0x0fc,0x00010000,1},  /* FETCH_PIPE_ACTIVE: VIG0 alone */
   {RF_CTL+0x000,0x01000005,1},  /* LAYER0 */
   {RF_CTL+0x014,0xf0000000,0},  /* TOP */
   {RF_CTL+0x0e8,1,1},           /* DSC_ACTIVE */
   {RF_CTL+0x0f4,2,1},           /* INTF_ACTIVE: INTF1 */
};
static const struct fl_reg fl_pipe[] = {
#if defined(GW_FLIP_TRIAL) || defined(GW_FLIP_SWAP)
   {FL_VIG0+0x170,0,1},          /* MULTIRECT: require reset state */
#endif
   {FL_VIG0+0x000,0x0a9804c4,1}, /* SRC_SIZE 2712 x 1220 */
   {FL_VIG0+0x008,0,1},          /* SRC_XY */
   {FL_VIG0+0x00c,0x0a9804c4,1}, /* OUT_SIZE */
   {FL_VIG0+0x010,0,1},          /* OUT_XY */
   {FL_VIG0+0x014,0xb8000000,1}, /* SRC0_ADDR */
   {FL_VIG0+0x024,0x00001310,1}, /* YSTRIDE0: 4880 */
   {FL_VIG0+0x030,0x000237ff,1}, /* FORMAT */
   {FL_VIG0+0x034,0x03020001,1}, /* UNPACK */
   {FL_VIG0+0x038,0x80000000,1}, /* OP_MODE */
   {FL_VIG0+0x0a4,0xb8000000,1}, /* address in use (name INFERRED) */
   {FL_VIG0+0x044,0xc0000101,0}, /* UBWC_STATIC_CTRL */
   {FL_VIG0+0x048,0x00000087,0}, /* FETCH_CONFIG */
   {FL_VIG0+0x06c,0x00000001,0}, /* QOS_CTRL */
};
enum { FL_OK, FL_GATES, FL_CTL, FL_PIPE, FL_MOVING };
typedef void (*fl_log)(unsigned at, unsigned value, unsigned want);
/* Gates before every read: a stopped clock hangs the bus. */
static int fl_part(const struct rf_io *io, const struct fl_reg *r, unsigned n, int bad, fl_log log) {
   int result=FL_OK;
   for (unsigned j=0;j<n;j++) {
      if (!io->gates()) return FL_GATES;
      unsigned v=io->read(r[j].at);
      if (!io->gates()) return FL_GATES;
      unsigned again=io->read(r[j].at);
      log(r[j].at,v,r[j].want);
#ifdef GW_FLIP_TRIAL
      if (v!=again) return FL_MOVING;
      if (v!=r[j].want) return bad;
#else
      if (v!=again) { log(r[j].at,again,r[j].want); if (r[j].must && !result) result=FL_MOVING; }
      if (r[j].must && v!=r[j].want) result=bad;
#endif
   }
   return result;
}
static int fl_probe_ctl(const struct rf_io *io, fl_log log) { return fl_part(io,fl_ctl,sizeof(fl_ctl)/sizeof(fl_ctl[0]),FL_CTL,log); }
static int fl_probe_pipe(const struct rf_io *io, fl_log log) { return fl_part(io,fl_pipe,sizeof(fl_pipe)/sizeof(fl_pipe[0]),FL_PIPE,log); }
