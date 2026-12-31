/* M3c-e client, real GPU, driver already READY (gpu_m2.ps1): gpu_m3 DIR inflight|reuse|kill|low ROUNDS.
 *   inflight  ALLOC, MAP, CPU write and FREE while a job runs
 *   reuse     same IOVAs, other pages (batches freed and allocated in another order) and other data
 *   kill      a child with mapped buffers is terminated while its job runs
 *   low       test E3b, E3 driver only: does the GPU see memory, not GMEM, below 512 KiB?
 * Stops at the first difference. Evidence: collect/2026-12-23-gpu-m3/. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "garnet_gpu_abi.h"

#define BYTES 86016u /* fixture: 21 pages, linked at GG_VA_START */
#define WORDS (BYTES / 4)
#define IB 0x4000u
#define IB_DWORDS 0xb7u
#define SSBO 0x3000u
#define DESC 0x14010u /* SSBO address in the descriptor */
#define STG_IMM 0x2000u /* the STG shader has it as an immediate instead */
#define PREFIX_DWORDS 4u
#define SLOTS 8
#define H(s) { sizeof(s), GG_ABI_VERSION }
#define STEP(...) (printf(__VA_ARGS__), putchar('\n'), fflush(stdout))
#define CHECK(x) do { if (!(x)) { DWORD e_ = GetLastError(); STEP("FAIL line %d: %s (error %lu)", __LINE__, #x, e_); status(1); ExitProcess(1); } } while (0)
#define IOC(code, in, out) ioc(code, &(in), sizeof(in), &(out), sizeof(out))

struct buf { uint64_t id, iova; uint8_t *va; };

static HANDLE dev;
static uint32_t image[2][WORDS], want[WORDS], got[WORDS];
static uint32_t seed = 0x6a710;

static uint32_t rnd(uint32_t n) { seed = seed * 1664525 + 1013904223; return (seed >> 8) % n; }

static int ioc(uint32_t code, void *in, uint32_t in_len, void *out, uint32_t out_len)
{
   DWORD n;
   return DeviceIoControl(dev, code, in, in_len, out, out_len, &n, NULL) && n == out_len;
}

static struct gg_status_out status(int show)
{
   struct gg_empty_in in = H(in);
   struct gg_status_out s = {0};
   if (!IOC(GG_IOC_STATUS, in, s))
      STEP("STATUS failed: %lu", GetLastError());
   else if (show)
      STEP("status state=%u reason=%u in_flight=%u submitted=%llu completed=%llu deferred=%llu heap_free=%llu", s.state, s.reason, s.in_flight,
           (unsigned long long)s.submitted, (unsigned long long)s.completed, (unsigned long long)s.deferred_bytes, (unsigned long long)s.heap_free);
   return s;
}

static void open_dev(void)
{
   dev = CreateFileA(GG_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
   CHECK(dev != INVALID_HANDLE_VALUE);
}

static struct buf new_buf(uint64_t bytes)
{
   struct gg_alloc_in a = { H(a), bytes, 0, 0 };
   struct gg_alloc_out bo;
   CHECK(IOC(GG_IOC_ALLOC, a, bo));
   struct gg_map_in m = { H(m), bo.bo, GG_MAP, 0 };
   struct gg_map_out mapped;
   CHECK(IOC(GG_IOC_MAP, m, mapped));
   return (struct buf){ bo.bo, bo.iova, (uint8_t *)(uintptr_t)mapped.user_va };
}

static void free_buf(struct buf *b)
{
   struct gg_map_in m = { H(m), b->id, GG_UNMAP, 0 };
   struct gg_map_out mapped;
   CHECK(IOC(GG_IOC_MAP, m, mapped));
   struct gg_free_in f = { H(f), b->id };
   struct gg_empty_in out;
   CHECK(IOC(GG_IOC_FREE, f, out));
   b->id = 0;
}

/* One submission: optional prefix IB, then the IB `repeat` times. */
static uint64_t submit_ib(uint64_t prefix, uint64_t iova, uint32_t dwords, uint32_t repeat)
{
   struct { struct gg_submit_in s; struct gg_ib ib[GG_MAX_IBS]; } job = {0};
   struct gg_submit_out out;
   uint32_t n = 0;
   if (prefix)
      job.ib[n++] = (struct gg_ib){ prefix, PREFIX_DWORDS, 0 };
   while (repeat--)
      job.ib[n++] = (struct gg_ib){ iova, dwords, 0 };
   job.s = (struct gg_submit_in){ { sizeof(job.s) + n * sizeof(struct gg_ib), GG_ABI_VERSION }, n, 0 };
   CHECK(ioc(GG_IOC_SUBMIT, &job, job.s.h.size, &out, sizeof(out)));
   return out.fence;
}

static uint64_t submit(uint64_t prefix, uint64_t iova, uint32_t repeat) { return submit_ib(prefix, iova + IB, IB_DWORDS, repeat); }

static void wait_job(uint64_t fence)
{
   struct gg_wait_in w = { H(w), fence, 6000000000ull };
   struct gg_wait_out done;
   CHECK(IOC(GG_IOC_WAIT, w, done));
   CHECK(done.completed >= fence);
}

/* Fixture relocated to iova, SSBO moved to page `ssbo`; want = memory after the job. */
static void prepare(struct buf *b, int which, uint32_t ssbo)
{
   memcpy(want, image[which], BYTES);
   for (uint32_t i = 0; i < WORDS; i++)
      if (want[i] >= GG_VA_START && want[i] < GG_VA_START + BYTES)
         want[i] += (uint32_t)(b->iova - GG_VA_START);
   want[DESC / 4] = (uint32_t)b->iova + ssbo;
   if (!which)
      want[STG_IMM / 4] = (uint32_t)b->iova + ssbo;
   memset((uint8_t *)want + SSBO, 0xff, 0x1000);
   memset((uint8_t *)want + ssbo, 0xff, 0x1000);
   memcpy(b->va, want, BYTES);
   memcpy(got, b->va, BYTES);
   CHECK(!memcmp(got, want, BYTES));
   want[0] = want[0x1000 / 4] = 1;
   for (uint32_t i = 0; i < 32; i++)
      want[ssbo / 4 + i] = i;
}

static void verify(const struct buf *b, int round)
{
   memcpy(got, b->va, BYTES);
   for (uint32_t i = 0; i < WORDS; i++)
      if (got[i] != want[i]) {
         STEP("round %d iova %llx: offset 0x%x is %08x, expected %08x", round, (unsigned long long)b->iova, i * 4, got[i], want[i]);
         CHECK(!"memory differs");
      }
}

/* CP_THREAD_CONTROL BR, CACHE_INVALIDATE7 (DESIGN.md section 5, "M3d onwards"). */
static struct buf new_prefix(void)
{
   static const uint32_t words[PREFIX_DWORDS] = { 0x70970001, 0x08000001, 0x70460001, 0x33 };
   struct buf b = new_buf(4096);
   memcpy(b.va, words, sizeof(words));
   return b;
}

static void inflight(int rounds)
{
   struct buf main_buf = new_buf(BYTES);
   int hits = 0, deferred = 0;

   CHECK(main_buf.iova == GG_VA_START);
   for (int r = 0; r < rounds; r++) {
      prepare(&main_buf, r & 1, SSBO);
      struct buf old = new_buf(BYTES);
      uint64_t fence = submit(0, main_buf.iova, GG_MAX_IBS);
      free_buf(&old);
      struct gg_status_out s = status(0);
      deferred += s.in_flight && s.deferred_bytes == BYTES;
      struct buf other = new_buf(BYTES);
      memset(other.va, 0x5a, BYTES);
      s = status(0);
      int busy = s.in_flight; /* still running, so all of the above was in flight */
      hits += busy;
      if (busy)
         CHECK(other.iova != old.iova); /* a deferred range may not be handed out */
      wait_job(fence);
      verify(&main_buf, r);
      memcpy(got, other.va, BYTES);
      for (uint32_t i = 0; i < WORDS; i++)
         CHECK(got[i] == 0x5a5a5a5a);
      free_buf(&other);
   }
   free_buf(&main_buf);
   STEP("%d rounds exact, ALLOC+MAP+write+FREE fully in flight in %d, FREE seen deferred in %d", rounds, hits, deferred);
   CHECK(hits * 2 >= rounds && deferred * 2 >= rounds);
}

static void reuse(int rounds)
{
   struct buf prefix = new_prefix(), b[SLOTS];
   uint64_t base = 0;
   int runs = 0;

   for (int r = 0; r < rounds; r++) {
      uint32_t order[SLOTS];
      for (int i = 0; i < SLOTS; i++) {
         b[i] = new_buf(BYTES);
         if (!r && !i)
            base = b[0].iova;
         CHECK(b[i].iova == base + (uint64_t)i * (BYTES + GG_PAGE_SIZE)); /* same IOVAs every round */
         order[i] = i;
         memcpy(got, b[i].va, BYTES);
         for (uint32_t k = 0; k < WORDS; k++)
            CHECK(!got[k]); /* fresh zeroed pages, no old data */
      }
      for (int i = 0; i < SLOTS; i++) {
         /* The SSBO moves: a stale descriptor or translation writes to the wrong place. */
         prepare(&b[i], rnd(2), 0x5000 + rnd(15) * 0x1000); /* pages the fixture leaves unused */
         wait_job(submit(prefix.iova, b[i].iova, 1));
         verify(&b[i], r);
         runs++;
      }
      for (int i = SLOTS - 1; i > 0; i--) { /* shuffled frees permute the pages of the next round */
         uint32_t j = rnd(i + 1), t = order[i];
         order[i] = order[j];
         order[j] = t;
      }
      for (int i = 0; i < SLOTS; i++)
         free_buf(&b[order[i]]);
      char *churn = VirtualAlloc(NULL, 16 << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); /* takes some freed pages */
      CHECK(churn);
      memset(churn, 0xcc, 16 << 20);
      VirtualFree(churn, 0, MEM_RELEASE);
   }
   free_buf(&prefix);
   STEP("%d rounds x %d IOVAs reused, %d jobs exact", rounds, SLOTS, runs);
}

/* Everything but the target stays where it is proven to work, so an alias shows as wrong data, not as a hang. The last step moves the code too. */
#define LOW 0x80000u /* gmem_size */
#define LOW_PAGES (LOW / 4096)
#define LOW_JOBS 5
static void low(int rounds, uint64_t va_start)
{
   static uint32_t shadow[LOW / 4], seen[LOW / 4];

   CHECK(va_start == 0);
   struct buf area = new_buf(LOW), filler = new_buf(GG_VA_START - LOW - 2 * 4096), prefix = new_prefix(), list = new_buf(LOW_PAGES * 16), job = new_buf(BYTES);
   CHECK(area.iova == 0 && prefix.iova == GG_VA_START);
   memset(shadow, 0xff, LOW);
   memcpy(area.va, shadow, LOW);
   for (int r = 0; r < rounds; r++) {
      if (!r)
         STEP("step CP_MEM_WRITE to each of %u pages", LOW_PAGES);
      for (uint32_t i = 0; i < LOW_PAGES; i++) {
         uint32_t at = i * 4096 + 0x40 + rnd(1000) * 4, w[4] = { 0x703d8003, at, 0, 0xe3b00000 + rnd(0x10000) };
         memcpy(list.va + i * 16, w, 16);
         shadow[at / 4] = w[3];
      }
      wait_job(submit_ib(prefix.iova, list.iova, LOW_PAGES * 4, 1));
      memcpy(seen, area.va, LOW);
      for (uint32_t i = 0; i < LOW / 4; i++)
         if (seen[i] != shadow[i]) {
            STEP("round %d CP_MEM_WRITE: %05x is %08x, expected %08x", r, i * 4, seen[i], shadow[i]);
            CHECK(!"memory differs");
         }

      if (!r)
         STEP("step SSBO in each page, code above 16 MiB");
      for (uint32_t i = 0; i < LOW_PAGES; i++) {
         uint32_t at = i * 4096 + 0x100, which = i & 1;
         prepare(&job, which, SSBO);
         want[DESC / 4] = at;
         if (!which)
            want[STG_IMM / 4] = at;
         memcpy(job.va + DESC, &want[DESC / 4], 4);
         memcpy(job.va + STG_IMM, &want[STG_IMM / 4], 4);
         memset(&want[SSBO / 4], 0xff, 128);
         for (uint32_t k = 0; k < 32; k++)
            shadow[at / 4 + k] = k;
         memset(area.va + at, 0xff, 128); /* the last round left the same values */
         wait_job(submit(prefix.iova, job.iova, 1));
         verify(&job, r);
         memcpy(seen, area.va, LOW);
         for (uint32_t k = 0; k < LOW / 4; k++)
            if (seen[k] != shadow[k]) {
               STEP("round %d SSBO at %05x: %05x is %08x, expected %08x", r, at, k * 4, seen[k], shadow[k]);
               CHECK(!"memory differs");
            }
      }
   }
   free_buf(&job);
   free_buf(&list);
   free_buf(&area);

   STEP("step whole fixture, code and descriptors too");
   struct buf pad = new_buf(4096), b[LOW_JOBS]; /* VA 0 stays out of it */
   for (int i = 0; i < LOW_JOBS; i++) {
      b[i] = new_buf(BYTES);
      CHECK(b[i].iova == 0x2000 + (uint64_t)i * (BYTES + GG_PAGE_SIZE) && b[i].iova + BYTES <= LOW);
   }
   for (int r = 0; r < rounds; r++)
      for (int i = 0; i < LOW_JOBS; i++) {
         prepare(&b[i], (r + i) & 1, 0x5000 + rnd(15) * 0x1000);
         wait_job(submit(prefix.iova, b[i].iova, 1));
         verify(&b[i], r);
      }
   for (int i = 0; i < LOW_JOBS; i++)
      free_buf(&b[i]);
   free_buf(&pad);
   free_buf(&prefix);
   free_buf(&filler);
   STEP("%d rounds exact below %x: %u CP_MEM_WRITE, %u SSBO, %u whole fixtures", rounds, LOW, rounds * LOW_PAGES, rounds * LOW_PAGES, rounds * LOW_JOBS);
}

/* Keeps the GPU busy until killed. */
static void child(void)
{
   struct buf a = new_buf(BYTES), spare = new_buf(1 << 20);
   memset(spare.va, 0x11, 1 << 20);
   prepare(&a, 0, SSBO);
   STEP("ready");
   for (;;)
      wait_job(submit(0, a.iova, GG_MAX_IBS));
}

static void kill_clients(const char *dir, int rounds, uint64_t heap)
{
   char exe[MAX_PATH], cmd[2 * MAX_PATH + 32];
   int busy = 0, deferred = 0;

   GetModuleFileNameA(NULL, exe, sizeof(exe));
   for (int r = 0; r < rounds; r++) {
      SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
      HANDLE rd, wr;
      CHECK(CreatePipe(&rd, &wr, &sa, 0) && SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0));
      STARTUPINFOA si = { .cb = sizeof(si), .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = wr, .hStdError = wr };
      PROCESS_INFORMATION pi;
      snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\" child 1", exe, dir);
      CHECK(CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi));
      CloseHandle(wr);
      char text[256] = {0};
      DWORD n;
      CHECK(ReadFile(rd, text, sizeof(text) - 1, &n, NULL));
      if (strncmp(text, "ready", 5)) {
         STEP("child: %s", text);
         CHECK(!"child did not start");
      }
      Sleep(rnd(20));
      struct gg_status_out before = status(0);
      for (int k = 0; k < 1000 && !before.in_flight; k++)
         before = status(0);
      CHECK(TerminateProcess(pi.hProcess, 99));
      struct gg_status_out s = status(0);
      busy += before.in_flight;
      ULONGLONG t0 = GetTickCount64();
      int seen = 0;
      while (s.state == GG_STATE_READY && (s.in_flight || s.deferred_bytes || s.heap_free != heap) && GetTickCount64() - t0 < 6000) {
         seen |= s.deferred_bytes != 0;
         s = status(0);
      }
      deferred += seen;
      CHECK(WaitForSingleObject(pi.hProcess, 6000) == WAIT_OBJECT_0);
      DWORD code;
      CHECK(GetExitCodeProcess(pi.hProcess, &code) && code == 99); /* it did not fail by itself */
      CHECK(s.state == GG_STATE_READY && !s.in_flight && !s.deferred_bytes && s.heap_free == heap);
      CloseHandle(pi.hProcess);
      CloseHandle(pi.hThread);
      CloseHandle(rd);

      /* The next client gets the device and exact results. */
      CloseHandle(dev);
      open_dev();
      struct buf prefix = new_prefix(), b = new_buf(BYTES);
      prepare(&b, r & 1, SSBO);
      wait_job(submit(prefix.iova, b.iova, 1));
      verify(&b, r);
      free_buf(&b);
      free_buf(&prefix);
      CloseHandle(dev); /* drops ownership for the next child */
      open_dev();
   }
   STEP("%d clients killed, job in flight just before %d, buffers seen deferred after %d; next client exact each time", rounds, busy, deferred);
   CHECK(deferred);
}

int main(int argc, char **argv)
{
   static const char *const name[2] = { "stg.bin", "mesa.bin" };
   int rounds = argc == 4 ? atoi(argv[3]) : 0;

   if (rounds < 1) { puts("gpu_m3 DIR inflight|reuse|kill|low ROUNDS"); return 2; }
   for (int i = 0; i < 2; i++) {
      char path[MAX_PATH];
      snprintf(path, sizeof(path), "%s\\%s", argv[1], name[i]);
      FILE *f = fopen(path, "rb");
      CHECK(f && fread(image[i], 1, BYTES, f) == BYTES);
      fclose(f);
   }
   open_dev();
   struct gg_empty_in none = H(none);
   struct gg_query_out q;
   CHECK(IOC(GG_IOC_QUERY, none, q) && !(q.flags & GG_CAP_FAKE_GPU));
   SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED); /* leaving S0 means LOST */
   if (!strcmp(argv[2], "child"))
      child();
   struct gg_status_out before = status(1);
   CHECK(before.state == GG_STATE_READY && !before.in_flight); /* never STARTs */
   if (!strcmp(argv[2], "inflight"))
      inflight(rounds);
   else if (!strcmp(argv[2], "reuse"))
      reuse(rounds);
   else if (!strcmp(argv[2], "kill"))
      kill_clients(argv[1], rounds, before.heap_free);
   else if (!strcmp(argv[2], "low"))
      low(rounds, q.va_start);
   else
      CHECK(!"unknown mode");
   struct gg_status_out after = status(1);
   CHECK(after.state == GG_STATE_READY && !after.in_flight && !after.deferred_bytes && after.heap_free == before.heap_free);
   STEP("CLIENT PASS %s", argv[2]);
   return 0;
}
