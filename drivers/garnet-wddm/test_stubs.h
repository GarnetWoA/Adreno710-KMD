/* Kernel imports of kmd.c for the host tests; test_kmd.sh points the imports here. After kmd.c. */
static uint8_t pool[1 << 20];
static SIZE_T pooled;
static int blocks, order; /* order: digits of what was called, oldest first */
static NTSTATUS open_result, set_result, flush_result;
PVOID stub_alloc(POOL_FLAGS f, SIZE_T n, ULONG t)
{
   UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(t);
   PVOID p = pool + pooled;
   pooled += (n + 15) & ~15ull;
   blocks++;
   return pooled <= sizeof(pool) ? p : NULL;
}
VOID stub_free(PVOID p, ULONG t) { memset(p, 0xdd, 16); UNREFERENCED_PARAMETER(t); blocks--; }
VOID stub_nothing(PVOID p) { UNREFERENCED_PARAMETER(p); }
KIRQL stub_raise(PKSPIN_LOCK l) { UNREFERENCED_PARAMETER(l); return PASSIVE_LEVEL; }
VOID stub_event(PRKEVENT e, EVENT_TYPE t, BOOLEAN b) { UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(b); }
NTSTATUS stub_open(PHANDLE h, ACCESS_MASK m, POBJECT_ATTRIBUTES o) { UNREFERENCED_PARAMETER(m); order = order * 10 + (o->ObjectName->Length == 6 ? 1 : 9); *h = (HANDLE)(ULONG_PTR)4; return open_result; }
NTSTATUS stub_set(HANDLE h, PUNICODE_STRING n, ULONG i, ULONG type, PVOID data, ULONG size)
{
   UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i);
#ifdef GW_FLIP_TRIAL
   FAKE_CHECK(!panel_locked && !rf_busy);
   if (h==(HANDLE)4 && n->Buffer[0]=='F') {
      FAKE_CHECK(type==REG_DWORD && size==4);
      if (n->Buffer[4]=='A') arm=*(ULONG *)data; else state=*(ULONG *)data;
      return STATUS_SUCCESS;
   }
#endif
   int right = n->Length == 10 && n->Buffer[0] == 'S' && n->Buffer[4] == 't' && type == REG_DWORD && size == 4 && *(ULONG *)data == 4;
   order = order * 10 + (right ? 2 : 9);
   return set_result;
}
NTSTATUS stub_flush(HANDLE h) {
#ifdef GW_REFRESH_TEST
#ifdef GW_FLIP_TRIAL
   FAKE_CHECK(!panel_locked && !rf_busy);
   if (h==(HANDLE)4) {
      if (scenario==10 && state==400) return STATUS_UNSUCCESSFUL;
      saved=state;
   }
#endif
#ifdef GW_VSYNC_IRQ
   irq_saved=vi.want;
#endif
   if (h==(HANDLE)7) { flushed=journal.n; return flush_result; }
#endif
   UNREFERENCED_PARAMETER(h); order = order * 10 + 3; return flush_result;
}
NTSTATUS stub_close(HANDLE h) { UNREFERENCED_PARAMETER(h); order = order * 10 + 4; return STATUS_SUCCESS; }
NTSTATUS DxgkInitialize(PDRIVER_OBJECT d, PUNICODE_STRING p, PDRIVER_INITIALIZATION_DATA i)
{
   UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(p);
#ifdef GW_DISPLAY
   slots = *i;
   if (i->DxgkDdiSetTargetGamma != SetTargetGamma) return STATUS_INVALID_PARAMETER;
   if (i->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay != SetVidPnSourceAddressWithMultiPlaneOverlay) return STATUS_INVALID_PARAMETER; /* 0xD1 */
#else
   if (i->DxgkDdiSetTargetGamma) return STATUS_INVALID_PARAMETER;
#endif
   order = order * 10 + (i->DxgkDdiStartDevice && i->Version == 0xC004 ? 5 : 9);
   return STATUS_SUCCESS;
}

static NTSTATUS create(void *data, UINT bytes, DXGK_ALLOCATIONINFO *o)
{
   DXGKARG_CREATEALLOCATION a = {.NumAllocations = 1, .pAllocationInfo = o};
   RtlZeroMemory(o, sizeof(*o));
   o->pPrivateDriverData = data;
   o->PrivateDriverDataSize = bytes;
   return CreateAllocation(&A, &a);
}

static int entry(void) /* at boot the registry cannot be flushed yet (c000014d, 0.0.47.0 did not load): nothing here depends on it */
{
   UNICODE_STRING path = {6, 6, L"abc"};
   PVOID ctx;
   open_result = set_result = flush_result = STATUS_REGISTRY_IO_FAILED;
   order = 0;
   if (DriverEntry(NULL, &path) != STATUS_SUCCESS || order != 5) return __LINE__;
   if (AddDevice(NULL, &ctx) != STATUS_SUCCESS || order != 5) return __LINE__; /* and Start stays as it is */
   if (NT_SUCCESS(AddDevice(NULL, &ctx))) return __LINE__;
   open_result = set_result = flush_result = 0;
   return 0;
}

/* struct gw_surface: both variants, same answer as gs_valid() of the user-mode driver, cache attribute as asked. */
static int surfaces(void)
{
   struct gw_surface s;
   DXGK_ALLOCATIONINFO o;
#define GOOD() (gs_describe(&s, 100, 30, 87, 0)) /* pitch 512, 32 rows, 4 pages, rounded to 64 KiB */
#define REFUSED(change) do { GOOD(); change; if (NT_SUCCESS(create(&s, sizeof(s), &o)) || o.hAllocation) return __LINE__; } while (0)
   if (!GOOD() || s.pitch != 512 || s.bytes != 65536) return __LINE__;
   if (create(&s, sizeof(s), &o) || o.Size != 65536 || o.FlagsWddm2.Cached || o.FlagsWddm2.AccessedPhysically) return __LINE__;
   DXGKARG_DESTROYALLOCATION d = {.NumAllocations = 1, .pAllocationList = &o.hAllocation};
   if (DestroyAllocation(&A, &d)) return __LINE__;
   GOOD(); s.flags = GW_CACHED;
   if (create(&s, sizeof(s), &o) || !o.FlagsWddm2.Cached) return __LINE__;
   int before = blocks;
   REFUSED(s.magic = GW_MAGIC);
   REFUSED(s.flags = 4);
   REFUSED(s.modifier = 1);
   REFUSED(s.rotation = 5);
   REFUSED(s.format = 70);
   REFUSED(s.width = 0);
   REFUSED(s.width = 0x40000040; s.pitch = 256);
   REFUSED(s.width = 129);
   REFUSED(s.pitch = 516); /* the user-mode driver would refuse it on open */
   REFUSED(s.bytes = 512 * 30); /* rows not padded to blocks of 4, no whole pages */
   REFUSED(s.bytes = 12288);
   REFUSED(s.bytes = GW_VA_END);
   GOOD();
   if (NT_SUCCESS(create(&s, sizeof(s) - 1, &o)) || NT_SUCCESS(create(&s, sizeof(struct gw_alloc), &o)) || NT_SUCCESS(create(NULL, sizeof(s), &o))) return __LINE__;
   struct gw_alloc plain = {GW_MAGIC, GW_CACHED, 5000};
   if (create(&plain, sizeof(plain), &o) || o.Size != 8192 || !o.FlagsWddm2.Cached || o.FlagsWddm2.AccessedPhysically) return __LINE__;
   return blocks == before + 1 ? 0 : __LINE__;
}
