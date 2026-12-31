/* The interrupt line of vsync_irq.h for test_full.c: registers behind its own mappings, dxgkrnl's locking, the DPC and the two-object wait.
 * Fails on a register while the clocks are off, on anything but its own registers from the ISR, on a write that is not ours. */
static unsigned irq_line=115, irq_always=1; /* what the image gives; swap_boot() starts without a limit */
static unsigned irq_mapped, irq_map_fails, irq_gate_bad, irq_reads, irq_writes, irq_arms, irq_entries, irq_claimed;
static unsigned irq_held, irq_sticky, irq_mask_fails, irq_enable_fails, irq_stuck, irq_cost, irq_bugged, irq_queued, irq_set, irq_woke, irq_deaf; /* irq_stuck 1: asserted for ever, 2: until our source is off */
static unsigned irq_late, irq_at, irq_unsync, irq_worst, irq_measure, irq_measured, irq_pulse; /* timer late by us; a VSync at the n-th register access from now; dxgkrnl refuses: 1 arm, 2 renew */
static ULONG irq_want, irq_type=REG_DWORD;
static NTSTATUS irq_key;
static uint64_t irq_begin, irq_bug_at;
static UCHAR irq_room[ARRAYSIZE(vi_pages)][4096];
static ULONGLONG irq_clock(void) { return clock_us*10; }
/* A second processor: it stops in the ISR, before its first display register, and goes on at irq_resume. */
static __declspec(align(16)) UCHAR irq_stack[32768];
static void *irq_cpu[2];
static unsigned irq_pause, irq_left;
static uint64_t irq_resume;
__attribute__((naked)) static void irq_swap(void **from, void *to)
{
   __asm__("push %rbx\n push %rbp\n push %rdi\n push %rsi\n push %r12\n push %r13\n push %r14\n push %r15\n sub $168,%rsp\n"
           "movups %xmm6,(%rsp)\n movups %xmm7,16(%rsp)\n movups %xmm8,32(%rsp)\n movups %xmm9,48(%rsp)\n movups %xmm10,64(%rsp)\n"
           "movups %xmm11,80(%rsp)\n movups %xmm12,96(%rsp)\n movups %xmm13,112(%rsp)\n movups %xmm14,128(%rsp)\n movups %xmm15,144(%rsp)\n"
           "mov %rsp,(%rcx)\n mov %rdx,%rsp\n"
           "movups (%rsp),%xmm6\n movups 16(%rsp),%xmm7\n movups 32(%rsp),%xmm8\n movups 48(%rsp),%xmm9\n movups 64(%rsp),%xmm10\n"
           "movups 80(%rsp),%xmm11\n movups 96(%rsp),%xmm12\n movups 112(%rsp),%xmm13\n movups 128(%rsp),%xmm14\n movups 144(%rsp),%xmm15\n"
           "add $168,%rsp\n pop %r15\n pop %r14\n pop %r13\n pop %r12\n pop %rsi\n pop %rdi\n pop %rbp\n pop %rbx\n ret");
}
static void irq_other(void)
{
   irq_in=1; irq_entries++;
   irq_claimed+=InterruptRoutine(&A,0);
   irq_in=0; irq_left=1; irq_deaf=0;
   irq_swap(&irq_cpu[1],irq_cpu[0]);
}
static void irq_start(void) /* returns when that ISR is between its gate check and its register access */
{
   void **top=(void **)(irq_stack+sizeof(irq_stack)-64);
   *top=(void *)irq_other; /* rsp is 8 past a multiple of 16 at its first instruction, as after a call */
   irq_cpu[1]=(UCHAR *)top-168-8*8;
   irq_pause=1; irq_left=0; irq_deaf=1; /* the interrupt object lets no second one in */
   irq_swap(&irq_cpu[0],irq_cpu[1]);
}
static void *irq_map(PHYSICAL_ADDRESS pa, ULONG flags)
{
   FAKE_CHECK(!irq_in && !irq_held);
   for (unsigned j=0;j<ARRAYSIZE(vi_pages);j++) if (vi_pages[j]==(unsigned)pa.QuadPart) {
      FAKE_CHECK(flags==(ULONG)(PAGE_NOCACHE | (vi_pages[j]==VP_MDP ? PAGE_READWRITE : PAGE_READONLY)));
      if (irq_map_fails==j+1) return NULL;
      irq_mapped|=1u<<j;
      return irq_room[j];
   }
   FAKE_CHECK(0);
   return NULL;
}
static int irq_unmap(void *p)
{
   for (unsigned j=0;j<ARRAYSIZE(vi_pages);j++) if (p==irq_room[j]) { FAKE_CHECK(irq_mapped>>j&1); irq_mapped&=~(1u<<j); return 1; }
   return 0;
}
static unsigned irq_address(volatile ULONG *p)
{
   unsigned at=(unsigned)((volatile UCHAR *)p-irq_room[0]);
   FAKE_CHECK(at<sizeof(irq_room) && (irq_mapped>>at/4096&1));
   if (at>=sizeof(irq_room)) return 0x137000;
   if (irq_at && !irq_in && !--irq_at) { IRQ_STATUS|=VP_BIT; irq_deliver(); }
   return vi_pages[at/4096]+(at&4095);
}
static ULONG irq_read(volatile ULONG *p)
{
   unsigned a=irq_address(p);
   if (irq_in && irq_pause && a==VP_EN) { irq_pause=irq_in=0; irq_swap(&irq_cpu[1],irq_cpu[0]); irq_in=1; }
   irq_reads++;
   if ((a&~4095u)==0x137000 || (a&~4095u)==0xaf09000 || (a&~4095u)==0xaf08000) {
      ULONG on=a==0xaf09000 ? 0x80000000u : a==0x13700c ? 0x80000111u : 1u;
      return off || a==irq_gate_bad ? on^(a==0xaf09000 ? 0x80000000u : 1u) : on;
   }
   FAKE_CHECK(!off);
   if (a==VP_PARENT) return *reg(a) | !!(IRQ_EN&IRQ_STATUS);
   return a==RF_INTF+0xac ? frame : a==RF_INTF+0xb0 ? elapsed*33024ull/100000 : *reg(a);
}
static void irq_write(volatile ULONG *p, ULONG v)
{
   unsigned a=irq_address(p);
   FAKE_CHECK(!off && (a==VP_EN || a==VP_CLEAR) && (v==VP_BIT || (a==VP_EN && !v)));
   irq_writes++;
   if (a==VP_EN) {
      if (v) { FAKE_CHECK(irq_held && rf_busy && vi.live && vi.on); irq_arms++; if (!irq_enable_fails) IRQ_EN=v; }
      else if (!irq_mask_fails) IRQ_EN=0;
   } else {
      FAKE_CHECK(irq_in || !IRQ_EN || irq_mask_fails); /* the thread masks before it clears */
      if (!irq_sticky) IRQ_STATUS&=~v;
   }
}
static void irq_deliver(void)
{
   if (irq_resume && clock_us>=irq_resume) { irq_resume=0; irq_swap(&irq_cpu[0],irq_cpu[1]); }
   if (irq_in || irq_held || irq_deaf) return;
   for (unsigned n=0;irq_pulse || irq_stuck || (!off && (IRQ_EN&IRQ_STATUS));n++) {
      unsigned reads=irq_reads, idle=!vi.live;
      if (n) { clock_us+=irq_cost ? irq_cost : 1; if ((elapsed+=irq_cost ? irq_cost : 1)>=period) { elapsed-=period; frame++; if (!irq_silent) IRQ_STATUS|=VP_BIT; } }
      if (irq_pulse) irq_pulse--;
      irq_entries++;
      irq_in=1;
      BOOLEAN ours=InterruptRoutine(&A,0);
      irq_in=0;
      irq_claimed+=ours;
      if (idle) FAKE_CHECK(!ours && irq_reads==reads); /* not armed: no register at all */
      if (irq_stuck==2 && !IRQ_EN) irq_stuck=0;
      if (irq_bugged) break;
      if (n>(fake_bad ? 9u : 1000000u)) { FAKE_CHECK(0); break; }
   }
   if (irq_queued) { irq_queued=0; vi_dpc(&vi.dpc,NULL,NULL,NULL); }
}
static BOOLEAN irq_queue(void) { FAKE_CHECK(irq_in && vi.stage==VI_ALWAYS /* else nobody reads the event */); irq_queued=1; return TRUE; }
static LONG irq_event(PRKEVENT e, int set) { FAKE_CHECK(!irq_in); if (e==&vi.event) irq_set=set; return 0; }
static void irq_bug(ULONG code, ULONG_PTR reason, ULONG_PTR count, ULONG_PTR run, ULONG_PTR last)
{
   UNREFERENCED_PARAMETER(reason); UNREFERENCED_PARAMETER(count); UNREFERENCED_PARAMETER(last);
   FAKE_CHECK(irq_in && code==VI_STUCK && run>1000);
   irq_bugged++; irq_bug_at=clock_us; irq_stuck=IRQ_EN=0;
}
static NTSTATUS irq_sync(PKSYNCHRONIZE_ROUTINE f, PVOID c, PBOOLEAN r)
{
   FAKE_CHECK(!irq_in && !irq_held);
   if ((irq_unsync==1 && f==vi_arm) || (irq_unsync==2 && f==vi_renew)) return STATUS_UNSUCCESSFUL;
   irq_held=1;
   *r=f(c);
   irq_held=0;
   irq_deliver();
   return STATUS_SUCCESS;
}
static void irq_told(void) /* how long after the start of the frame Windows hears of it; before the wrap is on time */
{
   FAKE_CHECK(!irq_in);
   if (!irq_measure || elapsed*33024ull/100000>=2728) return;
   irq_measured++;
   if (elapsed>irq_worst) irq_worst=elapsed;
}
/* ExSetTimer: the time passes here. Before a wait for two objects it stops at the event. */
static void irq_sleep(unsigned left)
{
   left+=irq_late;
   irq_woke=0;
   if (vi.due==MAXLONG64) { fake_delay(left); return; }
   while (left && !irq_set) {
      unsigned step=!stuck && clock_us>=stall_until && elapsed<period && left>period-elapsed ? period-elapsed : left;
      fake_delay(step);
      left-=step;
   }
   irq_woke=irq_set;
   irq_set=0;
}
static NTSTATUS irq_wait(PVOID *o) { FAKE_CHECK(o[1]==&vi.event && !panel_locked && !rf_busy); return irq_woke ? STATUS_WAIT_1 : STATUS_WAIT_0; }
static NTSTATUS irq_switch(PCWSTR path, PRTL_QUERY_REGISTRY_TABLE q)
{
   unsigned n=0;
   while (path[n]) n++;
   if (irq_key) return irq_key;
   if (path[n-1]!='q' || path[n-4]!='\\') return STATUS_OBJECT_NAME_NOT_FOUND;
   if (!(q->Flags & RTL_QUERY_REGISTRY_TYPECHECK) || q->DefaultType>>RTL_QUERY_REGISTRY_TYPECHECK_SHIFT!=irq_type) return STATUS_OBJECT_TYPE_MISMATCH;
   *(ULONG *)q->EntryContext=irq_want;
   return STATUS_SUCCESS;
}
static NTSTATUS irq_property(PDEVICE_OBJECT pdo, DEVICE_REGISTRY_PROPERTY what, ULONG n, PVOID to, PULONG got)
{
   struct { CM_RESOURCE_LIST l; CM_PARTIAL_RESOURCE_DESCRIPTOR more; } r={.l={.Count=1}};
   UNREFERENCED_PARAMETER(pdo);
   if (what!=DevicePropertyBootConfiguration || n<sizeof(r) || !irq_line) return STATUS_OBJECT_NAME_NOT_FOUND;
   CM_PARTIAL_RESOURCE_LIST *p=&r.l.List[0].PartialResourceList;
   p->Count=2;
   p->PartialDescriptors[0].Type=CmResourceTypeMemory;
   p->PartialDescriptors[0].u.Memory.Length=115;
   (&p->PartialDescriptors[0])[1].Type=CmResourceTypeInterrupt;
   (&p->PartialDescriptors[0])[1].u.Interrupt.Vector=irq_line;
   memcpy(to,&r,sizeof(r));
   *got=sizeof(r);
   return STATUS_SUCCESS;
}
static int irq_fresh(ULONG want) /* a driver start; after boot(), which resets the registers */
{
   if (irq_mapped) vi_remove();
   memset(&vi,0,sizeof(vi));
   irq_reads=irq_writes=irq_arms=irq_entries=irq_claimed=irq_bugged=irq_queued=irq_set=irq_worst=irq_measure=irq_measured=0;
   if (vi_add(NULL)) return 0;
   vi.want=vi.asked=want;
   return 1;
}
