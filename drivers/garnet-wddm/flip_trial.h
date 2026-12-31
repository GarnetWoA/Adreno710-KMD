/* One arm per display start. Only the refresh thread touches the key or deadline. */
#define FT_HOME 0xb8000000u
#define FT_SLOT 0xb8ca0000u
#define FT_SRC (FL_VIG0+0x14)
#define FT_PITCH (FL_VIG0+0x24)
#define FT_CURRENT (FL_VIG0+0xa4)
#define FT_FLUSH (RF_CTL+0x18)
#define FT_FRAME (RF_INTF+0xac)
#define FT_LINE (RF_INTF+0xb0)
static HANDLE ft_key;
static uint64_t ft_due;
static int ft_showing; /* both panel locks */
static int ft_save(PCUNICODE_STRING name,ULONG value) {
   return NT_SUCCESS(ZwSetValueKey(ft_key,(PUNICODE_STRING)name,0,REG_DWORD,&value,sizeof(value))) && NT_SUCCESS(ZwFlushKey(ft_key));
}
static ULONG ft_get(PCUNICODE_STRING name) {
   ULONG buf[8],size;
   PKEY_VALUE_PARTIAL_INFORMATION info=(PKEY_VALUE_PARTIAL_INFORMATION)buf;
   if (!NT_SUCCESS(ZwQueryValueKey(ft_key,(PUNICODE_STRING)name,KeyValuePartialInformation,buf,sizeof(buf),&size)) ||
       info->Type!=REG_DWORD || info->DataLength!=sizeof(ULONG)) return 0;
   return *(ULONG *)info->Data;
}
static int ft_bands(void) {
   PHYSICAL_ADDRESS p={.QuadPart=FT_SLOT};
   ULONG *map=MmMapIoSpaceEx(p,4880*2712,PAGE_READWRITE|PAGE_WRITECOMBINE);
   if (!map) return 0;
   volatile ULONG *dst=map;
   for (unsigned y=0;y<2712;y++)
      for (unsigned x=0;x<1220;x++) *dst++=y<904 ? 0xffff00ff : y<1808 ? 0xff00ffff : 0xffffff00;
   __dsb(_ARM64_BARRIER_SY);
   MmUnmapIoSpace(map,4880*2712); /* reserved physical memory stays put */
   return 1;
}
static unsigned ft_read(unsigned a) { return rf_hw.gates() ? rf_hw.read(a) : UINT32_MAX; }
static int ft_at(unsigned target) {
   return ft_read(FT_FLUSH)==0 && ft_read(FT_CURRENT)==target && ft_read(FT_SRC)==target && ft_read(FT_PITCH)==4880;
}
static int ft_flip(unsigned from,unsigned to) {
   if (!rf_hw.write(FT_SRC,to) || !rf_hw.write(FT_PITCH,4880)) return 0;
   unsigned src=ft_read(FT_SRC), pitch=ft_read(FT_PITCH);
   fl_note(FT_SRC,src,to); fl_note(FT_PITCH,pitch,4880);
   if ((src!=to && src!=from) || pitch!=4880 || ft_read(FT_FLUSH)!=0) return 0;
   unsigned first=ft_read(FT_FRAME), line=ft_read(FT_LINE);
   if (first==UINT32_MAX || line>=2752) return 0;
   note(L_DISPLAY,34,first,(uint64_t)line<<32|from);
   uint64_t start=rf_hw.us();
   if (!rf_hw.write(FT_FLUSH,1)) return 0;
   for (;;) {
      int expired=rf_hw.us()-start>=25000;
      unsigned frame=ft_read(FT_FRAME);
      if (frame==UINT32_MAX) return 0;
      if (frame!=first && ft_at(to)) {
         line=ft_read(FT_LINE);
         note(L_DISPLAY,34,frame,(uint64_t)line<<32|to);
         return line<2752;
      }
      if (expired) return 0;
      rf_hw.delay(100);
   }
}
/* An unconfirmed outward latch cannot establish CURRENT. Never overwrite a pending flush. */
static void ft_rescue(void) {
   uint64_t start=rf_hw.us();
   for (;;) {
      unsigned pending=ft_read(FT_FLUSH);
      if (!pending) {
         ft_flip(FT_SLOT,FT_HOME);
         return;
      }
      if (pending!=1 || rf_hw.us()-start>=25000) return;
      rf_hw.delay(100);
   }
}
static void ft_check_home(void) {
   if (!ft_at(FT_HOME)) {
      ft_lost=1;
      rf_panel.dead=rf_panel.disabled=1; /* software ticks and home copies; skip rate restore on stop */
      ft_request=rf_publish();
      note(L_DISPLAY,21,1,rf_panel.mode);
   }
}
/* Commit, power, watchdog and stop can cut the hold short. No registry I/O here. */
static int ft_return(void) {
   if (!ft_showing) return 0;
   ft_showing=0;
   int ok=ft_at(FT_SLOT) && ft_flip(FT_SLOT,FT_HOME);
   ft_check_home();
   return ok && !ft_lost;
}
static void ft_result(unsigned phase,int ok) {
   DECLARE_CONST_UNICODE_STRING(state,L"FlipState");
   unsigned code=ft_lost ? 2 : ok ? 99 : 1;
   if (!ft_save(&state,phase*100+code)) code=3;
   note(L_DISPLAY,33,phase,code);
   ZwClose(ft_key);
   save_journal();
}
static void ft_begin(void) {
   DECLARE_CONST_UNICODE_STRING(path,L"\\Registry\\Machine\\SOFTWARE\\GarnetWddm");
   DECLARE_CONST_UNICODE_STRING(arm,L"FlipArm");
   DECLARE_CONST_UNICODE_STRING(state,L"FlipState");
   OBJECT_ATTRIBUTES oa;
   InitializeObjectAttributes(&oa,(PUNICODE_STRING)&path,OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,NULL,NULL);
   if (!NT_SUCCESS(ZwOpenKey(&ft_key,KEY_QUERY_VALUE|KEY_SET_VALUE,&oa))) return;
   unsigned phase=ft_get(&arm);
   if (phase!=3 && phase!=4) { ZwClose(ft_key); return; }
   if (!ft_save(&arm,0) || (phase==4 && ft_get(&state)!=399) || !ft_save(&state,phase*100)) {
      note(L_DISPLAY,33,phase,4); ZwClose(ft_key); return;
   }
   note(L_DISPLAY,33,phase,0);
   int ok=0;
   rf_lock();
   if (D.dp.running && !rf_off && fl_committed && !rf_panel.disabled && rf_panel.mode==2 &&
       D.fb.pitch==4880 && D.post.PhysicAddress.QuadPart==FT_HOME && ft_read(RF_INTF+12)==2752*557 &&
       !fl_probe_ctl(&rf_hw,fl_note) && !fl_probe_pipe(&rf_hw,fl_note)) {
      if ((phase==3 || ft_bands()) && ft_at(FT_HOME)) {
         ok=ft_flip(FT_HOME,phase==3 ? FT_HOME : FT_SLOT);
         if (!ok && phase==4) ft_rescue();
      }
      if (ok && phase==4) {
         ft_showing=1;
         ft_due=rf_hw.us()+2000000;
      } else ft_check_home();
   }
   rf_unlock();
   if (!ft_due) ft_result(phase,ok);
}
static void ft_end(int elapsed) {
   rf_lock();
   int ok=ft_return();
   rf_unlock();
   ft_due=0;
   ft_result(4,elapsed && ok);
}
