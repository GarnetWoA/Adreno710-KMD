#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "copy.h"
#include "../garnet-gpu/core.h"
#ifdef GW_RAM_SCAN
uint64_t hw_fb_ram;
#endif
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
static uint32_t ring[GG_RING_DWORDS], regs[65536], rows[2712];
static struct hw_info info = {.ring = ring, .marker_iova = 0xc1010200};
static struct ex x = {.hw = &info, .last_accepted = 99, .last_completed = 75};
static struct colour_tables tables;
static int uploads;
static int mapped, busy, fail, polls, published, flushed, reset, hung, recovered, fault, dead, late;
static uint32_t marker;
uint64_t hw_now(void) { return 0; }
void hw_early(struct hw_info *h) { (void)h; abort(); }
static uint64_t pages[3390];
static uint32_t source_pages = 3390;
static uint64_t target = 0xb8000000;
#ifdef GW_SCALED
#define NATIVE , NULL
static uint32_t shader[1024], shader_bytes;
#else
#define NATIVE
#endif
int hw_copy_map(const uint64_t *p, uint32_t n, uint64_t fb, uint32_t bytes)
{
   CHECK(!mapped && !busy && p == pages && n == source_pages && fb == target);
   CHECK(bytes == (published == 0 ? 0xca0000u : published == 1 ? 0xcb0000u : 0xcc0000u));
   return mapped = !fail;
}
void hw_colour(const void *code, uint32_t size, const void *data)
{
   CHECK(mapped && !busy && data==&tables && code && size && size<=4096);
#ifdef GW_SCALED
   memcpy(shader, code, shader_bytes = size);
#endif
   uploads++;
}
int hw_copy_unmap(void) { CHECK(mapped && !busy); mapped = 0; return 1; }
enum hw_result hw_install(uint32_t slot) { CHECK(!slot && mapped && !busy); flushed++; return HW_OK; }
enum hw_result hw_publish(uint32_t w)
{
   CHECK(mapped && !busy && flushed && w == info.wptr);
   published++;
   busy = 1;
   marker = ring[w-1];
   return HW_OK;
}
uint32_t hw_marker(void) { return marker; }
enum hw_result hw_gate(void)
{
   CHECK(mapped);
   if (hung) return HW_BUSY;
   if (fault) hw_fault.count++;
   if (++polls == 1) { if (reset) ex_reset_begin(&x); return HW_BUSY; }
   busy = 0;
   return HW_OK;
}
void hw_contain(void) { CHECK(dead && mapped); }
#ifdef GW_DDR_VOTE
static int stops;
int hw_stop(int test) { CHECK(dead && mapped && !test); stops++; return 1; }
struct hw_ddr hw_ddr = {.set = 2};
enum hw_result hw_ddr_vote(uint32_t index) { (void)index; return HW_OK; }
#endif
enum hw_result hw_recover(struct hw_info *h)
{
   CHECK(h == &info && mapped);
   if (dead) return HW_LOST;
   recovered++;
   busy = 0;
   return HW_OK;
}
struct hw_fault hw_fault;
static void noop(void) {}
#ifdef GW_DDR_VOTE
static uint64_t clock_now(void) { return 7 + 1000 * (uint64_t)polls; }
static const struct ex_os os = {noop, noop, NULL, NULL, clock_now};
#else
static const struct ex_os os = {noop, noop, NULL, NULL, NULL};
#endif
static int wait_copy(void) { CHECK(mapped && busy && !x.acked); return !hung && !late; }
static void check_stream(void)
{
   int passes = 0;
   unsigned events = 0, inval = 0;
   for (unsigned r = 0; r < info.wptr;) {
      uint32_t h = ring[r++], n = h & 0x3fff;
      if (h >> 28 == 4) {
         n &= 127;
         uint32_t a = h >> 8 & 65535;
         CHECK(__builtin_parity(h & 255) && __builtin_parity(h >> 8 & 0xfffff));
         for (unsigned i = 0; i < n; i++) regs[a+i] = ring[r+i];
      } else {
         unsigned op = h >> 16 & 127;
         CHECK(h == gg_pkt7(op, n));
         if (op == 0x46 && n == 1) {
            unsigned e = ring[r];
            if (e == 0x33) inval++;
            if (e == 0x21 || e == 0x20 || e == 0x19 || e == 0x18 || e == 0x1a) events++;
         }
         if (op == 0x2c) {
            CHECK(events >= 5 && inval && n == 1 && ring[r] == 3);
            CHECK(regs[0x8e07] == 0x68 && regs[0x88e5] == 0x20000000);
            CHECK(regs[0x8c00] == 0xf03000 && !regs[0x8c01] && regs[0x8400] == 0xf03000);
            CHECK(regs[0xb2d2] == 0x20000000 && regs[0xa9bf] == 0xf180 && regs[0xb2c0] == 0x500030);
            CHECK(regs[0xb2c1] == (678u << 15 | 1220) && regs[0xb2c4] == 0x28000);
            CHECK(regs[0x8c17] == 0x30 && regs[0x8c1a] == 305 && !(regs[0x8c18] & 63));
            CHECK(!regs[0x8401] && !regs[0x8403] && regs[0x8402] == 1219*256 && regs[0x8404] == 677*256);
            CHECK(regs[0x8406] == (677u << 16) + regs[0x8405] + 1219);
            for (unsigned j = 0; j < 678; j++) {
               unsigned dst = regs[0x8c18] - 0xc5200000 + regs[0x8405]*4 + j*19520;
               unsigned src = regs[0xb2c2] - 0xc1200000 + j*20480;
               CHECK(dst % 4880 == 0 && dst / 4880 < 2712 && src == dst / 4880 * 5120);
               CHECK(++rows[dst / 4880] == 1);
            }
            passes++;
         }
      }
      r += n;
   }
   CHECK(passes == 4 && events >= 10 && inval == 2 && marker && ring[info.wptr-4] == 0x08000031);
   for (unsigned i = 0; i < 2712; i++) CHECK(rows[i] == 1);
}
int main(void)
{
   x.os = &os;
   struct dp_fb fb = {NULL, 1220, 2712, 4880};
#define COPY() gpu_copy(&x, &fb, 0xb8000000, pages, 5120, wait_copy, NULL NATIVE)
   fail = 1;
   CHECK(!COPY() && !published);
   fail = 0;
   fb.pitch = 4884;
   CHECK(!COPY() && !published);
   fb.pitch = 4880;
#ifdef GW_DDR_VOTE
   x.gov.on = 1; /* its time is load for the dynamic clock */
#endif
   CHECK(COPY() && !mapped && published == 1 && polls == 2);
#ifdef GW_DDR_VOTE
   CHECK(x.gov.busy == 2000);
   x.gov.on = 0;
#endif
   check_stream();
   CHECK(x.last_accepted == 99 && x.last_completed == 75 && !x.running && !x.tail);
   for (unsigned p = 4896; p <= 4928; p += 32) {
      fb.pitch = p;
      CHECK(COPY() && !mapped);
   }
   reset = 1; polls = 0;
   CHECK(COPY() && x.resetting && !x.acked && !mapped && !busy);
   CHECK(!COPY() && published == 4);
   ex_restart(&x);
   late = 1; reset = polls = 0; /* done while this thread was not running: no reset */
   CHECK(COPY() == 1 && !recovered && !mapped);
   late = 0;
   hung = 1;
   CHECK(!COPY() && !busy && !mapped && recovered == 1 && !x.lost);
   hung = 0; fault = 1;
   CHECK(!COPY() && !mapped && !busy && !x.lost);
   fault=0; published=0; info.wptr=0; fb.pitch=4880;
   CHECK(gpu_copy(&x,&fb,0xb8000000,pages,5120,wait_copy,&tables NATIVE) && uploads==1 && !mapped);
   unsigned dispatches=0, loads=0;
   CHECK(uploads==1);
   for (unsigned j=0;j<65536;j++) regs[j]=0;
   for (unsigned j=0;j<info.wptr;) {
      uint32_t h=ring[j++], n=h & (h>>28==4 ? 127 : 16383);
      CHECK(n<=info.wptr-j && h!=gg_pkt7(0x2c,1));
      if (h==gg_pkt7(0x5c,n)) {
         CHECK(!(n&1));
         for (unsigned k=0;k<n;k+=2) {
            CHECK(ring[j+k]<65536);
            regs[ring[j+k]]=ring[j+k+1];
         }
      }
      if (h==gg_pkt7(0x34,3)) {
         CHECK(ring[j]==0x01b60000 && ring[j+1]==HW_COLOUR && !ring[j+2]);
         loads++;
      }
      if (h==gg_pkt7(0x33,4)) {
         CHECK(loads==1 && regs[0xa9b4]==HW_COLOUR && !regs[0xa9b5] && regs[0xa9bc]==6);
         CHECK(regs[0xa9d4]==0x700f && regs[0xa9d5]==1220 && regs[0xa9d7]==2712);
         CHECK(!ring[j] && ring[j+1]==305 && ring[j+2]==339 && ring[j+3]==1);
         dispatches++;
      }
      j+=n;
   }
   CHECK(dispatches==1);
   fb.height--;
   CHECK(!gpu_copy(&x,&fb,0xb8000000,pages,5120,wait_copy,&tables NATIVE) && uploads==1);
   fb.height++;
   CHECK(!gpu_copy(&x,&fb,0xb8000000,pages,5248,wait_copy,&tables NATIVE) && uploads==1);
   fb.pitch=4928; published=2;
   CHECK(!gpu_copy(&x,&fb,0xb8000000,pages,5120,wait_copy,&tables NATIVE) && uploads==1);
#ifdef GW_SCALED
   static const uint32_t sizes[2][4] = {{1080, 2400, 4352, 2550}, {720, 1600, 3072, 1200}};
   fb.pitch=4880;
   for (int k=0;k<4;k++) {
      const uint32_t *z=sizes[k&1];
      struct dp_scale scale;
      struct dp_image image={.width=z[0],.height=z[1],.pitch=z[2]};
      CHECK(dp_scale(&scale,&fb,&image));
      scale.colour=k>>1;
      source_pages=z[3];
      published=0; info.wptr=0; uploads=0;
      CHECK(gpu_copy(&x,&fb,0xb8000000,pages,z[2],wait_copy,&tables,&scale)==1 && uploads==1 && !mapped);
      const uint32_t want[]={scale.step[0],scale.start[0],scale.last[0],scale.step[1],scale.start[1],scale.last[1],z[2]};
      for (int j=0;j<7;j++) {
         int seen=0;
         for (uint32_t w=0;w<shader_bytes/4;w+=2) seen+=shader[w]==want[j] && shader[w+1]>>8==0x204cc0;
         CHECK(seen);
      }
      int stores=0, placeholders=0;
      for (uint32_t w=0;w<shader_bytes/4;w+=2) { stores+=shader[w+1]==0xc0c60d00; placeholders+=shader[w]>>8==0x5ca1ab; }
      CHECK(stores==(scale.colour ? 1 : 2) && !placeholders); /* the early end only without a transform, and undone after it */
      unsigned runs=0, size=0, units=0;
      for (unsigned j=0;j<info.wptr;) {
         uint32_t h=ring[j++], n=h & (h>>28==4 ? 127 : 16383);
         if (h==gg_pkt7(0x5c,n)) for (unsigned q=0;q<n;q+=2) if (ring[j+q]==0xa9bc) size=ring[j+q+1];
         if (h==gg_pkt7(0x34,3)) units=ring[j]>>22;
         if (h==gg_pkt7(0x33,4)) { CHECK(ring[j+1]==305 && ring[j+2]==339 && ring[j+3]==1); runs++; }
         j+=n;
      }
      CHECK(runs==1 && size*128==shader_bytes && units==size);
      published=0; uploads=0;
      CHECK(!gpu_copy(&x,&fb,0xb8000000,pages,z[2]+256,wait_copy,&tables,&scale));
      CHECK(!gpu_copy(&x,&fb,0xb8000000,pages,z[2],wait_copy,NULL,&scale));
      scale.height--;
      CHECK(!gpu_copy(&x,&fb,0xb8000000,pages,z[2],wait_copy,&tables,&scale) && !uploads && !published);
   }
   source_pages=3390; fb.pitch=4928; published=2;
#endif
#ifdef GW_FLIP_SWAP
   fb.pitch=4880; info.wptr=0;
   for (int k=0;k<2;k++) {
      published=0;
      target=k ? 0xb99e0000 : 0xb8ca0000;
      CHECK(gpu_copy(&x,&fb,target,pages,5120,wait_copy,NULL NATIVE)==1 && !mapped);
   }
   published=0;
   CHECK(!gpu_copy(&x,&fb,0xb8ca1000,pages,5120,wait_copy,NULL NATIVE) && !published);
#ifdef GW_RAM_SCAN
   CHECK(!gpu_copy(&x,&fb,0,pages,5120,wait_copy,NULL NATIVE) && !gpu_copy(&x,&fb,0x90010000,pages,5120,wait_copy,NULL NATIVE) && !published);
   hw_fb_ram=target=0x90010000;
   CHECK(gpu_copy(&x,&fb,target,pages,5120,wait_copy,NULL NATIVE)==1 && !mapped);
   hw_fb_ram=0; published=0;
#endif
   target=0xb8000000; fb.pitch=4928; published=2;
#else
   CHECK(!gpu_copy(&x,&fb,0xb8ca0000,pages,5120,wait_copy,NULL NATIVE));
#endif
   dead = hung = 1;
   CHECK(COPY() == -1 && x.lost && mapped && busy);
#ifdef GW_DDR_VOTE
   CHECK(stops == 1);
#endif
   puts("COPY PASS");
}
