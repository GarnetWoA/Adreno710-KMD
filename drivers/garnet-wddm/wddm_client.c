/* First WDDM client, no user-mode driver: wddm_client ROUNDS [DIR [cached]]. cached = every allocation GW_CACHED: proves the GPU snoops both ways.
 *   ROUNDS alone  memory, page tables, NOP jobs and fences through dxgkrnl
 *   with DIR      each job is the compute fixture proven with gpu_m3.c (stg.bin, mesa.bin), all memory compared.
 *                 The `none` build executes nothing, so there it must FAIL: that is the negative control. */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef LONG NTSTATUS;
#include <d3dkmthk.h>
#include "garnet_wddm_abi.h"

#define BYTES 0x100000u
#define ALLOCS 8
#define PATTERN(w, i) ((w) * 2654435761u + (uint32_t)(i))
#define NOP_DWORDS 16u
#define NOP 0x7010800fu /* CP_NOP, 15 dwords follow */
/* Fixture layout: see gpu_m3.c. */
#define FIX_BYTES 86016u
#define FIX_WORDS (FIX_BYTES / 4)
#define IB 0x4000u
#define IB_DWORDS 0xb7u
#define SSBO 0x3000u
#define DESC 0x14010u
#define STG_IMM 0x2000u
#define STEP(...) (printf(__VA_ARGS__), putchar('\n'), fflush(stdout))
#define NT(call) do { NTSTATUS s_ = (call); if (s_ < 0) { STEP("FAIL line %d: %s = %08lx", __LINE__, #call, (unsigned long)s_); ExitProcess(1); } } while (0)
#define CHECK(x) do { if (!(x)) { STEP("FAIL line %d: %s", __LINE__, #x); ExitProcess(1); } } while (0)

static D3DKMT_HANDLE dev;
static uint32_t image[2][FIX_WORDS], want[BYTES / 4], got[BYTES / 4];

static void wait_fence(D3DKMT_HANDLE object, UINT64 value)
{
   HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU w = {.hDevice = dev, .ObjectCount = 1, .ObjectHandleArray = &object, .FenceValueArray = &value, .hAsyncEvent = done};
   NT(D3DKMTWaitForSynchronizationObjectFromCpu(&w));
   CHECK(WaitForSingleObject(done, 5000) == WAIT_OBJECT_0);
   CloseHandle(done);
}

static uint32_t *lock(D3DKMT_HANDLE bo)
{
   D3DKMT_LOCK2 l = {.hDevice = dev, .hAllocation = bo};
   NT(D3DKMTLock2(&l));
   return l.pData;
}
static void unlock(D3DKMT_HANDLE bo)
{
   D3DKMT_UNLOCK2 u = {.hDevice = dev, .hAllocation = bo};
   NT(D3DKMTUnlock2(&u));
}

static void load(const char *dir)
{
   static const char *const name[2] = {"stg.bin", "mesa.bin"};
   for (int i = 0; i < 2; i++) {
      char path[MAX_PATH];
      snprintf(path, sizeof(path), "%s\\%s", dir, name[i]);
      FILE *f = fopen(path, "rb");
      CHECK(f && fread(image[i], 1, FIX_BYTES, f) == FIX_BYTES && fgetc(f) == EOF);
      fclose(f);
   }
}

/* gpu_m3.c prepare(): fixture relocated to va, output moved to page `ssbo`; leaves in `want` the memory after the job. */
static void prepare(uint32_t *p, uint64_t va, int which, uint32_t ssbo, int bo)
{
   for (uint32_t w = 0; w < BYTES / 4; w++)
      want[w] = PATTERN(w, bo);
   memcpy(want, image[which], FIX_BYTES);
   for (uint32_t i = 0; i < FIX_WORDS; i++)
      if (want[i] >= GG_VA_START && want[i] < GG_VA_START + FIX_BYTES)
         want[i] += (uint32_t)(va - GG_VA_START);
   want[DESC / 4] = (uint32_t)va + ssbo;
   if (!which)
      want[STG_IMM / 4] = (uint32_t)va + ssbo;
   memset((uint8_t *)want + SSBO, 0xff, 0x1000);
   memset((uint8_t *)want + ssbo, 0xff, 0x1000);
   memcpy(p, want, BYTES);
   want[0] = want[0x1000 / 4] = 1;
   for (uint32_t i = 0; i < 32; i++)
      want[ssbo / 4 + i] = i;
}

static void verify(const uint32_t *p, int round)
{
   memcpy(got, p, BYTES);
   for (uint32_t w = 0; w < BYTES / 4; w++)
      if (got[w] != want[w]) {
         STEP("FAIL round %d: offset 0x%x is %08x, expected %08x", round, w * 4, got[w], want[w]);
         ExitProcess(1);
      }
}

static D3DKMT_HANDLE find(void)
{
   D3DKMT_ADAPTERINFO list[16];
   D3DKMT_ENUMADAPTERS2 e = {.NumAdapters = 16, .pAdapters = list};
   D3DKMT_HANDLE ours = 0;
   NT(D3DKMTEnumAdapters2(&e));
   for (ULONG i = 0; i < e.NumAdapters; i++) {
      struct gg_query_out q = {0};
      D3DKMT_QUERYADAPTERINFO a = {.hAdapter = list[i].hAdapter, .Type = KMTQAITYPE_UMDRIVERPRIVATE, .pPrivateDriverData = &q, .PrivateDriverDataSize = sizeof(q)};
      NTSTATUS s = D3DKMTQueryAdapterInfo(&a);
      STEP("adapter %lu: sources %lu, query %08lx, chip %llx", i, list[i].NumOfSources, (unsigned long)s, (unsigned long long)q.chip_id);
      if (s >= 0 && q.h.size == sizeof(q) && q.chip_id == 0x07010000)
         ours = list[i].hAdapter;
   }
   return ours;
}

int main(int argc, char **argv)
{
   int rounds = argc > 1 ? atoi(argv[1]) : 1, compute = argc > 2;
   D3DKMT_HANDLE bo[ALLOCS], fence;
   UINT64 va[ALLOCS], value = 0;

   if (compute)
      load(argv[2]);
   D3DKMT_CREATEDEVICE d = {.hAdapter = find()};
   CHECK(d.hAdapter);
   NT(D3DKMTCreateDevice(&d));
   dev = d.hDevice;
   STEP("device");
   D3DKMT_CREATEPAGINGQUEUE pq = {.hDevice = dev};
   NT(D3DKMTCreatePagingQueue(&pq));
   STEP("paging queue");

   for (int i = 0; i < ALLOCS; i++) {
      struct gw_alloc priv = {GW_MAGIC, argc > 3 ? GW_CACHED : 0, BYTES};
      D3DDDI_ALLOCATIONINFO2 info = {.pPrivateDriverData = &priv, .PrivateDriverDataSize = sizeof(priv)};
      D3DKMT_CREATEALLOCATION c = {.hDevice = dev, .NumAllocations = 1, .pAllocationInfo2 = &info};
      NT(D3DKMTCreateAllocation2(&c));
      bo[i] = info.hAllocation;
      D3DDDI_MAPGPUVIRTUALADDRESS m = {.hPagingQueue = pq.hPagingQueue, .MinimumAddress = 0x01000000, .MaximumAddress = GW_VA_END, .hAllocation = bo[i],
                                       .SizeInPages = BYTES / 4096};
      m.Protection.Write = 1;
      NT(D3DKMTMapGpuVirtualAddress(&m));
      va[i] = m.VirtualAddress;
      CHECK(va[i] >= 0x01000000 && va[i] + BYTES <= GW_VA_END);
      wait_fence(pq.hSyncObject, m.PagingFenceValue);
      STEP("allocation %d at %llx", i, (unsigned long long)va[i]);
   }
   for (int pass = 0; pass < 2; pass++) { /* the second pass brings evicted memory back */
      D3DDDI_MAKERESIDENT r = {.hPagingQueue = pq.hPagingQueue, .NumAllocations = ALLOCS, .AllocationList = bo};
      NT(D3DKMTMakeResident(&r));
      wait_fence(pq.hSyncObject, r.PagingFenceValue);
      STEP("resident, pass %d", pass);
      for (int i = 0; i < ALLOCS; i++) {
         uint32_t *p = lock(bo[i]);
         for (uint32_t w = 0; w < BYTES / 4; w++) {
            if (pass)
               CHECK(p[w] == PATTERN(w, i));
            else
               p[w] = PATTERN(w, i);
         }
         if (pass) { /* a real GPU executes this */
            memset(p, 0, NOP_DWORDS * 4);
            p[0] = NOP;
         }
         unlock(bo[i]);
      }
      STEP("CPU data %s", pass ? "intact" : "written");
      if (!pass) {
         D3DKMT_EVICT ev = {.hDevice = dev, .NumAllocations = ALLOCS, .AllocationList = bo};
         NT(D3DKMTEvict(&ev));
         STEP("evicted");
      }
   }

   D3DKMT_CREATECONTEXTVIRTUAL cv = {.hDevice = dev, .EngineAffinity = 1, .ClientHint = D3DKMT_CLIENTHINT_VULKAN};
   NT(D3DKMTCreateContextVirtual(&cv));
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 so = {.hDevice = dev};
   so.Info.Type = D3DDDI_MONITORED_FENCE;
   NT(D3DKMTCreateSynchronizationObject2(&so));
   fence = so.hSyncObject;
   STEP("context and fence");
   for (int i = 0; i < rounds; i++) {
      int at = i % ALLOCS;
      uint32_t *p = NULL;
      if (compute) {
         p = lock(bo[at]);
         prepare(p, va[at], i / ALLOCS & 1, 0x5000 + (uint32_t)i % 15 * 0x1000, at); /* pages the fixture leaves unused */
      }
      struct { struct gw_submit h; struct gg_ib ib; } priv = {{GW_MAGIC, 1}, {va[at] + (compute ? IB : 0), compute ? IB_DWORDS : NOP_DWORDS, 0}};
      D3DKMT_SUBMITCOMMAND s = {.Commands = priv.ib.iova, .CommandLength = priv.ib.dwords * 4, .BroadcastContextCount = 1, .BroadcastContext = {cv.hContext},
                                .pPrivateDriverData = &priv, .PrivateDriverDataSize = sizeof(priv)};
      NT(D3DKMTSubmitCommand(&s));
      value++;
      D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU g = {.hContext = cv.hContext, .ObjectCount = 1, .ObjectHandleArray = &fence, .MonitoredFenceValueArray = &value};
      NT(D3DKMTSignalSynchronizationObjectFromGpu(&g));
      wait_fence(fence, value);
      if (compute) {
         verify(p, i);
         unlock(bo[at]);
      }
      if (!i)
         STEP("first job complete");
   }
   D3DKMT_GETDEVICESTATE st = {.hDevice = dev, .StateType = D3DKMT_DEVICESTATE_EXECUTION};
   NT(D3DKMTGetDeviceState(&st));
   CHECK(st.ExecutionState == D3DKMT_DEVICEEXECUTION_ACTIVE);
   STEP("%d %s jobs complete, device active", rounds, compute ? "exact compute" : "NOP");

   D3DKMT_DESTROYCONTEXT dc = {cv.hContext};
   NT(D3DKMTDestroyContext(&dc));
   D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds = {fence};
   NT(D3DKMTDestroySynchronizationObject(&ds));
   D3DKMT_DESTROYALLOCATION2 da = {.hDevice = dev, .phAllocationList = bo, .AllocationCount = ALLOCS};
   NT(D3DKMTDestroyAllocation2(&da));
   D3DDDI_DESTROYPAGINGQUEUE dq = {pq.hPagingQueue};
   NT(D3DKMTDestroyPagingQueue(&dq));
   D3DKMT_DESTROYDEVICE dd = {dev};
   NT(D3DKMTDestroyDevice(&dd));
   STEP("CLIENT PASS");
   return 0;
}
