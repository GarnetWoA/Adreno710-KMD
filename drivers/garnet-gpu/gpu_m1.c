/* M1 client: exercises the shell against the fake GPU. Runner: tools/win/gpu_m1.ps1.
 * The last test drives the driver to LOST, so one PASS per boot. Prints each step before it runs. */
#include <windows.h>
#include <winternl.h>
#include <arm_neon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "core.h"

#define FOREVER (~0ull)
#define ST_CANCELLED ((int32_t)0xC0000120)
#define ST_TIMEOUT ((int32_t)0xC00000B5)
#define STEP(name) (puts("step " name), fflush(stdout))
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s (last status %08x)\n", __LINE__, #x, (unsigned)last); fflush(stdout); ExitProcess(1); } } while (0)

static __thread int32_t last;

struct call { IO_STATUS_BLOCK io; HANDLE ev; };

static HANDLE dev_open(void)
{
   HANDLE h = CreateFileA(GG_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
   if (h == INVALID_HANDLE_VALUE) { printf("FAIL open: %lu\n", GetLastError()); ExitProcess(1); }
   return h;
}

/* Raw NT call: keeps the driver's NTSTATUS, which Win32 would fold. */
static int32_t begin(struct call *c, HANDLE h, uint32_t code, void *in, uint32_t in_len, void *out, uint32_t out_len)
{
   c->ev = CreateEventA(NULL, TRUE, FALSE, NULL);
   CHECK(c->ev);
   return last = NtDeviceIoControlFile(h, c->ev, NULL, NULL, &c->io, code, in, in_len, out, out_len);
}
static int32_t end(struct call *c)
{
   if (last == GG_PENDING) {
      WaitForSingleObject(c->ev, INFINITE);
      last = c->io.Status;
   }
   CloseHandle(c->ev);
   return last;
}
static int32_t ioc(HANDLE h, uint32_t code, void *in, uint32_t in_len, void *out, uint32_t out_len)
{
   struct call c;
   begin(&c, h, code, in, in_len, out, out_len);
   end(&c);
   if (!last)
      CHECK(c.io.Information == out_len && ((struct gg_hdr *)out)->size == out_len && ((struct gg_hdr *)out)->version == GG_ABI_VERSION);
   return last;
}
#define H(s) { sizeof(s), GG_ABI_VERSION }
#define IOC(h, code, in, out) ioc(h, code, &(in), sizeof(in), &(out), sizeof(out))

static struct gg_status_out status(HANDLE h)
{
   struct gg_empty_in in = { H(in) }; struct gg_status_out out;
   CHECK(!IOC(h, GG_IOC_STATUS, in, out));
   return out;
}
static int32_t start(HANDLE h)
{
   struct gg_empty_in in = { H(in) }; struct gg_start_out out;
   return IOC(h, GG_IOC_START, in, out);
}
static int32_t alloc(HANDLE h, uint64_t bytes, struct gg_alloc_out *out)
{
   struct gg_alloc_in in = { H(in), bytes, 0, 0 };
   return IOC(h, GG_IOC_ALLOC, in, *out);
}
static int32_t map(HANDLE h, uint64_t bo, uint32_t op, uint8_t **va)
{
   struct gg_map_in in = { H(in), bo, op, 0 }; struct gg_map_out out;
   if (!IOC(h, GG_IOC_MAP, in, out) && va)
      *va = (uint8_t *)(uintptr_t)out.user_va;
   return last;
}
static int32_t bo_free(HANDLE h, uint64_t bo)
{
   struct gg_free_in in = { H(in), bo }; struct gg_empty_in out;
   return IOC(h, GG_IOC_FREE, in, out);
}
static int32_t submit(HANDLE h, uint64_t iova, uint32_t ms, uint64_t *fence)
{
   struct { struct gg_submit_in s; struct gg_ib ib; } in = { { H(in), 1, 0 }, { iova, ms, 0 } };
   struct gg_submit_out out;
   if (!IOC(h, GG_IOC_SUBMIT, in, out))
      *fence = out.fence;
   return last;
}
static int32_t wait_fence(HANDLE h, uint64_t fence, uint64_t ns)
{
   struct gg_wait_in in = { H(in), fence, ns }; struct gg_wait_out out;
   if (!IOC(h, GG_IOC_WAIT, in, out))
      CHECK(out.completed >= fence);
   return last;
}
static double now_ms(void)
{
   LARGE_INTEGER t, f;
   QueryPerformanceCounter(&t);
   QueryPerformanceFrequency(&f);
   return t.QuadPart * 1000.0 / f.QuadPart;
}

/* User mapping must behave as Normal-NC: Device memory would fault on unaligned access. */
static void test_memory(uint8_t *va, size_t bytes)
{
   uint8_t *ram = malloc(bytes);
   CHECK(ram);
   for (size_t i = 0; i < bytes; i++)
      if (va[i]) { printf("FAIL byte %zu not zero\n", i); ExitProcess(1); }
   for (size_t i = 0; i < bytes; i++)
      ram[i] = (uint8_t)(i * 167 + (i >> 8));
   memcpy(va, ram, bytes);
   MemoryBarrier();
   CHECK(!memcmp(va, ram, bytes));
   for (size_t i = 4096 - 24; i < 4096 + 8; i++) { /* every alignment, across a page */
      CHECK(*(volatile uint16_t __unaligned *)(va + i) == *(uint16_t __unaligned *)(ram + i));
      CHECK(*(volatile uint32_t __unaligned *)(va + i) == *(uint32_t __unaligned *)(ram + i));
      CHECK(*(volatile uint64_t __unaligned *)(va + i) == *(uint64_t __unaligned *)(ram + i));
      uint8_t q[16];
      vst1q_u8(q, vld1q_u8(va + i));
      CHECK(!memcmp(q, ram + i, 16));
      *(volatile uint64_t __unaligned *)(va + i) = i * 0x0101010101010101ull;
      memcpy(ram + i, va + i, 8);
      CHECK(*(uint64_t __unaligned *)(ram + i) == i * 0x0101010101010101ull);
   }
   CHECK(!memcmp(va, ram, bytes));
   free(ram);
}

static volatile LONG stop;
static HANDLE shared;
static DWORD WINAPI churn(void *arg)
{
   (void)arg;
   for (unsigned n = 0; !stop; n++) {
      struct gg_alloc_out bo; uint8_t *va;
      CHECK(!alloc(shared, 1 + n % 9 * 4096, &bo) && !map(shared, bo.bo, GG_MAP, &va));
      CHECK(!va[bo.bytes - 1]);
      memset(va, 0xa5, bo.bytes);
      CHECK(!map(shared, bo.bo, GG_UNMAP, NULL) && !bo_free(shared, bo.bo));
      status(shared);
   }
   return 0;
}
static DWORD WINAPI late_alloc(void *arg)
{
   struct gg_alloc_out bo;
   while (!alloc((HANDLE)arg, 65536, &bo)) {}
   return last; /* GG_CLOSED: ALLOC overlapped the cleanup */
}

/* Child: owns the driver with a mapped BO and a running job, hands over a duplicate of its handle, then waits to die. */
static int child(DWORD parent)
{
   HANDLE h = dev_open(), pp = OpenProcess(PROCESS_DUP_HANDLE, FALSE, parent), dup;
   struct gg_alloc_out bo; uint8_t *va; uint64_t f;
   CHECK(pp && !alloc(h, 1 << 20, &bo) && !map(h, bo.bo, GG_MAP, &va) && !submit(h, bo.iova, 2000, &f));
   struct gg_wait_in wi = { H(wi), f, FOREVER }; struct gg_wait_out wo; struct call c;
   CHECK(begin(&c, h, GG_IOC_WAIT, &wi, sizeof(wi), &wo, sizeof(wo)) == GG_PENDING); /* killed with the IRP queued */
   CHECK(DuplicateHandle(GetCurrentProcess(), h, pp, &dup, 0, FALSE, DUPLICATE_SAME_ACCESS));
   printf("%llu\n", (unsigned long long)(uintptr_t)dup);
   fflush(stdout);
   Sleep(INFINITE);
   return 1;
}
static HANDLE kill_child(void)
{
   char cmd[MAX_PATH + 32], exe[MAX_PATH], line[32] = "";
   SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
   STARTUPINFOA si = { .cb = sizeof(si), .dwFlags = STARTF_USESTDHANDLES };
   PROCESS_INFORMATION pi; HANDLE rd; DWORD n;
   GetModuleFileNameA(NULL, exe, sizeof(exe));
   snprintf(cmd, sizeof(cmd), "\"%s\" child %lu", exe, GetCurrentProcessId());
   CHECK(CreatePipe(&rd, &si.hStdOutput, &sa, 0));
   CHECK(CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi));
   CloseHandle(si.hStdOutput);
   CHECK(ReadFile(rd, line, sizeof(line) - 1, &n, NULL) && line[0] >= '0' && line[0] <= '9');
   Sleep(100);
   CHECK(TerminateProcess(pi.hProcess, 9) && WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0);
   CloseHandle(rd); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
   return (HANDLE)(uintptr_t)strtoull(line, NULL, 10);
}

int main(int argc, char **argv)
{
   struct gg_alloc_out bo, bo2; uint8_t *va, *va2; uint64_t f; double t;

   if (argc == 3 && !strcmp(argv[1], "child"))
      return child(strtoul(argv[2], NULL, 10));

   STEP("open, query, status");
   HANDLE h = dev_open(), h2 = dev_open();
   struct gg_empty_in e = { H(e) }; struct gg_query_out q;
   CHECK(!IOC(h, GG_IOC_QUERY, e, q));
   CHECK(q.flags == (GG_CAP_COHERENT_NC | GG_CAP_FAKE_GPU)); /* never run this on real hardware */
   CHECK(q.va_start == GG_VA_START && q.heap_bytes == GG_VA_SIZE && q.hbb == 14 && q.chip_id == 0x07010000 && q.max_inflight == 1);
   CHECK(status(h).state == GG_STATE_IDLE && alloc(h, 1, &bo) == GG_NOT_READY);

   STEP("malformed requests");
   struct gg_alloc_in al = { H(al), 4096, 0, 0 };
   CHECK(ioc(h, GG_IOC_ALLOC, &al, sizeof(al) - 8, &bo, sizeof(bo)) == GG_INVALID);
   CHECK(ioc(h, GG_IOC_ALLOC, &al, sizeof(al), &bo, sizeof(bo) - 8) == GG_INVALID);
   CHECK(ioc(h, GG_IOC_ALLOC, NULL, 0, NULL, 0) == GG_INVALID && ioc(h, GG_IOC_MAP, NULL, 0, NULL, 0) == GG_INVALID);
   al.h.version = 2; CHECK(IOC(h, GG_IOC_ALLOC, al, bo) == GG_REVISION);
   CHECK(ioc(h, GG_IOCTL(8), &e, sizeof(e), &q, sizeof(q)) == (int32_t)0xC0000010);

   STEP("start");
   CHECK(!start(h) && !start(h2) && status(h2).state == GG_STATE_READY);

   STEP("alloc, map, memory type");
   CHECK(alloc(h, 0, &bo) == GG_INVALID && alloc(h, GG_VA_SIZE, &bo) == GG_NO_RESOURCE);
   CHECK(!alloc(h, 0x15000, &bo) && bo.iova == 0x01200000 && bo.bytes == 0x15000);
   CHECK(alloc(h2, 1, &bo2) == GG_BUSY && map(h2, bo.bo, GG_MAP, &va) == GG_BUSY);
   CHECK(map(h, bo.bo, GG_UNMAP, NULL) == GG_INVALID && map(h, 999, GG_MAP, &va) == GG_NOT_FOUND);
   CHECK(!map(h, bo.bo, GG_MAP, &va) && map(h, bo.bo, GG_MAP, &va2) == GG_BUSY && bo_free(h, bo.bo) == GG_BUSY);
   test_memory(va, bo.bytes);
   uint8_t keep = va[12345];
   CHECK(!map(h, bo.bo, GG_UNMAP, NULL) && !map(h, bo.bo, GG_MAP, &va) && va[12345] == keep);

   STEP("submit, wait, timeout");
   CHECK(submit(h, bo.iova + bo.bytes, 1, &f) == GG_INVALID && wait_fence(h, 1, 0) == GG_NOT_FOUND);
   CHECK(!submit(h, bo.iova, 200, &f) && f == 1 && submit(h, bo.iova, 1, &f) == GG_BUSY);
   CHECK(wait_fence(h, f, 0) == ST_TIMEOUT);
   t = now_ms();
   CHECK(wait_fence(h, f, 20 * 1000000ull) == ST_TIMEOUT);
   t = now_ms() - t;
   printf("  20 ms timeout took %.2f ms\n", t);
   CHECK(t > 5 && t < 100);
   CHECK(!wait_fence(h, f, FOREVER) && !wait_fence(h, f, 0) && status(h).completed == 1);
   t = now_ms();
   for (int i = 0; i < 200; i++)
      CHECK(!submit(h, bo.iova, 1, &f) && !wait_fence(h, f, FOREVER));
   printf("  1 ms job round trip %.2f ms\n", (now_ms() - t) / 200);

   STEP("wait cancel");
   CHECK(!submit(h, bo.iova, 500, &f));
   struct gg_wait_in wi = { H(wi), f, FOREVER }; struct gg_wait_out wo; struct call c;
   CHECK(begin(&c, h, GG_IOC_WAIT, &wi, sizeof(wi), &wo, sizeof(wo)) == GG_PENDING);
   Sleep(20);
   CHECK(CancelIoEx(h, NULL));
   last = GG_PENDING;
   CHECK(end(&c) == ST_CANCELLED && status(h).in_flight && !wait_fence(h, f, FOREVER));

   STEP("deferred free");
   CHECK(!alloc(h, 8192, &bo2) && !submit(h, bo.iova, 100, &f) && !bo_free(h, bo2.bo));
   CHECK(status(h).deferred_bytes == 8192 && !wait_fence(h, f, FOREVER) && !status(h).deferred_bytes);

   STEP("large buffer");
   CHECK(!alloc(h, 64 << 20, &bo2) && !map(h, bo2.bo, GG_MAP, &va2));
   for (uint64_t i = 0; i < bo2.bytes; i += 4096) { CHECK(!va2[i]); *(volatile uint64_t *)(va2 + i) = i; }
   for (uint64_t i = 0; i < bo2.bytes; i += 4096) CHECK(*(volatile uint64_t *)(va2 + i) == i);
   CHECK(!map(h, bo2.bo, GG_UNMAP, NULL) && !bo_free(h, bo2.bo));

   STEP("threads");
   HANDLE th[4];
   shared = h;
   for (int i = 0; i < 4; i++) CHECK(th[i] = CreateThread(NULL, 0, churn, NULL, 0, NULL));
   for (t = now_ms(); now_ms() - t < 5000;)
      CHECK(!submit(h, bo.iova, 1, &f) && !wait_fence(h, f, FOREVER));
   stop = 1;
   WaitForMultipleObjects(4, th, TRUE, INFINITE);
   CHECK(status(h).heap_free == GG_VA_SIZE - bo.bytes - 4096);

   STEP("close with a mapped buffer, alloc racing close");
   CHECK(CloseHandle(h) && status(h2).heap_free == GG_VA_SIZE);
   DWORD code, raced = 0;
   for (int i = 0; i < 200; i++) {
      h = dev_open();
      th[0] = CreateThread(NULL, 0, late_alloc, h, 0, NULL);
      Sleep(i % 3);
      CloseHandle(h);
      CHECK(!WaitForSingleObject(th[0], INFINITE) && GetExitCodeThread(th[0], &code));
      CHECK(code != (DWORD)GG_BUSY && code != (DWORD)GG_REMOVED);
      raced += code == (DWORD)GG_CLOSED;
      CloseHandle(th[0]);
      CHECK(status(h2).heap_free == GG_VA_SIZE);
   }
   printf("  %lu of 200 closes hit a running ALLOC (0 = race not exercised)\n", raced);
   CHECK(!alloc(h2, 4096, &bo)); /* ownership was not leaked */
   CloseHandle(h2);

   STEP("client killed mid-run, duplicated handle survives");
   HANDLE orphan = kill_child();
   h = dev_open();
   CHECK(status(h).in_flight && alloc(h, 1, &bo) == GG_BUSY && alloc(orphan, 1, &bo) == GG_CLOSED);
   for (t = now_ms(); status(h).in_flight && now_ms() - t < 4000;) Sleep(20);
   CHECK(status(h).state == GG_STATE_READY && status(h).heap_free == GG_VA_SIZE && !status(h).deferred_bytes);
   CHECK(!alloc(h, 4096, &bo) && !map(h, bo.bo, GG_MAP, &va));
   CloseHandle(orphan);

   STEP("watchdog (goes LOST, last)");
   CHECK(!submit(h, bo.iova, 1024, &f) && !wait_fence(h, f, FOREVER)); /* one page = 1024 dwords at most */
   CHECK(!alloc(h, 65536, &bo2) && !submit(h, bo2.iova, 10000, &f));
   t = now_ms();
   CHECK(wait_fence(h, f, FOREVER) == GG_REMOVED);
   t = now_ms() - t;
   printf("  watchdog after %.0f ms\n", t);
   CHECK(t > 4900 && t < 5500 && status(h).state == GG_STATE_LOST && status(h).reason == GG_R_WATCHDOG);
   CHECK(start(h) == GG_REMOVED && alloc(h, 1, &bo2) == GG_REMOVED);
   CHECK(!map(h, bo.bo, GG_UNMAP, NULL)); /* unmap still works */
   CloseHandle(h);
   puts("M1 PASS");
   return 0;
}
