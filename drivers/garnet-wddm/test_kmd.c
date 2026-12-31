/* Runs the real DDIs of kmd.c on the host (test_kmd.sh). Returns 0 or the failing line. */
#include <ntddk.h>
#include <dispmprt.h>
static ULONGLONG now;
static void tick(void);
#undef KeQueryInterruptTime
#define KeQueryInterruptTime() now
#define ExAllocateTimer(...) NULL
#define KeDelayExecutionThread(...) tick()
#define MmGetPhysicalAddress(p) ((PHYSICAL_ADDRESS){.QuadPart = 4096})
#include "kmd.c"

#include "test_stubs.h"

const int hw_keeps_state = 0; /* the journal stays in memory */
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
#define HANDLE_GIVEN ((HANDLE)(ULONG_PTR)0xffffe304cb86d030ull)

static uint64_t leaf = 0x1443;
static int contained, unsafe;
static void stub_lock(void) {}
static void tick(void)
{
   now += 1000000;
   if (now > 50000000) __fastfail(1);
   ex_step(&A.ex);
}
enum hw_result hw_gate(void) { return HW_BUSY; }
void hw_contain(void) { contained = 1; }
void hw_tables_written(const void *p, uint32_t n) { if (p == &leaf && n && !contained) unsafe = 1; }
int hw_root_entry(uint32_t s, uint32_t i, uint64_t pa) { return s && !i && !pa; }

static NTSTATUS query(DXGK_QUERYADAPTERINFOTYPE type, void *out, UINT bytes)
{
   DXGKARG_QUERYADAPTERINFO q = {0};
   q.Type = type;
   q.pOutputData = out;
   q.OutputDataSize = bytes;
   return QueryAdapterInfo(&A, &q);
}

__declspec(dllexport) int test(void)
{
   DXGK_PHYSICALADAPTERCAPS c;
   DXGK_DRIVERCAPS d;
   DXGKARG_SETROOTPAGETABLE root = {0};
   DXGKARG_BUILDPAGINGBUFFER b = {0};
   DXGK_PTE pte = {0};

   int r;
   if ((r = entry()) || (r = surfaces()))
      return r;
   A.dxgk.DeviceHandle = HANDLE_GIVEN;
   memset(&c, 0xa5, sizeof(c));
   CHECK(query(DXGKQAITYPE_PHYSICALADAPTERCAPS, &c, sizeof(c)) == STATUS_SUCCESS);
   CHECK(c.DxgkPhysicalAdapterHandle == HANDLE_GIVEN); /* NULL = bugcheck 0x7E in VidMm */
   CHECK(c.NumExecutionNodes == 1 && !c.PagingNodeIndex && c.Flags.Value == 2);

   DXGKARG_CALIBRATEGPUCLOCK clock;
   DXGKARG_RESETENGINE engine = {0};
   CHECK(CalibrateGpuClock(&A, 0, 0, &clock) == STATUS_NOT_IMPLEMENTED && ResetEngine(&A, &engine) == STATUS_UNSUCCESSFUL);
   CHECK(journal.e[journal_next-2].what == L_CALL && journal.e[journal_next-1].what == L_CALL && journal.e[journal_next-2].a != journal.e[journal_next-1].a);

   memset(&c, 0xa5, sizeof(c));
   CHECK(query(DXGKQAITYPE_PHYSICALADAPTERCAPS, &c, sizeof(c) - 1) == STATUS_BUFFER_TOO_SMALL);
   for (UINT i = 0; i < sizeof(c); i++)
      CHECK(((UCHAR *)&c)[i] == 0xa5);

   CHECK(query(DXGKQAITYPE_DRIVERCAPS, &d, sizeof(d)) == STATUS_SUCCESS);
   CHECK(d.GpuEngineTopology.NbAsymetricProcessingNodes == 1 && d.MemoryManagementCaps.GpuMmuSupported);

   DXGK_SEGMENTDESCRIPTOR4 g;
   DXGK_QUERYSEGMENTOUT4 so = {.pSegmentDescriptor = (BYTE *)&g, .SegmentDescriptorStride = sizeof(g)};
   CHECK(query(DXGKQAITYPE_QUERYSEGMENT4, &so, sizeof(so)) == STATUS_SUCCESS && so.NbSegment == 1);
   CHECK(g.Flags.LocalBudgetGroup && !g.Flags.NonLocalBudgetGroup); /* else dxgmms2 divides by 0 */

   DXGK_NODE_PERFDATA n;
   UINT node = 0;
   DXGKARG_QUERYADAPTERINFO q = {0};
   q.Type = DXGKQAITYPE_NODEPERFDATA;
   q.pInputData = &node;
   q.InputDataSize = sizeof(node);
   q.pOutputData = &n;
   q.OutputDataSize = sizeof(n);
   CHECK(QueryAdapterInfo(&A, &q) == STATUS_SUCCESS && n.Frequency == 345000000 && !n.Voltage);
   node = 1;
   CHECK(QueryAdapterInfo(&A, &q) == STATUS_INVALID_PARAMETER);

   SetRootPageTable(&A, &root); /* no context: logged, not followed */
   CHECK(journal.e[journal_next - 1].what == L_UNEXPECTED && journal.e[journal_next - 1].a == 6);

   pte.Valid = pte.Zero = 1;
   b.Operation = DXGK_OPERATION_UPDATE_PAGE_TABLE;
   b.UpdatePageTable.pPageTableEntries = &pte;
   b.UpdatePageTable.NumPageTableEntries = 1;
   CHECK(BuildPagingBuffer(&A, &b) == STATUS_NOT_SUPPORTED); /* no table address */
   CHECK(journal.e[journal_next - 2].what == L_PTE_ODD && journal.e[journal_next - 2].b == 3);

   /* Hung FIFO head: VidMm removes a valid leaf before Windows can enter ResetFromTimeout. */
   static const struct ex_os fake = {stub_lock, stub_lock, NULL, NULL, NULL};
   A.ex.os = &fake;
   A.ex.running = A.ex.tail = 1;
   A.ex.fifo[0].slot = 1;
   A.mmu.wait = wait_idle;
   pte.Valid = pte.Zero = 0;
   b.UpdatePageTable.UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
   b.UpdatePageTable.PageTableAddress.CpuVirtual = &leaf;
   CHECK(BuildPagingBuffer(&A, &b) == STATUS_SUCCESS);
   CHECK(!unsafe && contained && !leaf && A.ex.lost && !A.ex.last_completed);

   while (journal_next < LOG_ROUTINE)
      note(L_SUBMIT, 0, 0, 0);
   note(L_SUBMIT, 0, 0, 0);
   note(L_DISPLAY, 2, 0, 1);
   note(L_DISPLAY, 4, 0, 1);
   CHECK(journal_next == LOG_ROUTINE);
   note(L_LOST, 7, 0, 0); /* an error after a long run still gets in */
   CHECK(journal_next == LOG_ROUTINE + 1 && journal.e[LOG_ROUTINE].what == L_LOST);
   return 0;
}
