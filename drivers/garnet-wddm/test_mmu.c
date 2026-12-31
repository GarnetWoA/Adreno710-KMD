/* Host tests of mmu.c. A model walker with a TLB that keeps entries until the next root switch. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mmu.h"
#include "../garnet-gpu/core.h"

#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define USER 1ull

static uint64_t mem[64][512]; /* "physical" page n + 0x100 */
#define PA(n) ((uint64_t)((n) + 0x100) << 12)
static uint64_t slots[HW_SLOTS][2];
static uint32_t waited[64], nwait, cleaned;
static struct mmu m;

int hw_root_entry(uint32_t slot, uint32_t index, uint64_t pa)
{
   CHECK(slot && slot < HW_SLOTS && index < 2 && !(pa & 0xfff));
   slots[slot][index] = pa;
   return 1;
}
void hw_tables_written(const void *va, uint32_t bytes)
{
   uintptr_t at = (uintptr_t)va;
   CHECK(!bytes || (at >= (uintptr_t)mem && at + bytes <= (uintptr_t)(mem + 64)));
   cleaned += bytes;
}
static volatile uint64_t *watch; /* must still be live when the wait runs */
static void wait_idle(uint32_t slot) { waited[nwait++ % 64] = slot; if (watch) CHECK(*watch & 1); }

static uint64_t walk(uint32_t slot, uint32_t va)
{
   uint64_t t = slots[slot][va >> 30];
   if (!t) return 0;
   uint64_t e = mem[(t >> 12) - 0x100][va >> 21 & 511];
   if ((e & 3) != 3) return 0;
   e = mem[(e >> 12 & 0xffffff) - 0x100][va >> 12 & 511];
   return (e & 0xfff) == 0x443 ? e & ~0xfffull : 0;
}
static int put(struct mmu_process *p, uint32_t level, uint32_t page, uint32_t index, uint64_t flags, uint64_t pfn, int initial)
{
   struct mmu_pte e = {flags, pfn};
   uint32_t before = cleaned;
   int ok = mmu_update(&m, p, level, mem[page], PA(page), index, 1, &e, 0, initial);
   CHECK(!ok || cleaned == before + 8);
   return ok;
}

int main(void)
{
   m.wait = wait_idle;
   memset(mem, 0xff, sizeof(mem)); /* new tables hold garbage */
   struct mmu_process *a = mmu_create(&m), *b = mmu_create(&m);
   struct mmu_pte none = {0, 0};
   CHECK(a && b && a->slot == 1 && b->slot == 2);

   /* Two processes, same VA, different pages; a = tables 0..2, b = tables 3..5 */
   for (int i = 0; i < 2; i++) {
      struct mmu_process *p = i ? b : a;
      uint32_t t = i * 3;
      CHECK(mmu_update(&m, p, 2, mem[t], PA(t), 0, 2, &none, 1, 1) && mmu_update(&m, p, 1, mem[t + 1], PA(t + 1), 0, 512, &none, 1, 1) &&
            mmu_update(&m, p, 0, mem[t + 2], PA(t + 2), 0, 512, &none, 1, 1));
      CHECK(!nwait);
      CHECK(put(p, 2, t, 1, USER, 0x100 + t + 1, 0) && put(p, 1, t + 1, 3, USER, 0x100 + t + 2, 0) && put(p, 0, t + 2, 5, USER, 0xabc000 + i, 0));
      CHECK(!nwait && !walk(p->slot, 0x40605000)); /* mapping never waits; not installed yet */
      CHECK(mmu_set_root(&m, p, PA(t)) && nwait == 1 && waited[0] == p->slot && mmu_set_root(&m, p, PA(t)) && nwait == 1);
      nwait = 0;
   }
   CHECK(walk(1, 0x40605000) == 0xabc000ull << 12 && walk(2, 0x40605000) == 0xabc001ull << 12);
   CHECK(!walk(1, 0x00605000) && !walk(1, 0x40606000));
   CHECK(mem[2][5] == (0xabc000ull << 12 | 0x443) && mem[1][3] == (PA(2) | 3) && cleaned);

   /* Changing or removing a live entry waits for that process; writing the same value does not */
   CHECK(put(a, 0, 2, 5, USER, 0xabc000, 0) && !nwait);
   watch = &mem[2][5];
   CHECK(put(a, 0, 2, 5, 0, 0, 0) && nwait == 1 && waited[0] == 1 && !walk(1, 0x40605000));
   watch = 0;
   CHECK(put(NULL, 0, 5, 5, 0, 0, 0) && nwait == 2 && waited[1] == 0); /* owner unknown: any job */
   CHECK(put(a, 2, 0, 0, USER, 0x101, 0) && walk(1, 0x00605000) == 0 && slots[1][0] == PA(1) && !slots[2][0]); /* live root is mirrored */

   watch = &mem[1][3]; nwait = 0; CHECK(put(a, 1, 1, 3, 0, 0, 0) && nwait == 1);
   watch = &mem[0][0]; CHECK(put(a, 2, 0, 0, 0, 0, 0) && nwait == 2 && !slots[1][0]);
   watch = 0; CHECK(put(a, 2, 0, 0, USER, 0x101, 0));

   /* A new root replaces the old one; later writes to the old one do not reach the slot */
   CHECK(mmu_update(&m, a, 2, mem[6], PA(6), 0, 2, &none, 1, 1) && put(a, 2, 6, 1, USER, 0x101, 0) && mmu_set_root(&m, a, PA(6)));
   CHECK(slots[1][0] == 0 && slots[1][1] == PA(1));
   CHECK(mmu_set_root(&m, a, PA(0)) && slots[1][0] == PA(1) && mmu_set_root(&m, a, PA(6)) && !slots[1][0]); /* the old one is remembered */
   CHECK(put(a, 2, 0, 1, 0, 0, 0) && slots[1][1] == PA(1));

   /* T14: everything we never declared is refused and remembered */
   CHECK(!a->bad);
   static const uint64_t flags[] = {1 | 2, 1 | 8, 1 | 4 | 8, 1 | 16, 1 | 1 << 5, 1 | 1 << 10, 1 | 1 << 11, 1 | 1 << 17, 1 | 1ull << 40};
   for (uint32_t i = 0; i < sizeof(flags) / sizeof(flags[0]); i++) {
      a->bad = 0;
      CHECK(put(a, 0, 2, 7, flags[i], 1, 0) && a->bad && mem[2][7] == 0);
   }
   a->bad = 0; CHECK(put(a, 0, 2, 7, USER, 1 << 24, 0) && a->bad && !mem[2][7]);
   a->bad = 0; CHECK(put(a, 0, 2, 7, 2, 1 << 24, 0) && !a->bad && !mem[2][7]); /* invalid entry: the rest is ignored */
   a->bad = 0; CHECK(put(a, 0, 2, 7, USER | 4, 0x123, 0) && !a->bad && mem[2][7] == (0x123ull << 12 | 0x747)); /* cached, snooped */
   CHECK(put(a, 0, 2, 7, 0, 0, 0) && put(a, 1, 1, 9, USER | 4, 0x102, 0) && !a->bad && mem[1][9] == (PA(2) | 3) && put(a, 1, 1, 9, 0, 0, 0));
   uint64_t guard = mem[3][0];
   CHECK(!mmu_update(&m, a, 3, mem[2], PA(2), 0, 1, &none, 1, 0) && !mmu_update(&m, a, 0, mem[2], PA(2), 511, 2, &none, 1, 0) &&
         !mmu_update(&m, a, 2, mem[0], PA(0), 1, 2, &none, 1, 0) && !mmu_update(&m, a, 0, NULL, PA(2), 0, 1, &none, 1, 0) &&
         !mmu_update(&m, a, 0, mem[2], PA(2), 1, 0xffffffff, &none, 1, 0));
   CHECK(mem[3][0] == guard);

   /* T13: death clears the slot; the next owner starts empty; all 63 slots usable, then a clean failure */
   nwait = 0;
   CHECK(mmu_update(&m, NULL, 2, mem[9], PA(9), 0, 2, &none, 1, 1) && mmu_set_root(&m, a, PA(9)));
   CHECK(mmu_update(&m, NULL, 2, mem[7], PA(7), 0, 2, &none, 1, 1) && mmu_set_root(&m, a, PA(7)) && put(a, 2, 7, 1, USER, 0x101, 0) && slots[1][1]); /* first seen without an owner */
   nwait = 0;
   mmu_destroy(&m, a);
   for (uint32_t i = 0; i < MMU_ROOTS; i++) CHECK(m.roots[i].pa != PA(0) && m.roots[i].pa != PA(6) && m.roots[i].pa != PA(7) && m.roots[i].pa != PA(9));
   CHECK(nwait == 1 && waited[0] == 1 && !slots[1][0] && !slots[1][1] && slots[2][1]);
   a = mmu_create(&m);
   CHECK(a->slot == 1 && !a->root && !a->bad);
   for (uint32_t i = 3; i < HW_SLOTS; i++) CHECK(mmu_create(&m)->slot == i);
   CHECK(!mmu_create(&m));
   for (uint32_t i = 0; i < MMU_ROOTS; i++) CHECK(m.roots[i].owner != a || !m.roots[i].pa);
   /* A process may change its root for ever; one being prepared for it survives that */
   for (uint32_t i = 0; i < 1000; i++) {
      if (i == 500) CHECK(put(b, 2, 8, 1, USER, 0x104, 1));
      CHECK(mmu_update(&m, b, 2, mem[7], 0x2000000ull + i * 4096, 0, 2, &none, 1, 1) && mmu_set_root(&m, b, 0x2000000ull + i * 4096));
   }
   CHECK(mmu_set_root(&m, b, PA(8)) && slots[2][1] == PA(4) && !b->bad);
   /* Root table full is a failure, not a wrong mirror */
   uint32_t made = 0;
   while (mmu_update(&m, b, 2, mem[7], 0x1000000ull + made * 4096, 0, 2, &none, 1, 1)) CHECK(++made < MMU_ROOTS);
   for (uint32_t i = 0; i < MMU_ROOTS; i++) CHECK(m.roots[i].pa && !m.roots[i].replaced);
   CHECK(made && slots[2][1] == PA(4) && !mmu_set_root(&m, b, 0x5000000) && !mmu_set_root(&m, b, 0));

   /* Paging commands: small buffers, many passes, executed by a tiny CP */
   for (uint32_t size = 5; size < 5000; size = size * 3 + 1)
      for (int copy = 0; copy < 2; copy++) {
         static uint32_t dst[5000], src[5000], buf[5000];
         uint32_t done = 0, passes = 0, end;
         memset(dst, 0, sizeof(dst));
         for (uint32_t i = 0; i < 5000; i++) src[i] = i * 7 + 1;
         if (copy && size < 7) continue;
         do {
            uint32_t *p = buf, space = size;
            end = copy ? mmu_copy(&p, &space, 0x10000, 0x90000, 4096 * 4, &done) : mmu_fill(&p, &space, 0x10000, 4096 * 4, 0x5a5a1234, &done);
            CHECK((uint32_t)(p - buf) + space == size && ++passes < 5000);
            for (uint32_t *q = buf; q < p;) {
               uint32_t op = *q >> 16 & 0x7f, n = *q & 0x3fff;
               CHECK(*q == gg_pkt7(op, n));
               if (op == 0x3d) for (uint32_t i = 0; i < n - 2; i++) dst[(q[1] - 0x10000) / 4 + i] = q[3 + i];
               else if (op == 0x75) for (uint32_t i = 0; i < q[1]; i++) dst[(q[4] - 0x10000) / 4 + i] = src[(q[2] - 0x90000) / 4 + i];
               else CHECK(op == 0x12 && n == 0);
               q += n + 1;
            }
         } while (!end);
         for (uint32_t i = 0; i < 5000; i++) CHECK(dst[i] == (i >= 4096 ? 0 : copy ? src[i] : 0x5a5a1234));
      }
   puts("MMU PASS");
   return 0;
}
