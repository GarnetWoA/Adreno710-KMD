/* Runs a client (-DCLIENT="...") on the host: real core.c for heap, page tables and ring; a model of the two fixtures instead of the GPU.
 * GMEM=1 in the environment: VAs below 512 KiB reach GMEM instead of memory, the defect that test E3b looks for. */
#define main client_main
#include CLIENT
#undef main
#undef GG_VA_START
#define GG_VA_START MOCK_VA
#include "../core.h"

static uint64_t ptes[GG_HEAP_PAGES];
static uint32_t gmem[0x80000 / 4], ring[GG_RING_DWORDS], marker_word, mesa_word;
static int alias;
struct mock_bo { struct gg_bo b; uint8_t *mem; };

static uint32_t *at(uint64_t va)
{
   uint64_t page = (va - MOCK_VA) / 4096;
   if (alias && va < 0x80000) return &gmem[va / 4];
   if (va < MOCK_VA || page >= GG_HEAP_PAGES || !ptes[page]) { printf("TRANSLATION FAULT %llx\n", (unsigned long long)va); exit(9); }
   return (uint32_t *)(uintptr_t)((ptes[page] & ~0xfffull) + (va & 0xffc));
}
static void run_ib(uint64_t va, uint32_t dwords)
{
   uint32_t h = *at(va);
   if (h == 0x703d8003) {
      for (uint32_t i = 0; i < dwords; i += 4) {
         if (*at(va + i * 4) != h || *at(va + i * 4 + 8)) { puts("BAD PACKET"); exit(9); }
         *at(*at(va + i * 4 + 4)) = *at(va + i * 4 + 12);
      }
   } else if (dwords != 4) { /* 4 = cache invalidate prefix */
      if (dwords != 0xb7) { puts("NOT A FIXTURE"); exit(9); }
      uint64_t base = va - 0x4000;
      uint32_t imm = *at(base + 0x2000), ssbo = imm == mesa_word ? *at(base + 0x14010) : imm;
      if (*at(base + 0x42d0) != (uint32_t)base || *at(base + 0x4298) != (uint32_t)base + 0x1000) { puts("NOT RELOCATED"); exit(9); }
      *at(base) = *at(base + 0x1000) = 1;
      for (uint32_t i = 0; i < 32; i++) *at(ssbo + i * 4ull) = i;
   }
}
static void set_pte(void *c, uint32_t page, uint64_t pte) { (void)c; ptes[page] = pte; }
static void barrier(void *c) { (void)c; }
static int zero(void *c) { (void)c; return 0; }
static int one(void *c) { (void)c; return 1; }
static uint32_t marker(void *c) { (void)c; return marker_word; }
static void publish(void *c, uint32_t wptr)
{
   static uint32_t r;
   (void)c;
   while (r != wptr) {
      uint32_t n = ring[r] & 0x3fff, op = ring[r] >> 16 & 0x7f;
      if (op == 0x3f) run_ib(ring[r + 1], ring[r + 3]);
      if (op == 0x46) marker_word = ring[r + 4];
      r = (r + n + 1) % GG_RING_DWORDS;
   }
}
static void release(void *c, struct gg_bo *b) { (void)c; free(((struct mock_bo *)b)->mem); free(b); }
static const struct gg_ops ops = { set_pte, barrier, zero, one, marker, publish, release };
static struct gg_core core = { .ops = &ops, .ring = ring };
static struct gg_file file;

int DeviceIoControl(HANDLE h, uint32_t code, void *in, uint32_t in_len, void *out, uint32_t out_len, DWORD *n, void *ov)
{
   struct gg_bo *b;
   int32_t s = 0;
   (void)h; (void)in_len; (void)ov;
   *n = out_len;
   memset(out, 0, out_len);
   switch (code) {
   case GG_IOC_QUERY: ((struct gg_query_out *)out)->va_start = MOCK_VA; break;
   case GG_IOC_START: gg_start_begin(&core); gg_start_end(&core, 14, 0, 1, 0); break;
   case GG_IOC_STATUS: gg_status(&core, 0, out); break;
   case GG_IOC_ALLOC: {
      struct gg_alloc_out *a = out;
      uint64_t bytes = ((struct gg_alloc_in *)in)->bytes, pages = gg_pages(bytes), *pfn = malloc(pages * 8);
      struct mock_bo *m = calloc(1, sizeof(*m));
      m->mem = aligned_alloc(4096, pages * 4096);
      memset(m->mem, 0, pages * 4096);
      for (uint64_t i = 0; i < pages; i++) pfn[i] = (uintptr_t)m->mem / 4096 + i;
      s = gg_alloc(&core, &file, &m->b, bytes, pfn, 0);
      free(pfn);
      if (s) break;
      a->bo = m->b.id; a->iova = gg_bo_iova(&m->b); a->bytes = pages * 4096;
      break;
   }
   case GG_IOC_MAP:
      if ((s = gg_lookup(&core, &file, ((struct gg_map_in *)in)->bo, &b))) break;
      b->user_va = ((struct gg_map_in *)in)->op == GG_MAP ? (uintptr_t)((struct mock_bo *)b)->mem : 0;
      ((struct gg_map_out *)out)->user_va = b->user_va;
      break;
   case GG_IOC_FREE: s = gg_free(&core, &file, ((struct gg_free_in *)in)->bo, 0); break;
   case GG_IOC_SUBMIT: s = gg_submit(&core, &file, (struct gg_ib *)((struct gg_submit_in *)in + 1), ((struct gg_submit_in *)in)->count, 0, &((struct gg_submit_out *)out)->fence); break;
   case GG_IOC_WAIT:
      s = gg_wait_check(&core, &file, ((struct gg_wait_in *)in)->fence, 0);
      ((struct gg_wait_out *)out)->completed = core.completed;
      break;
   }
   if (s) printf("ioctl %x status %x\n", code, s);
   return !s;
}
int main(int argc, char **argv)
{
   char path[512];
   FILE *f;
   alias = getenv("GMEM") != NULL;
   snprintf(path, sizeof(path), "%s\\mesa.bin", argv[1]); /* the clients join with a backslash */
   if (!(f = fopen(path, "rb")) || fseek(f, 0x2000, SEEK_SET) || fread(&mesa_word, 4, 1, f) != 1) { perror(path); return 9; }
   fclose(f);
   if (argc > 3) { gg_start_begin(&core); gg_start_end(&core, 14, 0, 1, 0); } /* gpu_m3 expects a started GPU */
   return client_main(argc, argv);
}
