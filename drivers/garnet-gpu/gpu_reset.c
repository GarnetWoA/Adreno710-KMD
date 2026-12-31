/* Reset trial client, driver built with GG_RESET and already READY (gpu_m2.ps1): gpu_reset DIR oob|halt|idle|wait|hung|loop ROUNDS.
 *   oob, halt, idle  the steps of gg_reset_op on an idle GPU, exact jobs before and after
 *   wait             a job that waits for the CPU is let go: proves that the job of `hung` is right
 *   hung             the same job is never let go; the reset must end it and its last write must not happen
 *   loop             a compute shader that never ends; the reset must end it
 * Stops at the first difference. */
#define main m3_main
#include "gpu_m3.c"
#undef main

#define ENTERED 0x400u
#define GO 0x800u
#define TAIL 0xc00u

static void exact(int rounds)
{
   struct buf prefix = new_prefix(), b = new_buf(BYTES);
   for (int r = 0; r < rounds; r++) {
      prepare(&b, r & 1, 0x5000 + rnd(15) * 0x1000);
      wait_job(submit(prefix.iova, b.iova, 1));
      verify(&b, r);
   }
   free_buf(&b);
   free_buf(&prefix);
}

static volatile uint32_t *word(struct buf *b, uint32_t at) { return (volatile uint32_t *)(b->va + at); }
static void let_go(struct buf *b)
{
   *word(b, GO) = 1;
   MemoryBarrier();
   CHECK(*word(b, GO) == 1);
}

static void reset(uint32_t op, struct buf *hung)
{
   struct gg_reset_in in = { H(in), op, 0 };
   struct gg_reset_out out = {0};
   LARGE_INTEGER a, b, f;
   QueryPerformanceCounter(&a);
   CHECK(IOC(GG_IOC_RESET, in, out));
   QueryPerformanceCounter(&b);
   QueryPerformanceFrequency(&f);
   STEP("reset op %u ok %u line %u got %x want %x, %lld ms", op, out.ok, out.line, out.got, out.want, (long long)((b.QuadPart - a.QuadPart) * 1000 / f.QuadPart));
   if (!out.ok && hung)
      let_go(hung); /* the GPU is lost, but its job can end */
   CHECK(out.ok);
}

static uint64_t start_wait(struct buf *b)
{
   const uint32_t at = (uint32_t)b->iova, ib[] = {
      0x703d8003, at + ENTERED, 0, 1,               /* CP_MEM_WRITE */
      0x70bc8006, 0x13, at + GO, 0, 1, 0xffffffff, 16, /* CP_WAIT_REG_MEM: memory == 1 */
      0x703d8003, at + TAIL, 0, 1,
   };
   memset(b->va, 0, 4096);
   memcpy(b->va, ib, sizeof(ib));
   CHECK(*word(b, TAIL) == 0 && *word(b, 0) == ib[0]); /* reads drain the write-combining buffer */
   uint64_t fence = submit_ib(0, b->iova, sizeof(ib) / 4, 1);
   ULONGLONG t0 = GetTickCount64();
   while (!*word(b, ENTERED) && GetTickCount64() - t0 < 1000)
      ;
   CHECK(*word(b, ENTERED) == 1);
   Sleep(100);
   CHECK(status(0).in_flight == 1 && *word(b, TAIL) == 0);
   return fence;
}
/* The fixture with its shader replaced by nop; jump #-1 (ir3 cat0). */
static void start_loop(struct buf *b, int which)
{
   const uint32_t code[] = { 0, 0, 0xffffffff, 0x01000000 };
   prepare(b, which, SSBO);
   memcpy(b->va + 0x2000, code, sizeof(code));
   CHECK(!memcmp(b->va + 0x2000, code, sizeof(code)));
   submit(0, b->iova, 1);
   Sleep(200);
   CHECK(status(0).in_flight == 1); /* it did hang */
   for (int i = 0; i < 32; i++)
      CHECK(*word(b, SSBO + i * 4) == 0xffffffff);
}

int main(int argc, char **argv)
{
   static const char *const name[2] = { "stg.bin", "mesa.bin" }, *const ops[] = { "", "oob", "halt", "idle", "hung", "wait", "loop" };
   int rounds = argc == 4 ? atoi(argv[3]) : 0;
   uint32_t op = 1;
   static struct buf jobs[100];

   while (argc == 4 && op < 7 && strcmp(argv[2], ops[op]))
      op++;
   if (rounds < 1 || rounds > 100 || op == 7) { puts("gpu_reset DIR oob|halt|idle|wait|hung|loop ROUNDS"); return 2; }
   for (int i = 0; i < 2; i++) {
      char path[MAX_PATH];
      snprintf(path, sizeof(path), "%s\\%s", argv[1], name[i]);
      FILE *f = fopen(path, "rb");
      CHECK(f && fread(image[i], 1, BYTES, f) == BYTES);
      fclose(f);
   }
   open_dev();
   SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
   struct gg_status_out before = status(1);
   CHECK(before.state == GG_STATE_READY && !before.in_flight);
   exact(4);
   STEP("4 jobs exact before");
   for (int r = 0; r < rounds; r++) {
      if (op <= GG_RESET_IDLE) {
         reset(op, NULL);
      } else if (op == 6) {
         struct buf b = new_buf(BYTES);
         start_loop(&b, r & 1);
         reset(GG_RESET_HUNG, NULL);
         exact(4);
         for (int i = 0; i < 32; i++)
            CHECK(*word(&b, SSBO + i * 4) == 0xffffffff);
         free_buf(&b);
      } else {
         struct buf b = jobs[r] = new_buf(4096); /* kept to the end: a late write must land here */
         uint64_t fence = start_wait(&b);
         if (op == GG_RESET_HUNG) {
            reset(op, &b);
            let_go(&b);
            exact(4);
            Sleep(50);
            CHECK(*word(&b, TAIL) == 0); /* nothing of the old job is left */
         } else {
            let_go(&b);
            wait_job(fence);
            CHECK(*word(&b, TAIL) == 1);
         }
      }
      exact(4);
   }
   for (int r = 0; r < rounds; r++)
      if (jobs[r].id) {
         CHECK(*word(&jobs[r], TAIL) == (op != GG_RESET_HUNG));
         free_buf(&jobs[r]);
      }
   struct gg_status_out after = status(1);
   CHECK(after.state == GG_STATE_READY && !after.in_flight && !after.deferred_bytes && after.heap_free == before.heap_free);
   STEP("CLIENT PASS %s, %d rounds", argv[2], rounds);
   return 0;
}
