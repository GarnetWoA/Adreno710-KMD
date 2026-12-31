#include "mmu.h"
#include "../garnet-gpu/core.h"

#define LEAF_RW 0x443ull /* AF, AP user RW, AttrIndx 0 = Normal NC, page (same as the KMDF driver) */
#define COHERENT 0x304ull /* inner shareable, AttrIndx 1 = write-back */
#define PTE_COHERENT 4ull /* DXGK_PTE.CacheCoherent; means nothing in a table entry */
#define TABLE 3ull
#define PAGE_BITS 24     /* 36-bit output addresses */

struct mmu_process *mmu_create(struct mmu *m)
{
   for (uint32_t i = 1; i < HW_SLOTS; i++)
      if (!m->processes[i].slot) {
         m->processes[i] = (struct mmu_process){.slot = i};
         return &m->processes[i];
      }
   return 0;
}

void mmu_destroy(struct mmu *m, struct mmu_process *p)
{
   m->wait(p->slot);
   for (uint32_t i = 0; i < MMU_ROOT_ENTRIES; i++)
      hw_root_entry(p->slot, i, 0);
   for (uint32_t i = 0; i < MMU_ROOTS; i++)
      if (m->roots[i].owner == p)
         m->roots[i] = (struct mmu_root){0};
   *p = (struct mmu_process){0};
}

static struct mmu_root *find_root(struct mmu *m, uint64_t pa)
{
   struct mmu_root *empty = 0, *replaced = 0;
   for (uint32_t i = 0; i < MMU_ROOTS; i++) {
      if (m->roots[i].pa == pa)
         return &m->roots[i];
      if (!m->roots[i].pa && !empty)
         empty = &m->roots[i];
      if (m->roots[i].replaced)
         replaced = &m->roots[i];
   }
   /* A replaced root is kept until its place is needed: the OS may still write to it or set it again. */
   if (!empty)
      empty = replaced;
   if (empty)
      *empty = (struct mmu_root){.pa = pa};
   return empty;
}

/* Only a plain 4 KiB entry in system memory exists: every other flag needs a cap we do not report. */
static uint64_t translate(uint32_t level, const struct mmu_pte *e, int *bad)
{
   if (!(e->flags & 1))
      return 0;
   if ((e->flags & ~PTE_COHERENT) != 1 || e->page >> PAGE_BITS) {
      *bad = 1;
      return 0;
   }
   return e->page << 12 | (level != MMU_LEAF ? TABLE : e->flags & PTE_COHERENT ? LEAF_RW | COHERENT : LEAF_RW);
}

int mmu_update(struct mmu *m, struct mmu_process *p, uint32_t level, volatile uint64_t *table, uint64_t table_pa, uint32_t start, uint32_t count,
               const struct mmu_pte *e, int repeat, int initial)
{
   uint32_t entries = level == MMU_ROOT ? MMU_ROOT_ENTRIES : 512;
   int bad = 0;

   if (level > MMU_ROOT || !table || start > entries || count > entries - start)
      return 0;
   struct mmu_root *root = level == MMU_ROOT ? find_root(m, table_pa) : 0;
   if (level == MMU_ROOT && !root)
      return 0;
   /* A new table holds garbage and nobody walks it. Otherwise changing a live entry waits for the job; invalid to valid needs no wait,
    * because every job starts and ends with a full TLB flush. */
   if (!initial)
      for (uint32_t i = 0; i < count; i++) {
         uint64_t old = table[start + i];
         if (old & 1 && old != translate(level, &e[repeat ? 0 : i], &bad)) {
            m->wait(p ? p->slot : 0);
            break;
         }
      }
   for (uint32_t i = 0; i < count; i++)
      table[start + i] = translate(level, &e[repeat ? 0 : i], &bad);
   hw_tables_written((const void *)(table + start), count * 8);
   if (root) {
      if (initial || (p && root->owner != p))
         root->replaced = 0;
      if (p)
         root->owner = p;
      for (uint32_t i = 0; i < count; i++) {
         root->tables[start + i] = table[start + i] & ~0xfffull;
         for (uint32_t s = 1; s < HW_SLOTS; s++)
            if (m->processes[s].slot && m->processes[s].root == table_pa)
               hw_root_entry(s, start + i, root->tables[start + i]);
      }
   }
   if (bad && p)
      p->bad = 1;
   return 1;
}

int mmu_set_root(struct mmu *m, struct mmu_process *p, uint64_t root_pa)
{
   struct mmu_root *root = root_pa ? find_root(m, root_pa) : 0;
   if (!root)
      return 0;
   if (p->root != root_pa) {
      m->wait(p->slot); /* the OS promises that this context does not run; another one of the process might */
      for (uint32_t i = 0; i < MMU_ROOTS; i++)
         if (p->root && m->roots[i].pa == p->root && m->roots[i].owner == p)
            m->roots[i].replaced = 1;
   }
   p->root = root_pa;
   root->owner = p;
   root->replaced = 0;
   int ok = 1;
   for (uint32_t i = 0; i < MMU_ROOT_ENTRIES; i++)
      ok &= hw_root_entry(p->slot, i, root->tables[i]);
   return ok;
}

#define CP_MEM_WRITE 0x3du
#define CP_MEMCPY 0x75u
#define CP_WAIT_MEM_WRITES 0x12u
#define FILL_MAX 1024u    /* dwords per packet; one dword is what the device has proven (E6) */
#define COPY_MAX 0x10000u

int mmu_fill(uint32_t **p, uint32_t *space, uint64_t va, uint64_t bytes, uint32_t pattern, uint32_t *done)
{
   uint32_t total = (uint32_t)(bytes / 4);
   while (*done < total) {
      if (*space < 5) /* header, address, one dword, wait */
         return 0;
      uint32_t n = total - *done, *q = *p;
      uint64_t to = va + (uint64_t)*done * 4;
      n = n > FILL_MAX ? FILL_MAX : n;
      n = n > *space - 4 ? *space - 4 : n;
      *q++ = gg_pkt7(CP_MEM_WRITE, 2 + n);
      *q++ = (uint32_t)to;
      *q++ = (uint32_t)(to >> 32);
      for (uint32_t i = 0; i < n; i++)
         *q++ = pattern;
      *q++ = gg_pkt7(CP_WAIT_MEM_WRITES, 0);
      *space -= n + 4;
      *done += n;
      *p = q;
   }
   return 1;
}

int mmu_copy(uint32_t **p, uint32_t *space, uint64_t to, uint64_t from, uint64_t bytes, uint32_t *done)
{
   uint32_t total = (uint32_t)(bytes / 4);
   while (*done < total) {
      if (*space < 7)
         return 0;
      uint32_t n = total - *done > COPY_MAX ? COPY_MAX : total - *done, *q = *p;
      uint64_t s = from + (uint64_t)*done * 4, d = to + (uint64_t)*done * 4;
      *q++ = gg_pkt7(CP_MEMCPY, 5);
      *q++ = n;
      *q++ = (uint32_t)s;
      *q++ = (uint32_t)(s >> 32);
      *q++ = (uint32_t)d;
      *q++ = (uint32_t)(d >> 32);
      *q++ = gg_pkt7(CP_WAIT_MEM_WRITES, 0);
      *space -= 7;
      *done += n;
      *p = q;
   }
   return 1;
}
