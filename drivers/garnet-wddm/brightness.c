/* Included only by the full miniport with GW_BRIGHTNESS. */
/* Each LP call must gate clocks, wait for a fresh frame and trigger once. deadline_ms
 * bounds the wait for completion. BL_LATE leaves the command unsent. */
enum { BL_DONE=1, BL_BUSY=2, BL_RESIDUE=4, BL_ERROR=8, BL_TIMEOUT=16, BL_LATE=32 /* nothing sent, no fault */ };
int panel_ready(void);
unsigned panel_lp(ULONG header, ULONG data, unsigned deadline_ms);
int panel_finish(void); /* Only after clean, empty, idle DONE. */

static struct bl_state {
   KMUTEX mutex;
   PDEVICE_OBJECT pdo;
   LONG refs;
   unsigned current, off, retry; /* wanted percent + 1 */
   int valid, failed, stopped, dirty, worker, boosted;
   KPRIORITY before;
} B;

static void bl_init(PDEVICE_OBJECT pdo)
{
   B = (struct bl_state){0};
   KeInitializeMutex(&B.mutex, 0);
   B.pdo = pdo;
}
static void bl_lock(void) { KeWaitForSingleObject(&B.mutex, Executive, KernelMode, FALSE, NULL); }
static void bl_unlock(void) { KeReleaseMutex(&B.mutex, FALSE); }

static NTSTATUS bl_registry(ULONG *value, int store)
{
   HANDLE key;
   DECLARE_CONST_UNICODE_STRING(name, L"BrightnessPercent");
   NTSTATUS s = IoOpenDeviceRegistryKey(B.pdo, PLUGPLAY_REGKEY_DRIVER, store ? KEY_SET_VALUE : KEY_QUERY_VALUE, &key);
   if (!NT_SUCCESS(s)) return s;
   if (store) {
      s = ZwSetValueKey(key, (PUNICODE_STRING)&name, 0, REG_DWORD, value, sizeof(*value));
   } else {
      ULONG buf[4], used;
      PKEY_VALUE_PARTIAL_INFORMATION v = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
      s = ZwQueryValueKey(key, (PUNICODE_STRING)&name, KeyValuePartialInformation, buf, sizeof(buf), &used);
      if (NT_SUCCESS(s)) {
         if (v->Type != REG_DWORD || v->DataLength != sizeof(*value)) {
            ZwClose(key);
            return STATUS_INVALID_PARAMETER;
         }
         RtlCopyMemory(value, v->Data, sizeof(*value));
         if (*value > 100) s = STATUS_INVALID_PARAMETER;
      }
   }
   ZwClose(key);
   return s;
}

/* Only our logger, only from VIDEO_DONE through the trigger. */
static void bl_boost(void)
{
   if (!B.worker) return;
   B.before = KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
   B.boosted = 1;
}
static void bl_restore(void)
{
   if (!B.boosted) return;
   KeSetPriorityThread(KeGetCurrentThread(), B.before);
   B.boosted = 0;
}
static NTSTATUS bl_apply(unsigned p)
{
   /* 52: a level Android used here at night (its floor is 8). 2047: normal maximum; above is HBM, never (user). Square: the eye sees even steps. */
   ULONG v = 52 + (1995 * p * p + 5000) / 10000;
   ULONG data = 0xff000051 | (v & 0xff00) | ((v & 255) << 16);
   unsigned result = panel_lp(0xc0390003, data, 200);
   if (result == BL_LATE) return STATUS_DEVICE_BUSY;
   if (result != BL_DONE || !panel_finish()) {
      B.failed = 1;
      return STATUS_DEVICE_HARDWARE_ERROR;
   }
   B.current = p;
   B.valid = 1;
   return STATUS_SUCCESS;
}
static void bl_start(void)
{
   bl_lock();
   if (!B.valid && !B.failed && !B.stopped && !B.off && panel_ready()) {
#ifdef GW_PANEL_ONCE
      B.stopped = 1; /* No registry, interface or second send, even after success. */
      bl_apply(0);
#else
      ULONG p;
      if (!NT_SUCCESS(bl_registry(&p, 0))) p = 36; /* level 311, near Android's initial 307 */
      if (bl_apply(p)==STATUS_DEVICE_BUSY) B.retry=p+1;
#endif
   }
   bl_unlock();
}
static void bl_stop(void)
{
   bl_lock();
   B.stopped = 1;
   bl_unlock();
}
static void bl_power(ULONG uid, int on)
{
   unsigned bit = uid == DISPLAY_ADAPTER_HW_ID ? 1 : 2;
   bl_lock();
   if (on) B.off &= ~bit;
   else B.off |= bit;
   bl_unlock();
}
static NTSTATUS bl_save(void)
{
   ULONG value=B.current;
#ifdef GW_FLIP_TRIAL
   bl_unlock(); /* only the logger persists changes */
   NTSTATUS s=bl_registry(&value,1);
   bl_lock();
   if (value!=B.current) return s;
#else
   NTSTATUS s=bl_registry(&value,1);
#endif
   B.dirty=!NT_SUCCESS(s);
   return s;
}
static void bl_retry(void)
{
   bl_lock();
   if (B.retry && !B.failed && !B.stopped && !B.off) {
      B.worker=1;
      NTSTATUS s=bl_apply(B.retry-1);
      B.worker=0;
      if (s!=STATUS_DEVICE_BUSY) B.retry=0;
#ifndef GW_FLIP_TRIAL
      if (NT_SUCCESS(s) && B.dirty) bl_save();
#endif
   }
#ifdef GW_FLIP_TRIAL
   if (B.dirty && !B.retry && !B.stopped) bl_save();
#endif
   bl_unlock();
}
static NTSTATUS bl_set(PVOID ctx, UCHAR p)
{
   UNREFERENCED_PARAMETER(ctx);
   if (p > 100) return STATUS_INVALID_PARAMETER;
   NTSTATUS s = STATUS_DEVICE_NOT_READY;
   bl_lock();
   if ((B.valid || B.retry) && !B.failed && !B.stopped && !B.off) {
      s = STATUS_SUCCESS;
      B.retry=0;
      int start = (int)B.current, delta = (int)p - start;
      /* Four frame-spaced samples at most. Each successful step is observable. */
      for (int i = 1; i <= 4 && (delta || !B.valid); ++i) {
         if (!B.valid) i=4;
         unsigned next = (unsigned)(start + delta * i / 4);
         if (B.valid && next == B.current) continue;
         s = bl_apply(next);
         if (s==STATUS_DEVICE_BUSY) { /* bl_retry sends it. An error here makes Windows go back to the level before. */
            B.retry=p+1; B.dirty=1;
            s=STATUS_SUCCESS;
            break;
         }
         if (!NT_SUCCESS(s)) break;
         B.dirty = 1;
      }
#ifndef GW_FLIP_TRIAL
      if (NT_SUCCESS(s) && B.dirty && !B.retry) s=bl_save();
#endif
   }
   bl_unlock();
   return s;
}
static NTSTATUS bl_get(PVOID ctx, PUCHAR p)
{
   UNREFERENCED_PARAMETER(ctx);
   bl_lock();
   NTSTATUS s = (B.valid || B.retry) && !B.stopped ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
   if (NT_SUCCESS(s)) *p = (UCHAR)(B.retry ? B.retry-1 : B.current);
   bl_unlock();
   return s;
}
static NTSTATUS bl_levels(PVOID ctx, ULONG size, PUCHAR count, PUCHAR levels)
{
   UNREFERENCED_PARAMETER(ctx);
   *count = 101;
   if (size < 101) return STATUS_BUFFER_TOO_SMALL;
   for (unsigned j = 0; j <= 100; ++j) levels[j] = (UCHAR)j;
   return STATUS_SUCCESS;
}
static void bl_ref(PVOID ctx) { UNREFERENCED_PARAMETER(ctx); InterlockedIncrement(&B.refs); }
static void bl_unref(PVOID ctx) { UNREFERENCED_PARAMETER(ctx); InterlockedDecrement(&B.refs); }
static DXGKDDI_QUERY_INTERFACE QueryInterface;
static NTSTATUS QueryInterface(IN_CONST_PVOID ctx, IN_PQUERY_INTERFACE q)
{
   UNREFERENCED_PARAMETER(ctx);
   if (!q->InterfaceType || !q->Interface || q->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_1 ||
       q->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE) || !InlineIsEqualGUID(q->InterfaceType, &GUID_DEVINTERFACE_BRIGHTNESS))
      return STATUS_NOT_SUPPORTED;
   bl_lock();
   NTSTATUS s = STATUS_NOT_SUPPORTED;
   if ((B.valid || B.retry) && !B.failed && !B.stopped) {
      DXGK_BRIGHTNESS_INTERFACE *i = (DXGK_BRIGHTNESS_INTERFACE *)q->Interface;
      *i = (DXGK_BRIGHTNESS_INTERFACE){sizeof(*i), 1, &B, bl_ref, bl_unref, bl_levels, bl_set, bl_get};
      bl_ref(&B);
      s = STATUS_SUCCESS;
   }
   bl_unlock();
   return s;
}
