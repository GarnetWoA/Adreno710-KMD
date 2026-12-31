/* Reproduces on purpose the page fault of builds 11 and 15, without the D3D11 driver: 32x32 clears through the resolve block at chosen addresses.
 * Theory under test: the CCU reads the 64 KiB block that holds the target. The driver log (FAULT, FAR) says which reads faulted.
 * PASS = every job completed and the device is alive. Pixels are reported apart.
 * fault_client hang: one job that never ends. PASS = Windows took the device away within 15 s and is still there; run without arguments afterwards. */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
typedef LONG NTSTATUS;
#include <d3dkmthk.h>
#include "garnet_wddm_abi.h"

#define STEP(...) (printf(__VA_ARGS__), putchar('\n'), fflush(stdout))
#define NT(call) do { NTSTATUS s_ = (call); if (s_ < 0) { STEP("FAIL line %d: %s = %08lx", __LINE__, #call, (unsigned long)s_); ExitProcess(1); } } while (0)
#define CHECK(x) do { if (!(x)) { STEP("FAIL line %d: %s", __LINE__, #x); ExitProcess(1); } } while (0)
#define CMD_VA 0x10000000u
#define PATTERN(w) (((w) * 2654435761u) | 0x01010101u) /* no zero byte: the clear writes 0 */

/* State of the failing job (dumps/ramdump_wddm15_*, job.txt), without the two registers that hold addresses. */
static const uint32_t init[][2] = {
   {0xab1f, 0x1fffeff}, {0x8e07, 0x68}, {0xe17, 0x40004}, {0xb600, 0x3000000}, {0xb602, 0x40700}, {0xae03, 0x402}, {0xae08, 0x400400},
   {0xae09, 0x0}, {0xae0a, 0x0}, {0xe10, 0x0}, {0xe11, 0x0}, {0xae6c, 0x0}, {0xae00, 0x10000000}, {0x9804, 0x1f1f}, {0x9e00, 0x20100000},
   {0x9e24, 0x1fc7f00}, {0xa600, 0x0}, {0xae06, 0x0}, {0xae6a, 0x0}, {0xae6b, 0x80}, {0xae73, 0x0}, {0xab02, 0x0}, {0xab01, 0x1},
   {0xab22, 0x0}, {0xb310, 0x0}, {0xce2, 0x0}, {0xce3, 0x0}, {0xce4, 0x0}, {0xce5, 0x0}, {0xce6, 0x0}, {0xce7, 0x0}, {0x80a7, 0x0},
   {0x8600, 0x800}, {0x8e79, 0x0}, {0x8899, 0x0}, {0x8e06, 0x80000}, {0x9600, 0x2000000}, {0xe12, 0x3200000}, {0x8120, 0x9510840},
   {0x8121, 0xa62}, {0xae04, 0x0}, {0xae0f, 0x3f}, {0xab20, 0x0}, {0xb182, 0x0}, {0xa9a8, 0x0}, {0xab00, 0x5}, {0xa009, 0x3},
   {0x8811, 0x10}, {0x8110, 0x2}, {0x8818, 0x0}, {0x9236, 0x0}, {0x9300, 0x0}, {0x9306, 0x1}, {0xb183, 0x0}, {0x80af, 0x0}, {0x9602, 0x0},
   {0x9e72, 0x0}, {0xb309, 0xa2}, {0xa9cb, 0xfc}, {0xa007, 0x0}, {0x8864, 0x0}, {0x8e09, 0x7}, {0xb608, 0x0}, {0xb609, 0x3fe05ff4},
   {0xb60a, 0x3fa0ebee}, {0xb60b, 0x3f5193ed}, {0xb60c, 0x3f0243f0}, {0x9885, 0x20000}, {0x9886, 0x2000}, {0xa980, 0x0}, {0xa827, 0x102},
   {0x930a, 0x0}, {0x8c34, 0x0}, {0x88e5, 0x20000000},
};
static const struct { uint32_t va, bytes; const char *what; } bo[] = {
   {0x12000000, 0x10000, "aligned: no fault"},
   {0x13001000, 0x10000, "block start unmapped: fault at 13000000"},
   {0x1500f000, 0x10000, "same, 60 KiB in: fault at 15000000"},
   {0x17005000, 0x01000, "same, one page: fault at 17000000"},
   {0x18000000, 0x01000, "block start mapped, rest unmapped: a fault means the length matters too"},
   {0x14001000, 0x20000, "target 14011000, its block start 14010000 is mapped: no fault"},
};
#define BOS (sizeof(bo) / sizeof(bo[0]))
#define OFFSET(i) ((i) == 5 ? 0x10000u : 0)

static D3DKMT_HANDLE dev, queue, queue_sync, context, fence;
static UINT64 value;
static uint32_t *cpu[BOS], *cmd;

static uint32_t odd(uint32_t v) { return !(__builtin_popcount(v) & 1); }
static uint32_t pkt4(uint32_t reg, uint32_t n) { return 4u << 28 | n | odd(n) << 7 | reg << 8 | odd(reg) << 27; }
static uint32_t pkt7(uint32_t op, uint32_t n) { return 7u << 28 | n | odd(n) << 15 | op << 16 | odd(op) << 23; }

static void wait_fence(D3DKMT_HANDLE object, UINT64 v)
{
   HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {.hDevice = dev, .ObjectCount = 1, .ObjectHandleArray = &object, .FenceValueArray = &v, .hAsyncEvent = done};
   NT(D3DKMTWaitForSynchronizationObjectFromCpu(&w));
   CHECK(WaitForSingleObject(done, 5000) == WAIT_OBJECT_0);
   CloseHandle(done);
}

static uint32_t *create(uint32_t va, uint32_t bytes)
{
   struct gw_alloc priv = {GW_MAGIC, 0, bytes};
   D3DDDI_ALLOCATIONINFO2 info = {.pPrivateDriverData = &priv, .PrivateDriverDataSize = sizeof(priv)};
   D3DKMT_CREATEALLOCATION c = {.hDevice = dev, .NumAllocations = 1, .pAllocationInfo2 = &info};
   NT(D3DKMTCreateAllocation2(&c));
   D3DDDI_MAPGPUVIRTUALADDRESS m = {.hPagingQueue = queue, .BaseAddress = va, .hAllocation = info.hAllocation, .SizeInPages = bytes / 4096};
   m.Protection.Write = 1;
   NT(D3DKMTMapGpuVirtualAddress(&m));
   CHECK(m.VirtualAddress == va);
   D3DDDI_MAKERESIDENT r = {.hPagingQueue = queue, .NumAllocations = 1, .AllocationList = &info.hAllocation};
   NT(D3DKMTMakeResident(&r));
   wait_fence(queue_sync, m.PagingFenceValue > r.PagingFenceValue ? m.PagingFenceValue : r.PagingFenceValue);
   D3DKMT_LOCK2 l = {.hDevice = dev, .hAllocation = info.hAllocation};
   NT(D3DKMTLock2(&l));
   return l.pData;
}

static uint32_t *event(uint32_t *p, uint32_t e) { *p++ = pkt7(0x46, 1); *p++ = e; return p; }
static uint32_t *clear(uint32_t *p, uint32_t va)
{
   const uint32_t regs[][2] = {{0x88e4, 0}, {0x88d0, 0}, {0x88e3, 0xf2}, {0x88df, 0}, {0x88e0, 0}, {0x88e1, 0}, {0x88e2, 0}, {0x88d1, 0}, {0x88d2, 0x1f001f},
                               {0x88d7, 0x100}, {0x88d8, va}, {0x88d9, 0}, {0x88da, 4}, {0x88dc, va}, {0x88dd, 0}, {0x88de, 0}}; /* 8 bits per pixel, pitch 256 */
   for (uint32_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) { *p++ = pkt4(regs[i][0], 1); *p++ = regs[i][1]; }
   p = event(event(event(event(event(p, 0x1e), 0x1f), 0x1a), 0x21), 0x19);
   *p++ = pkt7(0x26, 0);
   return p;
}

static void submit(uint32_t dwords)
{
   MemoryBarrier();
   struct { struct gw_submit h; struct gg_ib ib; } priv = {{GW_MAGIC, 1}, {CMD_VA, dwords, 0}};
   D3DKMT_SUBMITCOMMAND s = {.Commands = CMD_VA, .CommandLength = dwords * 4, .BroadcastContextCount = 1, .BroadcastContext = {context},
                             .pPrivateDriverData = &priv, .PrivateDriverDataSize = sizeof(priv)};
   NT(D3DKMTSubmitCommand(&s));
}
static D3DKMT_DEVICEEXECUTION_STATE device_state(void)
{
   D3DKMT_GETDEVICESTATE st = {.hDevice = dev, .StateType = D3DKMT_DEVICESTATE_EXECUTION};
   NT(D3DKMTGetDeviceState(&st));
   return st.ExecutionState;
}
static int hang(void)
{
   volatile uint32_t *entered = cmd + 0x400, *tail = cmd + 0x401;
   const uint32_t at = CMD_VA + 0x1000, ib[] = {
      0x703d8003, at, 0, 1,                               /* CP_MEM_WRITE */
      0x70bc8006, 0x13, at + 8, 0, 1, 0xffffffff, 16,     /* CP_WAIT_REG_MEM: memory == 1, which nobody writes */
      0x703d8003, at + 4, 0, 1,
   };
   cmd[0x400] = cmd[0x401] = cmd[0x402] = 0;
   memcpy(cmd, ib, sizeof(ib));
   ULONGLONG t0 = GetTickCount64();
   submit(sizeof(ib) / 4);
   while (device_state() == D3DKMT_DEVICEEXECUTION_ACTIVE && GetTickCount64() - t0 < 15000)
      Sleep(50);
   STEP("job entered %u, passed the wait %u; device state %d after %llu ms", *entered, *tail, device_state(), GetTickCount64() - t0);
   CHECK(*entered == 1 && *tail == 0 && device_state() != D3DKMT_DEVICEEXECUTION_ACTIVE);
   STEP("HANG PASS");
   return 0;
}

/* One job that clears the targets in the mask. Returns 1 if every byte of them is as expected. */
static int job(uint32_t mask)
{
   uint32_t *p = cmd;
   for (uint32_t b = 0; b < BOS; b++)
      if (mask >> b & 1)
         for (uint32_t w = 0; w < bo[b].bytes / 4; w++)
            cpu[b][w] = PATTERN(w);
   *p++ = pkt7(0x17, 1); *p++ = 3;
   p = event(event(event(event(p, 0x19), 0x18), 0x28), 0x33);
   *p++ = pkt7(0x26, 0);
   for (uint32_t i = 0; i < sizeof(init) / sizeof(init[0]); i++) { *p++ = pkt4(init[i][0], 1); *p++ = init[i][1]; }
   *p++ = pkt7(0x17, 1); *p++ = 0x08000001;
   p = event(event(p, 0x21), 0x19);
   *p++ = pkt7(0x26, 0);
   for (uint32_t b = 0; b < BOS; b++)
      if (mask >> b & 1)
         p = clear(p, bo[b].va + OFFSET(b));
   p = event(event(event(p, 0x20), 0x19), 0x33);
   *p++ = pkt7(0x26, 0);
   submit((uint32_t)(p - cmd));
   value++;
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU g = {.hContext = context, .ObjectCount = 1, .ObjectHandleArray = &fence, .MonitoredFenceValueArray = &value};
   NT(D3DKMTSignalSynchronizationObjectFromGpu(&g));
   wait_fence(fence, value);
   CHECK(device_state() == D3DKMT_DEVICEEXECUTION_ACTIVE);
   int exact = 1;
   for (uint32_t b = 0; b < BOS; b++) {
      uint32_t kept = 0, wrong = 0;
      if (!(mask >> b & 1))
         continue;
      for (uint32_t w = 0; w < bo[b].bytes / 4; w++) {
         uint32_t at = w * 4 - OFFSET(b), in = w * 4 >= OFFSET(b) && at < 32 * 256 && at % 256 < 32 && at / 256 < 32, v = cpu[b][w];
         kept += in && v;
         wrong += !in && v != PATTERN(w);
      }
      if (kept || wrong) {
         exact = 0;
         STEP("  target %08x: %u dwords not cleared, %u changed outside", bo[b].va + OFFSET(b), kept, wrong);
      }
   }
   return exact;
}

static D3DKMT_HANDLE find(void)
{
   D3DKMT_ADAPTERINFO list[16];
   D3DKMT_ENUMADAPTERS2 e = {.NumAdapters = 16, .pAdapters = list};
   NT(D3DKMTEnumAdapters2(&e));
   for (ULONG i = 0; i < e.NumAdapters; i++) {
      struct gg_query_out q = {0};
      D3DKMT_QUERYADAPTERINFO a = {.hAdapter = list[i].hAdapter, .Type = KMTQAITYPE_UMDRIVERPRIVATE, .pPrivateDriverData = &q, .PrivateDriverDataSize = sizeof(q)};
      if (D3DKMTQueryAdapterInfo(&a) >= 0 && q.h.size == sizeof(q) && q.chip_id == 0x07010000)
         return list[i].hAdapter;
   }
   return 0;
}

int main(int argc, char **argv)
{
   uint32_t exact = 0, jobs = 0;
   CHECK(pkt4(0x88d8, 3) == (4u << 28 | 3 | 1u << 7 | 0x88d8u << 8 | odd(0x88d8) << 27) && pkt7(0x26, 0) == 0x70268000);
   D3DKMT_CREATEDEVICE d = {.hAdapter = find()};
   CHECK(d.hAdapter);
   NT(D3DKMTCreateDevice(&d));
   dev = d.hDevice;
   D3DKMT_CREATEPAGINGQUEUE pq = {.hDevice = dev};
   NT(D3DKMTCreatePagingQueue(&pq));
   queue = pq.hPagingQueue; queue_sync = pq.hSyncObject;
   cmd = create(CMD_VA, 0x10000);
   for (uint32_t b = 0; b < BOS; b++)
      cpu[b] = create(bo[b].va, bo[b].bytes);
   D3DKMT_CREATECONTEXTVIRTUAL cv = {.hDevice = dev, .EngineAffinity = 1, .ClientHint = D3DKMT_CLIENTHINT_VULKAN};
   NT(D3DKMTCreateContextVirtual(&cv));
   context = cv.hContext;
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 so = {.hDevice = dev};
   so.Info.Type = D3DDDI_MONITORED_FENCE;
   NT(D3DKMTCreateSynchronizationObject2(&so));
   fence = so.hSyncObject;
   if (argc > 1 && !strcmp(argv[1], "hang"))
      return hang();
#define RUN(mask, ...) do { STEP(__VA_ARGS__); int e_ = job(mask); jobs++; exact += e_; STEP("  completed, pixels %s", e_ ? "exact" : "DIFFER"); } while (0)
   RUN(1u << 0, "case %08x: %s", bo[0].va, bo[0].what);
   RUN(1u << 5, "case %08x: %s", bo[5].va, bo[5].what);
   RUN(1u << 4, "case %08x: %s", bo[4].va, bo[4].what);
   for (uint32_t b = 1; b <= 3; b++)
      RUN(1u << b, "case %08x: %s", bo[b].va, bo[b].what);
   RUN(0xe, "three faulting targets in one job");
   STEP("40 faulting jobs in a row");
   for (int i = 0; i < 40; i++, jobs++)
      exact += job(1u << 1);
   STEP("jobs %u, exact %u", jobs, exact);
   STEP("FAULTS PASS");
   return 0; /* the process end frees everything */
}
