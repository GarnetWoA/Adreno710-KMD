/* KMDF shell around core.c: IOCTLs, pages, user mappings, waits. Non-PnP control device, no unload.
 * No MMIO or SCM here: hardware access lives behind gg_hw_* (hw_fake.c until M2).
 * Design and rule tags: collect/2026-12-22-gpu-kmdf/DESIGN.md. */
#include "shell.h"
#include <wdf.h>

DRIVER_INITIALIZE DriverEntry;

/* WDF pastes the type name, hence the typedefs. */
typedef struct file_ctx {
   struct gg_file f;
   PEPROCESS opener; /* referenced until close */
} FILE_CTX;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FILE_CTX, file_ctx)

typedef struct wait_ctx { UINT64 fence, deadline; } WAIT_CTX; /* deadline: interrupt time, ~0 = none */
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(WAIT_CTX, wait_ctx)

struct bo { struct gg_bo b; PMDL mdl; };
C_ASSERT(sizeof(PFN_NUMBER) == sizeof(UINT64)); /* gg_alloc reads the MDL array directly */

static struct gg_core core; /* the lock protects core, armed and every bo */
static WDFWAITLOCK dev_lock;
static WDFQUEUE wait_queue;
static WDFWORKITEM poll_item;
static PEX_TIMER poll_timer;
static BOOLEAN armed;
static volatile LONG power_event;
static HANDLE volatile mapped_pid; /* process that may hold user mappings; written under the lock */

/* Returns now_ms, sampled under the lock [H2]. */
static UINT64 lock(void)
{
   WdfWaitLockAcquire(dev_lock, NULL);
   /* Before START there is no GPU state to lose. */
   if (InterlockedExchange(&power_event, 0) && core.state != GG_STATE_IDLE)
      gg_lost(&core, GG_R_POWER);
   return KeQueryInterruptTime() / 10000;
}
static void unlock(void) { WdfWaitLockRelease(dev_lock); }

int gg_shell_stopping(void) { return power_event || *(volatile uint32_t *)&core.state != GG_STATE_STARTING; }

/* ---- polling ---- */

/* Lock held. No other wake-up source exists: the GPU interrupt stays masked. */
static void arm(UINT64 now_ms)
{
   if (armed || core.state != GG_STATE_READY || core.submitted == core.completed)
      return;
   armed = TRUE;
   ExSetTimer(poll_timer, now_ms <= core.submit_ms + 20 ? -5000 : -20000, 0, NULL); /* 0.5 ms, later 2 ms */
}

/* DISPATCH_LEVEL [M2] */
static EXT_CALLBACK on_timer;
static VOID on_timer(PEX_TIMER timer, PVOID ctx)
{
   UNREFERENCED_PARAMETER(timer);
   UNREFERENCED_PARAMETER(ctx);
   WdfWorkItemEnqueue(poll_item);
}

static void complete_wait(WDFREQUEST req, NTSTATUS s, UINT64 completed)
{
   struct gg_wait_out *out;

   if (s == GG_OK && NT_SUCCESS(s = WdfRequestRetrieveOutputBuffer(req, sizeof(*out), (PVOID *)&out, NULL))) {
      out->h.size = sizeof(*out);
      out->h.version = GG_ABI_VERSION;
      out->completed = completed;
      WdfRequestCompleteWithInformation(req, s, sizeof(*out));
      return;
   }
   WdfRequestComplete(req, s);
}

/* Found requests still belong to the framework: until retrieved, only their context may be touched.
 * Decisions use a snapshot, so nothing is completed under the lock. The owner was checked when the WAIT was queued. */
static EVT_WDF_WORKITEM on_poll;
static VOID on_poll(WDFWORKITEM item)
{
   WDFREQUEST prev = NULL, req, mine;

   UNREFERENCED_PARAMETER(item);
   UINT64 now_ms = lock();
   armed = FALSE;
   gg_poll(&core, now_ms);
   arm(now_ms);
   BOOLEAN ready = core.state == GG_STATE_READY;
   UINT64 completed = core.completed, now = KeQueryInterruptTime(); /* same instant: no timeout for a job already done */
   unlock();

   for (;;) {
      NTSTATUS s = WdfIoQueueFindRequest(wait_queue, prev, NULL, NULL, &req);
      BOOLEAN restart = prev && s == STATUS_NOT_FOUND; /* prev was cancelled under us */
      if (prev)
         WdfObjectDereference(prev);
      prev = NULL;
      if (restart)
         continue;
      if (!NT_SUCCESS(s))
         break;
      const struct wait_ctx *w = wait_ctx(req);
      s = !ready ? GG_REMOVED : w->fence <= completed ? GG_OK : now >= w->deadline ? STATUS_IO_TIMEOUT : GG_PENDING;
      if (s == GG_PENDING) {
         prev = req;
         continue;
      }
      if (NT_SUCCESS(WdfIoQueueRetrieveFoundRequest(wait_queue, req, &mine)))
         complete_wait(mine, s, completed);
      WdfObjectDereference(req);
   }
}

/* IRQL not guaranteed: only a flag [M2]. */
static CALLBACK_FUNCTION on_power;
static VOID on_power(PVOID ctx, PVOID what, PVOID in_s0)
{
   UNREFERENCED_PARAMETER(ctx);
   if ((ULONG_PTR)what == PO_CB_SYSTEM_STATE_LOCK && !in_s0)
      InterlockedExchange(&power_event, 1);
}

/* ---- buffers ---- */

/* gg_ops.release: lock held, PASSIVE_LEVEL. */
void gg_shell_release(void *ctx, struct gg_bo *b)
{
   struct bo *bo = CONTAINING_RECORD(b, struct bo, b);

   UNREFERENCED_PARAMETER(ctx);
   MmFreePagesFromMdl(bo->mdl);
   ExFreePool(bo->mdl);
   ExFreePoolWithTag(bo, GG_TAG);
}

static NTSTATUS do_alloc(struct file_ctx *f, UINT64 bytes, struct gg_alloc_out *out)
{
   PHYSICAL_ADDRESS low = {0}, high, skip = {0};
   NTSTATUS s;

   /* Limits first: page allocation is the expensive step and runs unlocked [M5]. */
   UINT64 now_ms = lock();
   s = gg_can_alloc(&core, &f->f, bytes, now_ms);
   unlock();
   if (s)
      return s;

   struct bo *bo = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*bo), GG_TAG);
   if (!bo)
      return GG_NO_RESOURCE;
   high.QuadPart = (1ll << 40) - 1;
   bo->mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)(gg_pages(bytes) * GG_PAGE_SIZE), MmWriteCombined,
                                     MM_ALLOCATE_FULLY_REQUIRED);
   if (!bo->mdl) {
      ExFreePoolWithTag(bo, GG_TAG);
      return GG_NO_RESOURCE;
   }

   now_ms = lock();
   s = gg_alloc(&core, &f->f, &bo->b, bytes, MmGetMdlPfnArray(bo->mdl), now_ms);
   if (!s) {
      out->bo = bo->b.id;
      out->iova = gg_bo_iova(&bo->b);
      out->bytes = (UINT64)bo->b.pages * GG_PAGE_SIZE;
   }
   unlock();
   if (s)
      gg_shell_release(NULL, &bo->b);
   return s;
}

static PVOID map_user(PMDL mdl)
{
   __try {
      return MmMapLockedPagesSpecifyCache(mdl, UserMode, MmWriteCombined, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
   } __except (EXCEPTION_EXECUTE_HANDLER) {
      return NULL;
   }
}

/* Lock held, opener's address space current. */
static void unmap_user(struct gg_bo *b)
{
   MmUnmapLockedPages((PVOID)(ULONG_PTR)b->user_va, CONTAINING_RECORD(b, struct bo, b)->mdl);
   b->user_va = 0;
}

/* Runs in the caller's context [F4]; the lock covers lookup, map and store [M4]. */
static NTSTATUS do_map(struct file_ctx *f, const struct gg_map_in *in, struct gg_map_out *out)
{
   struct gg_bo *b;
   UINT64 now_ms = lock();
   NTSTATUS s = f->f.cleaned ? GG_CLOSED : PsGetCurrentProcess() != f->opener ? GG_BUSY : GG_OK;

   gg_poll(&core, now_ms);
   if (!s && in->op == GG_MAP && core.state != GG_STATE_READY)
      s = core.state == GG_STATE_LOST ? GG_REMOVED : GG_NOT_READY;
   if (!s)
      s = gg_lookup(&core, &f->f, in->bo, &b);
   if (!s && in->op == GG_MAP) {
      if (b->user_va)
         s = GG_BUSY;
      else if (!(b->user_va = (ULONG_PTR)map_user(CONTAINING_RECORD(b, struct bo, b)->mdl)))
         s = GG_NO_RESOURCE;
      else
         mapped_pid = PsGetCurrentProcessId();
   } else if (!s) {
      if (b->user_va)
         unmap_user(b);
      else
         s = GG_INVALID;
   }
   if (!s) {
      out->user_va = b->user_va;
      out->bytes = (UINT64)b->pages * GG_PAGE_SIZE;
   }
   unlock();
   return s;
}

/* Lock held. The opener is alive: its exit blocks in on_process until we release the lock, then finds cleaned set. */
static void detach_file(struct file_ctx *f, UINT64 now_ms)
{
   KAPC_STATE apc;
   BOOLEAN attach = mapped_pid && PsGetCurrentProcess() != f->opener; /* an opener that never mapped may be gone */

   if (f->f.cleaned)
      return;
   if (core.owner == &f->f && !core.closing) {
      if (attach)
         KeStackAttachProcess((PRKPROCESS)f->opener, &apc);
      for (struct gg_bo *b = core.bos; b; b = b->next)
         if (b->user_va)
            unmap_user(b);
      if (attach)
         KeUnstackDetachProcess(&apc);
      mapped_pid = NULL;
   }
   gg_close(&core, &f->f, now_ms);
   arm(now_ms); /* deferred frees */
}

/* Exit runs in the dying process, before its handles and address space go. A duplicated handle may live on [M3].
 * Only the owner file can hold mappings. While closing, owner may dangle.
 * Unlocked filter: other processes never block here, and pid's own MAP calls are over. */
static VOID on_process(HANDLE parent, HANDLE pid, BOOLEAN create)
{
   UNREFERENCED_PARAMETER(parent);
   if (create || pid != mapped_pid)
      return;
   UINT64 now_ms = lock();
   if (core.owner && !core.closing) {
      struct file_ctx *f = CONTAINING_RECORD(core.owner, struct file_ctx, f);
      if (PsGetProcessId(f->opener) == pid)
         detach_file(f, now_ms);
   }
   unlock();
}

/* ---- file object ---- */

static EVT_WDF_DEVICE_FILE_CREATE on_create;
static VOID on_create(WDFDEVICE dev, WDFREQUEST req, WDFFILEOBJECT file)
{
   PIRP irp = WdfRequestWdmGetIrp(req);
   struct file_ctx *f = file_ctx(file);

   UNREFERENCED_PARAMETER(dev);
   if (IoIsFileOriginRemote(WdfFileObjectWdmGetFileObject(file)) == TRUE) {
      WdfRequestComplete(req, STATUS_ACCESS_DENIED);
      return;
   }
   if (IoIs32bitProcess(irp)) {
      WdfRequestComplete(req, STATUS_NOT_SUPPORTED);
      return;
   }
   f->opener = PsGetCurrentProcess();
   ObReferenceObject(f->opener);
   WdfRequestComplete(req, STATUS_SUCCESS);
}

static EVT_WDF_FILE_CLEANUP on_cleanup;
static VOID on_cleanup(WDFFILEOBJECT file)
{
   UINT64 now_ms = lock();
   detach_file(file_ctx(file), now_ms);
   unlock();
}

static EVT_WDF_FILE_CLOSE on_close;
static VOID on_close(WDFFILEOBJECT file)
{
   ObDereferenceObject(file_ctx(file)->opener);
}

/* ---- requests ---- */

static NTSTATUS do_start(struct gg_start_out *out)
{
   lock();
   NTSTATUS s = gg_start_begin(&core);
   unlock();
   if (s == GG_PENDING) {
      UINT32 stage = 0, wptr = 0;
      int wrote_hw = 0;
      UINT32 reason = gg_hw_start(&core, &stage, &wrote_hw, &wptr); /* unlocked: STATUS works while STARTING */
      lock();
      gg_start_end(&core, stage, reason, wrote_hw, wptr);
      s = core.state == GG_STATE_READY ? GG_OK : core.state == GG_STATE_LOST ? GG_REMOVED : GG_NOT_READY;
      unlock();
   }
   out->state = core.state; /* output only travels on success, STATUS explains failures */
   out->stage = core.stage;
   out->reason = core.reason;
   return s;
}

#ifdef GG_RESET
static NTSTATUS do_reset(const struct file_ctx *f, const struct gg_reset_in *in, struct gg_reset_out *out)
{
   if (in->reserved || in->op < GG_RESET_OOB || in->op > GG_RESET_HUNG)
      return GG_INVALID;
   UINT64 now_ms = lock();
   gg_poll(&core, now_ms);
   NTSTATUS s = core.state == GG_STATE_LOST ? GG_REMOVED : core.state != GG_STATE_READY ? GG_NOT_READY : GG_OK;
   if (!s && (core.submitted != core.completed) != (in->op == GG_RESET_HUNG))
      s = GG_BUSY;
   if (!s && in->op == GG_RESET_HUNG && core.owner != &f->f) /* only its own job */
      s = GG_BUSY;
   if (!s) {
      out->ok = gg_hw_reset(&core, out, in->op);
      if (!out->ok)
         gg_lost(&core, GG_R_HEALTH);
      else if (in->op == GG_RESET_HUNG)
         core.completed = core.submitted;
   }
   unlock();
   return s; /* a failed reset is a result, not an error: the client prints it */
}
#endif

static void do_query(struct gg_query_out *q)
{
   q->page_size = GG_PAGE_SIZE;
   q->max_ibs = GG_MAX_IBS;
   q->max_ib_dwords = GG_MAX_IB_DWORDS;
   q->max_inflight = 1;
   q->flags = GG_CAP_COHERENT_NC | gg_hw_caps;
   q->gmem_size = 0x80000;
   q->hbb = 14; /* must equal the NC register programming [F6] */
   q->ubwc_mode = 4;
   q->chip_id = 0x07010000;
   q->uche_trap_base = 0x1fffffffff000ull;
   q->va_start = GG_VA_START;
   q->va_size = q->heap_bytes = GG_VA_SIZE;
}

/* Exact lengths, checked before anything takes effect: a late failure would lose the fence or the BO ID. */
static NTSTATUS get_buffers(WDFREQUEST req, ULONG code, size_t in_len, size_t out_len, void **in, void **out)
{
   size_t want;
   NTSTATUS s = in_len >= sizeof(struct gg_hdr) ? WdfRequestRetrieveInputBuffer(req, sizeof(struct gg_hdr), in, NULL) : GG_INVALID;

   if (!NT_SUCCESS(s))
      return s;
   switch (code) {
   case GG_IOC_QUERY:  want = sizeof(struct gg_query_out);  s = gg_check(*in, in_len, sizeof(struct gg_empty_in)); break;
   case GG_IOC_START:  want = sizeof(struct gg_start_out);  s = gg_check(*in, in_len, sizeof(struct gg_empty_in)); break;
   case GG_IOC_STATUS: want = sizeof(struct gg_status_out); s = gg_check(*in, in_len, sizeof(struct gg_empty_in)); break;
   case GG_IOC_ALLOC:  want = sizeof(struct gg_alloc_out);  s = gg_check_alloc(*in, in_len); break;
   case GG_IOC_MAP:    want = sizeof(struct gg_map_out);    s = gg_check_map(*in, in_len); break;
   case GG_IOC_FREE:   want = sizeof(struct gg_empty_in);   s = gg_check(*in, in_len, sizeof(struct gg_free_in)); break;
   case GG_IOC_SUBMIT: want = sizeof(struct gg_submit_out); s = gg_check_submit(*in, in_len); break;
   case GG_IOC_WAIT:   want = sizeof(struct gg_wait_out);   s = gg_check(*in, in_len, sizeof(struct gg_wait_in)); break;
#ifdef GG_RESET
   case GG_IOC_RESET:  want = sizeof(struct gg_reset_out);  s = gg_check(*in, in_len, sizeof(struct gg_reset_in)); break;
#endif
   default: return STATUS_INVALID_DEVICE_REQUEST;
   }
   if (s)
      return s;
   return out_len == want ? WdfRequestRetrieveOutputBuffer(req, want, out, NULL) : GG_INVALID;
}

/* METHOD_BUFFERED: out aliases the input, so results are built aside and copied last. */
static void finish(WDFREQUEST req, NTSTATUS s, void *out, struct gg_hdr *result, UINT32 size)
{
   if (s) {
      WdfRequestComplete(req, s);
      return;
   }
   result->size = size;
   result->version = GG_ABI_VERSION;
   RtlCopyMemory(out, result, size);
   WdfRequestCompleteWithInformation(req, STATUS_SUCCESS, size);
}

/* MAP is served here, the only place where the client is surely the current process [F4]. */
static EVT_WDF_IO_IN_CALLER_CONTEXT on_caller_context;
static VOID on_caller_context(WDFDEVICE dev, WDFREQUEST req)
{
   WDF_REQUEST_PARAMETERS p;
   struct gg_map_out r = {0};
   void *in, *out = NULL;

   WDF_REQUEST_PARAMETERS_INIT(&p);
   WdfRequestGetParameters(req, &p);
   if (p.Type == WdfRequestTypeDeviceControl && p.Parameters.DeviceIoControl.IoControlCode == GG_IOC_MAP) {
      NTSTATUS s = KeGetCurrentIrql() != PASSIVE_LEVEL ? STATUS_INVALID_DEVICE_REQUEST : get_buffers(req, GG_IOC_MAP, p.Parameters.DeviceIoControl.InputBufferLength,
                               p.Parameters.DeviceIoControl.OutputBufferLength, &in, &out);
      if (!s)
         s = do_map(file_ctx(WdfRequestGetFileObject(req)), in, &r);
      finish(req, s, out, &r.h, sizeof(r));
      return;
   }
   NTSTATUS s = WdfDeviceEnqueueRequest(dev, req);
   if (!NT_SUCCESS(s))
      WdfRequestComplete(req, s);
}

/* shortcut: no spin before queueing, so a short job costs one timer tick; add when M3 measures latency. */
static void do_wait(WDFREQUEST req, const struct file_ctx *f, const struct gg_wait_in *in)
{
   WDF_OBJECT_ATTRIBUTES attr;
   struct wait_ctx *w;
   UINT64 now = KeQueryInterruptTime(), ticks = in->timeout_ns / 100 + (in->timeout_ns % 100 != 0);

   WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, WAIT_CTX);
   NTSTATUS s = WdfObjectAllocateContext(req, &attr, (PVOID *)&w);
   if (!NT_SUCCESS(s)) {
      WdfRequestComplete(req, s);
      return;
   }
   w->fence = in->fence;
   w->deadline = in->timeout_ns == ~0ull ? ~0ull : now + ticks;

   UINT64 now_ms = lock();
   s = f->f.cleaned ? GG_CLOSED : gg_wait_check(&core, &f->f, in->fence, now_ms);
   if (s == GG_PENDING && !in->timeout_ns)
      s = STATUS_IO_TIMEOUT;
   UINT64 completed = core.completed;
   unlock();
   if (s == GG_PENDING) {
      s = WdfRequestForwardToIoQueue(req, wait_queue);
      if (NT_SUCCESS(s)) {
         /* Unconditional: the job may have ended since the check, and then arm() would not fire. */
         WdfWorkItemEnqueue(poll_item);
         return;
      }
   }
   complete_wait(req, s, completed);
}

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL on_ioctl;
static VOID on_ioctl(WDFQUEUE queue, WDFREQUEST req, size_t out_len, size_t in_len, ULONG code)
{
   union {
      struct gg_hdr h;
      struct gg_query_out query;
      struct gg_start_out start;
      struct gg_alloc_out alloc;
      struct gg_submit_out submit;
      struct gg_status_out status;
#ifdef GG_RESET
      struct gg_reset_out reset;
#endif
   } r = {0};
   struct file_ctx *f = file_ctx(WdfRequestGetFileObject(req));
   void *in, *out = NULL;
   UINT32 size = (UINT32)out_len;
   UINT64 now_ms;
   NTSTATUS s = get_buffers(req, code, in_len, out_len, &in, &out);

   UNREFERENCED_PARAMETER(queue);
   if (s) {
      finish(req, s, out, &r.h, size);
      return;
   }
   switch (code) {
   case GG_IOC_QUERY:
      do_query(&r.query);
      break;
   case GG_IOC_START:
      s = do_start(&r.start);
      break;
   case GG_IOC_STATUS:
      now_ms = lock();
      gg_status(&core, now_ms, &r.status);
      unlock();
      break;
   case GG_IOC_ALLOC:
      s = do_alloc(f, ((struct gg_alloc_in *)in)->bytes, &r.alloc);
      break;
   case GG_IOC_FREE:
      now_ms = lock();
      s = f->f.cleaned ? GG_CLOSED : gg_free(&core, &f->f, ((struct gg_free_in *)in)->bo, now_ms);
      unlock();
      break;
   case GG_IOC_SUBMIT: {
      const struct gg_submit_in *sub = in;
      now_ms = lock();
      s = f->f.cleaned ? GG_CLOSED : gg_submit(&core, &f->f, (const struct gg_ib *)(sub + 1), sub->count, now_ms, &r.submit.fence);
      arm(now_ms);
      unlock();
      break;
   }
   case GG_IOC_WAIT:
      do_wait(req, f, in);
      return;
#ifdef GG_RESET
   case GG_IOC_RESET:
      s = do_reset(f, in, &r.reset);
      break;
#endif
   default:
      s = STATUS_INVALID_DEVICE_REQUEST;
   }
   finish(req, s, out, &r.h, size);
}

/* ---- load ---- */

static NTSTATUS create_device(WDFDRIVER driver, WDFDEVICE *dev)
{
   DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
   DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\GarnetGpu");
   DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Global\\GarnetGpu");
   WDF_FILEOBJECT_CONFIG file;
   WDF_IO_QUEUE_CONFIG queue;
   WDF_WORKITEM_CONFIG item;
   WDF_OBJECT_ATTRIBUTES attr;
   PWDFDEVICE_INIT init = WdfControlDeviceInitAllocate(driver, &sddl);

   if (!init)
      return STATUS_INSUFFICIENT_RESOURCES;
   NTSTATUS s = WdfDeviceInitAssignName(init, &name);
   if (!NT_SUCCESS(s)) {
      WdfDeviceInitFree(init);
      return s;
   }
   WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
   WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
   WdfDeviceInitSetIoInCallerContextCallback(init, on_caller_context);
   WDF_FILEOBJECT_CONFIG_INIT(&file, on_create, on_close, on_cleanup);
   WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, FILE_CTX);
   WdfDeviceInitSetFileObjectConfig(init, &file, &attr);
   WDF_OBJECT_ATTRIBUTES_INIT(&attr);
   attr.ExecutionLevel = WdfExecutionLevelPassive;
   s = WdfDeviceCreate(&init, &attr, dev);
   if (!NT_SUCCESS(s)) {
      WdfDeviceInitFree(init);
      return s;
   }

   WDF_OBJECT_ATTRIBUTES_INIT(&attr);
   attr.ParentObject = *dev;
   s = WdfWaitLockCreate(&attr, &dev_lock);
   if (!NT_SUCCESS(s))
      return s;
   WDF_WORKITEM_CONFIG_INIT(&item, on_poll);
   item.AutomaticSerialization = FALSE;
   s = WdfWorkItemCreate(&item, &attr, &poll_item);
   if (!NT_SUCCESS(s))
      return s;
   WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
   s = WdfIoQueueCreate(*dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, &wait_queue);
   if (!NT_SUCCESS(s))
      return s;
   WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
   queue.EvtIoDeviceControl = on_ioctl;
   s = WdfIoQueueCreate(*dev, &queue, WDF_NO_OBJECT_ATTRIBUTES, NULL);
   if (!NT_SUCCESS(s))
      return s;
   return WdfDeviceCreateSymbolicLink(*dev, &link);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING path)
{
   DECLARE_CONST_UNICODE_STRING(power_name, L"\\Callback\\PowerState");
   OBJECT_ATTRIBUTES oa;
   PCALLBACK_OBJECT power = NULL;
   PVOID power_reg = NULL;
   WDF_DRIVER_CONFIG cfg;
   WDFDRIVER driver;
   WDFDEVICE dev = NULL;

   core.ops = &gg_hw_ops;
   WDF_DRIVER_CONFIG_INIT(&cfg, WDF_NO_EVENT_CALLBACK);
   cfg.DriverInitFlags = WdfDriverInitNonPnpDriver; /* no EvtDriverUnload: not stoppable */
   NTSTATUS s = WdfDriverCreate(object, path, WDF_NO_OBJECT_ATTRIBUTES, &cfg, &driver);
   if (!NT_SUCCESS(s))
      return s;
   s = create_device(driver, &dev);
   if (!NT_SUCCESS(s))
      goto fail;

   poll_timer = ExAllocateTimer(on_timer, NULL, EX_TIMER_HIGH_RESOLUTION);
   s = STATUS_INSUFFICIENT_RESOURCES;
   if (!poll_timer)
      goto fail;
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&power_name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
   s = ExCreateCallback(&power, &oa, FALSE, TRUE);
   if (!NT_SUCCESS(s))
      goto fail;
   power_reg = ExRegisterCallback(power, on_power, NULL);
   ObDereferenceObject(power);
   s = STATUS_INSUFFICIENT_RESOURCES;
   if (!power_reg)
      goto fail;
   /* Not the Ex variant: that one needs /integritycheck, and its extra data is unused. */
   s = PsSetCreateProcessNotifyRoutine(on_process, FALSE);
   if (!NT_SUCCESS(s))
      goto fail;
   WdfControlFinishInitializing(dev);
   return STATUS_SUCCESS;

fail: /* the device accepts no opens before WdfControlFinishInitializing */
   if (power_reg)
      ExUnregisterCallback(power_reg);
   if (poll_timer)
      ExDeleteTimer(poll_timer, TRUE, TRUE, NULL);
   if (dev)
      WdfObjectDelete(dev);
   return s;
}
