/* M2/M3a client, real GPU: gpu_m2 DIR [N]. START, then N rounds (default 1) of the STG and Mesa fixtures that PASSED on 2026-12-15.
 * DIR holds stg.bin and mesa.bin (86016 bytes, linked at 0x01200000). Stops at the first difference. Runner: tools/win/gpu_m2.ps1. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "garnet_gpu_abi.h"

#define BYTES 86016u
#define H(s) { sizeof(s), GG_ABI_VERSION }
#define STEP(...) (printf(__VA_ARGS__), putchar('\n'), fflush(stdout))
#define CHECK(x) do { if (!(x)) { STEP("FAIL line %d: %s (error %lu)", __LINE__, #x, GetLastError()); print_status(); ExitProcess(1); } } while (0)
#define IOC(code, in, out) ioc(code, &(in), sizeof(in), &(out), sizeof(out))

static HANDLE dev;

static int ioc(uint32_t code, void *in, uint32_t in_len, void *out, uint32_t out_len)
{
   DWORD n;
   return DeviceIoControl(dev, code, in, in_len, out, out_len, &n, NULL) && n == out_len;
}

static struct gg_status_out print_status(void)
{
   struct gg_empty_in in = H(in);
   struct gg_status_out s = {0};
   if (IOC(GG_IOC_STATUS, in, s))
      STEP("status state=%u stage=%u reason=%u in_flight=%u submitted=%llu completed=%llu deferred=%llu heap_free=%llu", s.state, s.stage, s.reason,
           s.in_flight, (unsigned long long)s.submitted, (unsigned long long)s.completed, (unsigned long long)s.deferred_bytes, (unsigned long long)s.heap_free);
   return s;
}

static uint8_t *load(const char *dir, const char *name)
{
   char path[MAX_PATH];
   uint8_t *p = malloc(BYTES + 1);
   snprintf(path, sizeof(path), "%s\\%s", dir, name);
   FILE *f = fopen(path, "rb");
   CHECK(p && f);
   CHECK(fread(p, 1, BYTES + 1, f) == BYTES);
   fclose(f);
   return p;
}

/* Expected result: both completion words 1, SSBO 0..31, nothing else touched. */
static void expect(uint8_t *image)
{
   uint32_t *w = (uint32_t *)image;
   w[0] = w[0x1000 / 4] = 1;
   for (uint32_t i = 0; i < 32; i++)
      w[0x3000 / 4 + i] = i;
}

int main(int argc, char **argv)
{
   static const char *const name[2] = {"stg.bin", "mesa.bin"};
   uint8_t *image[2], *want[2];
   uint32_t got[BYTES / 4];
   struct gg_empty_in none = H(none);
   struct gg_query_out q;
   struct gg_start_out start;

   if (argc < 2) { puts("gpu_m2 DIR [rounds]"); return 2; }
   int rounds = argc > 2 ? atoi(argv[2]) : 1;
   if (rounds < 1) { puts("rounds must be >= 1"); return 2; }
   for (int i = 0; i < 2; i++) {
      image[i] = load(argv[1], name[i]);
      want[i] = load(argv[1], name[i]);
      CHECK(((uint32_t *)want[i])[0x3000 / 4 + 5] == ~0u); /* the result cannot already be in the input */
      expect(want[i]);
   }

   dev = CreateFileA(GG_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
   CHECK(dev != INVALID_HANDLE_VALUE);
   CHECK(IOC(GG_IOC_QUERY, none, q));
   CHECK(!(q.flags & GG_CAP_FAKE_GPU));
   SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); /* leaving S0 means LOST */
   STEP("heap at %llx", (unsigned long long)q.va_start);
   STEP("step START");
   int ok = IOC(GG_IOC_START, none, start);
   struct gg_status_out before = print_status();
   CHECK(ok && before.state == GG_STATE_READY);

   STEP("step alloc and map");
   struct gg_alloc_in alloc = { H(alloc), GG_VA_START - q.va_start - GG_PAGE_SIZE, 0, 0 };
   struct gg_alloc_out bo, filler = {0};
   if (q.va_start < GG_VA_START) /* E3 driver: fill the heap up to the link address, less the guard page */
      CHECK(IOC(GG_IOC_ALLOC, alloc, filler));
   alloc.bytes = BYTES;
   CHECK(IOC(GG_IOC_ALLOC, alloc, bo));
   CHECK(bo.iova == GG_VA_START); /* the fixtures are linked there */
   struct gg_map_in map = { H(map), bo.bo, GG_MAP, 0 };
   struct gg_map_out mapped;
   CHECK(IOC(GG_IOC_MAP, map, mapped));
   uint8_t *va = (uint8_t *)(uintptr_t)mapped.user_va;

   LARGE_INTEGER t0, t1, hz;
   QueryPerformanceFrequency(&hz);
   double total = 0;
   for (int r = 0; r < rounds; r++) {
      for (int i = 0; i < 2; i++) {
         struct { struct gg_submit_in s; struct gg_ib ib; } submit = { { H(submit), 1, 0 }, { GG_VA_START + 0x4000, 0xb7, 0 } };
         struct gg_submit_out job;
         struct gg_wait_out done;

         if (!r)
            STEP("step submit %s", name[i]);
         memcpy(va, image[i], BYTES);
         memcpy(got, va, BYTES);
         CHECK(!memcmp(got, image[i], BYTES));
         QueryPerformanceCounter(&t0);
         CHECK(IOC(GG_IOC_SUBMIT, submit, job));
         struct gg_wait_in wait = { H(wait), job.fence, 6000000000ull };
         CHECK(IOC(GG_IOC_WAIT, wait, done));
         QueryPerformanceCounter(&t1);
         total += (t1.QuadPart - t0.QuadPart) * 1000.0 / hz.QuadPart;
         memcpy(got, va, BYTES);
         if (!r) {
            printf("SSBO:");
            for (int k = 0; k < 32; k++)
               printf(" %u", got[0x3000 / 4 + k]);
            STEP(" ");
         }
         for (uint32_t k = 0; k < BYTES / 4; k++)
            if (got[k] != ((uint32_t *)want[i])[k]) {
               STEP("round %d %s: offset 0x%x is %08x, expected %08x", r, name[i], k * 4, got[k], ((uint32_t *)want[i])[k]);
               CHECK(!"memory differs");
            }
      }
   }
   STEP("%d submissions exact, %.2f ms average", rounds * 2, total / (rounds * 2));

   STEP("step unmap, free");
   map.op = GG_UNMAP;
   CHECK(IOC(GG_IOC_MAP, map, mapped));
   struct gg_free_in free_in = { H(free_in), bo.bo };
   struct gg_empty_in free_out;
   CHECK(IOC(GG_IOC_FREE, free_in, free_out));
   free_in.bo = filler.bo;
   if (filler.bo)
      CHECK(IOC(GG_IOC_FREE, free_in, free_out));
   struct gg_status_out after = print_status();
   CHECK(after.state == GG_STATE_READY && after.heap_free == before.heap_free && !after.deferred_bytes);
   STEP("CLIENT PASS");
   return 0;
}
