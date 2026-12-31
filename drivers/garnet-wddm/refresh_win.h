/* Private opt-in only. All calls at PASSIVE. */
#ifndef GW_PA_PROBED
#error Qualify the exact PA handoff, DCS restore word and clock ownership before building GW_REFRESH
#endif
static const unsigned rf_pages[] = {0x137000,0xaf09000,0xaf08000,RF_DSI,RF_INTF,RF_CTL
#if defined(GW_FLIP_PROBE) || defined(GW_FLIP_SWAP)
   ,FL_VIG0
#endif
};
static PUCHAR rf_maps[ARRAYSIZE(rf_pages)];
static volatile ULONG *rf_ptr(unsigned a) {
   for (unsigned j=0;j<ARRAYSIZE(rf_pages);j++) {
      if ((a&~4095u)!=rf_pages[j]) continue;
      if (!rf_maps[j]) {
         PHYSICAL_ADDRESS p={.QuadPart=rf_pages[j]};
         int readonly=j<3 || j>5;
#if defined(GW_FLIP_TRIAL) || defined(GW_FLIP_SWAP)
         if (a>=FL_VIG0 && a<FL_VIG0+4096) readonly=0;
#endif
         rf_maps[j]=MmMapIoSpaceEx(p,4096,PAGE_NOCACHE | (readonly ? PAGE_READONLY : PAGE_READWRITE));
      }
      if (rf_maps[j]) return (volatile ULONG *)(rf_maps[j]+(a&4095));
      break;
   }
   return NULL;
}
static void rf_unmap(void) {
   for (unsigned j=0;j<ARRAYSIZE(rf_pages);j++) {
      if (rf_maps[j]) MmUnmapIoSpace(rf_maps[j],4096);
      rf_maps[j]=NULL;
   }
}
static unsigned rf_read(unsigned a) {
   volatile ULONG *p=rf_ptr(a);
   return p ? READ_REGISTER_ULONG(p) : UINT32_MAX;
}
static int rf_gates(void) {
   static const unsigned a[]={0x137004,0xaf09000,0xaf08094,0xaf08008,0xaf08024,0xaf08028,0xaf08004,0xaf0802c};
   for (unsigned j=0;j<ARRAYSIZE(a);j++) {
      unsigned v=rf_read(a[j]);
      if ((v&0x80000001u)!=(j==1 ? 0x80000000u : 1u) || v!=rf_read(a[j])) return 0;
   }
   return 1;
}
static int rf_write(unsigned a,unsigned v) {
#ifdef GW_FLIP_TRIAL
   if (ft_lost) return 0;
   if (a==FL_VIG0+20 || a==FL_VIG0+36) {
      if (!rf_gates()) return 0;
   } else
#endif
#ifdef GW_FLIP_SWAP
   if (a==RF_CTL+0x18) __dsb(_ARM64_BARRIER_SY); /* pixels and address are out before the flush */
   if (a==FL_VIG0+0x14 || a==FL_VIG0+0x24) { if (!rf_gates()) return 0; } else
#endif
   if (!rf_gates() || a<RF_CTL || a>=RF_DSI+4096) return 0;
   volatile ULONG *p=rf_ptr(a);
   if (!p) return 0;
   WRITE_REGISTER_ULONG(p,v);
   return 1;
}
static uint64_t rf_now(void) { ULONG64 stamp; return KeQueryInterruptTimePrecise(&stamp)/10; }
static void rf_delay(unsigned us) {
   /* The polls need 100 us: a sleep can last a whole clock tick, longer than a frame. */
   if (us<=100) {
      for (; us>50; us-=50) KeStallExecutionProcessor(50);
      KeStallExecutionProcessor(us);
   } else {
      LARGE_INTEGER wait={.QuadPart=-10ll*us};
      KeDelayExecutionThread(KernelMode,FALSE,&wait);
   }
}
static const struct rf_io rf_hw={rf_gates,rf_read,rf_write,rf_now,rf_delay};

/* Single build selector. No mode or watchdog write in counter-only builds. */
#ifndef GW_RF_CASE
#define GW_RF_CASE 2
#endif
#if GW_RF_CASE != 0 && GW_RF_CASE != 1 && GW_RF_CASE != 2 && GW_RF_CASE != 3 && GW_RF_CASE != 4 && GW_RF_CASE != 590 && GW_RF_CASE != 5120 && GW_RF_CASE != 6 && GW_RF_CASE != 790 && GW_RF_CASE != 7120
#error Unknown phone test
#endif
#define rf_case GW_RF_CASE

/* refresh_agent.ps1 (interactive session) owns the event and reapplies 60 Hz. No synthetic unplug of an internal panel. */
static NTSTATUS rf_notify(void) {
   DECLARE_CONST_UNICODE_STRING(name,L"\\BaseNamedObjects\\GarnetRefresh60");
   OBJECT_ATTRIBUTES oa;
   HANDLE h;
   PKEVENT event;
   InitializeObjectAttributes(&oa,(PUNICODE_STRING)&name,OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,NULL,NULL);
   NTSTATUS s=ZwOpenEvent(&h,EVENT_MODIFY_STATE,&oa);
   if (NT_SUCCESS(s)) {
      s=ObReferenceObjectByHandle(h,EVENT_MODIFY_STATE,*ExEventObjectType,KernelMode,(PVOID *)&event,NULL);
      if (NT_SUCCESS(s)) {
         KeSetEvent(event,IO_NO_INCREMENT,FALSE);
         ObDereferenceObject(event);
      }
      ZwClose(h);
   }
   return s;
}
