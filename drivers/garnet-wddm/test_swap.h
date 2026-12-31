/* flip_swap.h in the whole display half (test_full.c, GW_FLIP_SWAP): three real buffers, the pipe of refresh_fake.h, and a program that flips again
 * as soon as Windows hears of its last picture. Picture n is made of pixels n and has PresentId n. */
#define PIX (4880*2712)
static uint32_t home_px[PIX/4];
static struct { HANDLE h; UINT at, pfn, pitch, w, h_; uint32_t *px; } prim[4]; /* two native ones, one of 1080x2400, a third native one */
static unsigned picture, playing, small_on, in_shown, colours, scales, gpu_fails, gap;
static uint32_t *buffer_at(unsigned a) { return a==FP_BASE ? home_px : a==0xb8ca0000 ? (uint32_t *)tail_px[0] : a==0xb99e0000 ? (uint32_t *)tail_px[1] :
#ifdef GW_RAM_SCAN
   a==0x90010000 ? (uint32_t *)(ram_px+0xf000) :
#endif
#ifdef GW_REDIRECT
   a==0x90010000 || a==0x91010000 || a==0x92010000 ? (uint32_t *)(rd_px[(a>>24)-0x90]+0xf000) :
#endif
   NULL; }
static unsigned last_px(const uint32_t *b) /* the last pixel: the pitch depends on the buffer */
{
#ifdef GW_REDIRECT
   if ((const UCHAR *)b>=rd_px[0] && (const UCHAR *)b<rd_px[0]+sizeof(rd_px)) return 2711*1280+1219;
#endif
   UNREFERENCED_PARAMETER(b);
   return PIX/4-1;
}
static unsigned used(void) { return *reg(FL_VIG0+0xa4); }
#ifdef GW_REDIRECT
static void half_drawn(void) { FAKE_CHECK(!buffer_at(used()) || buffer_at(used())[0]!=0xdeadbeef || fs.lost); }
#endif
static int holds(const uint32_t *b, unsigned n) { return b && b[0]==n && b[last_px(b)]==n; }
static unsigned submit_us, copy_us=3500, last_id, first_edge, last_edge;
static unsigned inject_hold, missed, retry_only, retried, cadence;
static uint64_t submit_at;
static DXGKARG_SETVIDPNSOURCEADDRESS queued;
static unsigned ring3, gpu_us, slow_n, slow_first; /* slow GPU: each picture takes gpu_us, one after the other; Windows flips at once */
static struct { uint32_t *p; unsigned n; uint64_t at; } slow_job[8];
static unsigned slot(unsigned n) { return ring3 ? n%3==2 ? 3 : n%3 : n&1; }
static void submit_due(void)
{
#ifdef GW_REDIRECT
   while (slow_n && clock_us>=slow_job[slow_first%8].at) {
      uint32_t *p=slow_job[slow_first%8].p;
      p[0]=p[last_px(p)]=slow_job[slow_first%8].n;
      slow_first++;
      A.ex.head++;
      slow_n--;
   }
#endif
   if (submit_at && clock_us>=submit_at) {
      submit_at=0;
      primary_flip(&queued,picture);
   }
}
static void next_picture(void)
{
   unsigned i=small_on ? 2 : slot(++picture);
   if (small_on) picture++;
   uint32_t *p=prim[i].px;
   p[0]=p[((prim[i].h_-1)*prim[i].pitch)/4+prim[i].w-1]=picture;
#ifdef GW_REDIRECT
   if (gpu_us && fs_directs) {
      p[0]=p[last_px(p)]=0xdeadbeef; /* half drawn */
      if (slow_n>=8) { FAKE_CHECK(0); slow_n=7; slow_first++; A.ex.head++; }
      FAKE_CHECK(slow_n<8 && (p!=buffer_at(used()) || (fs.lost && !fs_homed)));
      uint64_t from=slow_n ? slow_job[(slow_first+slow_n-1)%8].at : 0;
      if (from<clock_us+submit_us) from=clock_us+submit_us;
      unsigned at=(slow_first+slow_n++)%8;
      slow_job[at].p=p; slow_job[at].n=picture; slow_job[at].at=from+gpu_us;
      A.mmu.processes[1].slot=1; A.mmu.processes[1].screen_flags=1;
      A.ex.fifo[A.ex.tail++%EX_FIFO]=(struct ex_entry){.kind=EX_RUN,.slot=1};
   }
#endif
   DXGKARG_SETVIDPNSOURCEADDRESS f={.PrimarySegment=1,.PrimaryAddress.QuadPart=(LONGLONG)prim[i].at*PAGE_SIZE,.hAllocation=prim[i].h};
   if (submit_us) { queued=f; submit_at=clock_us+submit_us; }
   else primary_flip(&f,picture);
}
static void soon(void (*f)(void), unsigned us);
static void release_hold(void) { dp_hold(&D.dp,0); }
#ifdef GW_REDIRECT
#define SWAP_DIRECTS fs_directs /* such a flip is told when shown */
#else
#define SWAP_DIRECTS 0
#endif
static void swap_told(void) /* from the VSync interrupt */
{
   if (!playing || !info.PresentId) return;
   /* Lost pipe too: the picture told is the one on the screen, also if the flush goes through now. */
   unsigned n=D.dp.black ? 0 : (unsigned)info.PresentId; /* black: the panel is off */
   FAKE_CHECK(!last_id || info.PresentId==last_id || info.PresentId==last_id+1);
#ifdef GW_FLIP_PIPELINE
   if (retry_only==2) {
      FAKE_CHECK(n==missed && holds(buffer_at(used()),missed-1));
   } else if (n && fs_state==FS_ON && !fs.lost && panel_locked && !D.dp.held && D.dp.visible && D.dp.active && last_id && n!=last_id && (!(fs_direct_on || SWAP_DIRECTS) || *reg(RF_CTL+0x18) || !holds(buffer_at(used()),n))) {
      FAKE_CHECK(fs_index(used())<3 || ring3); /* early: the next picture is not drawn into the one on the screen */
      FAKE_CHECK(!*reg(RF_CTL+0x18) && (holds(buffer_at(used()),last_id) || (last_id==missed && !retried && holds(buffer_at(used()),missed-1)) ||
         (gpu_us && fs_index(used())<3 && (holds(buffer_at(used()),last_id-1) || holds(buffer_at(used()),0))))); /* one left out by a trip home or a black screen, where nobody draws */
      if (inject_hold) {
         inject_hold=0; missed=n;
         dp_hold(&D.dp,1);
         soon(release_hold,1);
      }
   }
   else
#endif
#ifdef GW_REDIRECT
      /* told before, still being drawn; or that one was sent home, and the next tick after the event shows it */
      if (fs_claim || (gpu_us && fs_homed && !holds(home_px,n))) FAKE_CHECK(!*reg(RF_CTL+0x18) && holds(buffer_at(used()),n-1));
      else
#endif
      if (!fs_direct_on || !fs.lost || fs_homed) /* a pipe that hangs on a picture of the program shows what is drawn there */
      FAKE_CHECK(holds(buffer_at(used()),n) && (!*reg(RF_CTL+0x18) || (fs.lost && holds(buffer_at(*reg(FL_VIG0+0x14)),n))));
   if (info.PresentId==picture && (info.PresentId!=last_id || retry_only==2)) {
      if (retry_only==1 && missed) retry_only=2;
      else { retry_only=0; next_picture(); }
   }
   last_id=(unsigned)info.PresentId;
}
static void ev_clocks_back(void);
static void soon(void (*f)(void), unsigned us) { event=f; event_us=clock_us+us; }
static int swap_copy(const struct dp_fb *fb, uint64_t pa, const uint64_t *pfn, uint32_t pitch, int colour, int scale)
{
   uint32_t *to=buffer_at((unsigned)pa);
   unsigned i=scale ? 2 : ring3 && pfn[0]==prim[3].pfn ? 3 : pfn[0]==prim[1].pfn;
   const uint32_t *from=prim[i].px;
   FAKE_CHECK(!fs_direct_on || !SWAP_DIRECTS || fs_state!=FS_ON || fs.lost); /* no copy after the first one */
   FAKE_CHECK(rf_busy && to && (uint32_t *)fb->map==to && fb->pitch==4880 && pfn[0]==prim[i].pfn && pitch==prim[i].pitch);
   FAKE_CHECK(!*reg(RF_CTL+0x18) || fs.lost); /* nothing is copied while a flip is on its way */
   while (slow_n) { fake_delay(50); submit_due(); } /* the copy is a job behind them */
   unsigned source=from[0];
   if (fs_state==FS_ON && !fs_count) { first_edge=rf_panel.edge; in_shown=0; }
   if (cadence && fs_count) {
      /* First latch still delivers the ordinary completion. */
      FAKE_CHECK(rf_panel.edge-last_edge==(fs_count==1 && submit_us ? 2 : cadence) && pa!=used());
      FAKE_CHECK(source==D.request.present);
   }
   last_edge=rf_panel.edge;
   if (submit_at && submit_at>clock_us && submit_at<clock_us+copy_us) {
      unsigned wait=(unsigned)(submit_at-clock_us);
      fake_delay(wait); submit_due(); fake_delay(copy_us-wait);
   } else fake_delay(copy_us);
   FAKE_CHECK(source==from[0] && source==from[((prim[i].h_-1)*pitch)/4+prim[i].w-1]);
   now=clock_us*10;
   in_shown+=pa==used();
   colours+=colour; scales+=scale;
   if (gap==1) { gap=2; off=1; soon(ev_clocks_back,0); }
   if (gpu_fails) { to[0]=0xbad; return 0; }
   to[0]=from[0];
   to[PIX/4-1]=from[((prim[i].h_-1)*pitch)/4+prim[i].w-1];
   return 1;
}
static int own_px;
static int swap_primary(unsigned i, UINT w, UINT h, UINT at)
{
   static struct { MDL m; PFN_NUMBER pfn[3400]; } mdl;
   struct gw_surface s;
   DXGK_ALLOCATIONINFO o;
   CHECK(gs_describe(&s,w,h,87,1));
   if (!own_px) s.flags=GW_PRIMARY;
   CHECK(!create(&s,sizeof(s),&o));
   prim[i].h=o.hAllocation; prim[i].at=at; prim[i].pfn=at+7; prim[i].pitch=s.pitch; prim[i].w=w; prim[i].h_=h;
   DXGKARG_BUILDPAGINGBUFFER b={.Operation=DXGK_OPERATION_MAP_APERTURE_SEGMENT};
   b.MapApertureSegment.hAllocation=o.hAllocation;
   b.MapApertureSegment.OffsetInPages=at;
   b.MapApertureSegment.NumberOfPages=(s.pitch*h+4095)/4096;
   b.MapApertureSegment.pMdl=&mdl.m;
   for (unsigned j=0;j<3400;j++) mdl.pfn[j]=at+7+j;
   prim[i].px=(uint32_t *)(phys+prim[i].pfn*PAGE_SIZE);
#ifdef GW_REDIRECT
   const struct allocation *al=o.hAllocation;
   CHECK(!own_px==!al->pa);
   if (al->pa) { prim[i].pfn=(UINT)(al->pa/PAGE_SIZE); prim[i].px=buffer_at((unsigned)al->pa); }
#endif
   return BuildPagingBuffer(&A,&b) ? __LINE__ : 0;
}
static int lines(unsigned a, uint64_t b) /* DISPLAY a b in the log; b ~0: any */
{
   int n=0;
   for (LONG j=0;j<journal_next;j++) n+=journal.e[j].what==L_DISPLAY && journal.e[j].a==a && (b==~0ull || journal.e[j].b==b);
   return n;
}
static int swap_boot(unsigned mode)
{
   journal_next=0; journal.n=0; flushed=0;
   last_id=inject_hold=missed=retry_only=retried=cadence=0; submit_at=0;
   pipe_free=0;
   gap=small_on=in_shown=colours=scales=gpu_fails=pipe_stuck=pipe_ignore=pipe_late=contend=0;
   D.fb=(struct dp_fb){(uint8_t *)home_px,1220,2712,4880};
   boot();
#ifdef GW_VSYNC_IRQ
   CHECK(irq_fresh(irq_always ? VI_ALWAYS : 0));
#endif
   *reg(RF_CTL)=0x01000005; *reg(RF_CTL+0x14)=0xf0000000; *reg(RF_CTL+0xe8)=1; *reg(RF_CTL+0xfc)=0x10000;
   for (unsigned j=0;j<sizeof(fl_pipe)/sizeof(fl_pipe[0]);j++) *reg(fl_pipe[j].at)=fl_pipe[j].want;
   fs_init();
   CHECK(buffer_at(fs_at[0]) && buffer_at(fs_at[1]));
   D.disabled=0; D.dp.interrupts=1; D.dp.visible=1; D.dp.done=D.dp.wanted;
   info.PresentId=D.dp.present=0;
   CHECK(!commit(mode));
   playing=1;
   next_picture();
   return 0;
}
/* The event comes from the timer: between two ticks, as from another thread. */
static void event_at(unsigned ms, void (*f)(void)) { event=f; event_us=clock_us+ms*1000ull; }
static unsigned mark, mark_writes, mark_count, late_by;
static int on_home(void) { return used()==FP_BASE && !*reg(RF_CTL+0x18) && *reg(FL_VIG0+0x14)==FP_BASE && *reg(FL_VIG0+0x24)==4880; }
static void ev_mark(void) { FAKE_CHECK(fs_state==FS_ON && fs_count); mark=picture; mark_writes=pipe_writes; mark_count=fs_count; in_shown=0; }
/* Whatever flip is on its way, the event finds the pipe back at home with the picture that was newest. */
static void went_home(void) { FAKE_CHECK(on_home() && fs_homed && !fs.lost && (holds(home_px,(unsigned)D.dp.present) || (gpu_us && holds(home_px,(unsigned)D.dp.present-1)))); }
static unsigned rate_to;
static void ev_rate(void) { ev_mark(); FAKE_CHECK(!commit(rate_to) && rf_panel.mode==rate_to); went_home(); }
static void ev_on(void) { rf_power(0,1); FAKE_CHECK(!commit(1)); }
static void ev_is_black(void) { FAKE_CHECK(on_home() && holds(home_px,0) && pipe_writes==mark_writes); soon(ev_on,100000); }
static void ev_path_off(void) { ev_mark(); FAKE_CHECK(!commit(3)); went_home(); mark_writes=pipe_writes; soon(ev_is_black,100000); }
static void ev_power(void) { ev_mark(); rf_power(0,0); went_home(); FAKE_CHECK(!commit(3)); mark_writes=pipe_writes; soon(ev_is_black,100000); }
static void ev_seen(void) { dp_visible(&D.dp,1); }
static void ev_hidden_black(void) { FAKE_CHECK(holds(buffer_at(used()),0)); soon(ev_seen,50000); }
static void ev_hide(void) { ev_mark(); dp_visible(&D.dp,0); soon(ev_hidden_black,50000); }
static unsigned held_copies;
static void ev_restart(void) { FAKE_CHECK(on_home() && pipe_writes==mark_writes && D.stats.gpu.count==held_copies); display_hold(0); }
static void ev_reset(void) { ev_mark(); display_hold(1); went_home(); mark_writes=pipe_writes; held_copies=(unsigned)D.stats.gpu.count; soon(ev_restart,200000); }
static void ev_bright_end(void) { FAKE_CHECK(pipe_writes==mark_writes && in_shown>15 && picture>mark+15); contend=0; in_shown=0; }
static void ev_bright(void) { ev_mark(); contend=1; soon(ev_bright_end,300000); }
static void ev_gamma(void)
{
   static D3DDDI_GAMMA_RAMP_RGB256x3x16 lut;
   for (unsigned j=0;j<256;j++) lut.Red[j]=(USHORT)(257*j);
   DXGKARG_SETTARGETGAMMA a={.GammaRamp={D3DDDI_GAMMARAMP_RGB256x3x16,sizeof(lut),{.pRgb256x3x16=&lut}}};
   ev_mark(); colours=0;
   FAKE_CHECK(!SetTargetGamma(&A,&a));
}
static void ev_small(void) { ev_mark(); small_on=1; scales=0; }
static uint32_t stop_line[1220];
static void ev_bugcheck(void)
{
   UINT w,h; D3DDDIFORMAT f;
   ev_mark();
   unsigned all=writes;
   off=1; /* a register access here is an error of the fake */
   FAKE_CHECK(!SystemDisplayEnable(&A,0,NULL,&w,&h,&f) && w==1220 && h==2712);
   for (unsigned j=0;j<1220;j++) stop_line[j]=0x5707;
   SystemDisplayWrite(&A,stop_line,1220,1,4880,0,0);
   SystemDisplayWrite(&A,stop_line,1220,1,4880,0,2711);
   off=0;
   FAKE_CHECK(writes==all && holds(home_px,0x5707) && holds((uint32_t *)tail_px[0],0x5707) && holds(buffer_at(fs_at[1]),0x5707));
   playing=0;
}
static void ev_unstick(void) { FAKE_CHECK(fs.lost && lines(36,~0ull)==1); pipe_stuck=0; }
static void ev_stuck(void) { ev_mark(); pipe_stuck=1; soon(ev_unstick,300000); }
static void ev_ignored(void) { pipe_ignore=0; }
static void ev_ignore(void) { ev_mark(); pipe_ignore=1; soon(ev_ignored,30000); }
static void ev_fail(void) { ev_mark(); fail=writes+late_by; }
static void ev_clocks(void) { ev_mark(); off=1; }
static void ev_scan_seen(void) { FAKE_CHECK(fs.lost && lines(36,~0ull)==1 && rf_panel.dead); }
static void ev_scan(void) { ev_mark(); stuck=1; soon(ev_scan_seen,300000); }
/* The pipe does not come home: nothing else may touch the panel until it does. */
static void ev_free(void) { FAKE_CHECK(on_home() && fs_homed && rf_panel.mode==1 && !commit(2) && rf_panel.mode==2); }
static void ev_refuse(void)
{
   unsigned all=writes;
   FAKE_CHECK(!fs_homed || fs.pending);
   FAKE_CHECK(commit(2) && fs.lost && !fs_homed);
   FAKE_CHECK(!commit(0)); /* never refused: Windows must be able to fall back */
   rf_power(0,0); rf_power(0,1);
   display_hold(1); display_hold(0);
   FAKE_CHECK(writes<=all+3 && rf_panel.mode==1 && !rf_panel.dead && !rf_panel.disabled); /* 3: the flip home itself */
   pipe_free=clock_us+50000;
   soon(ev_free,150000);
}
static void ev_stuck_rate(void) { ev_mark(); pipe_stuck=1; soon(ev_refuse,100000); }
static void ev_stuck_now(void) { ev_mark(); pipe_stuck=1; soon(ev_refuse,3000); }
static void ev_scan_back(void) { FAKE_CHECK(on_home() && rf_panel.dead); }
static void ev_stuck_scan(void) { ev_mark(); pipe_stuck=1; stall_until=clock_us+60000; pipe_free=clock_us+300000; soon(ev_scan_back,500000); }
/* Clocks off for a moment, between the copy and the flip. No later picture hides what was left at home. */
static void ev_gap_seen(void) { FAKE_CHECK(on_home() && fs_homed && D.dp.present && holds(home_px,(unsigned)D.dp.present)); dp_hold(&D.dp,0); }
static void ev_clocks_back(void) { off=0; dp_hold(&D.dp,1); soon(ev_gap_seen,100000); }
static void ev_gap(void) { ev_mark(); gap=1; }
static void ev_late(void) { ev_mark(); pipe_late=5; }
static void ev_immediate(void) { ev_mark(); submit_us=0; }
static void ev_cancel(void) { ev_mark(); inject_hold=1; }
static void ev_retry(void) { ev_cancel(); retry_only=retried=1; } /* nothing newer comes: the skipped picture itself must reach the pipe */
static void ev_gpu_fails(void) { ev_mark(); gpu_fails=1; }
static void ev_nothing(void) /* a flip whose memory nobody knows: it completes, and the picture stays */
{
   DXGKARG_SETVIDPNSOURCEADDRESS f={.PrimarySegment=2};
   ev_mark(); playing=0;
   primary_flip(&f,++picture);
}
static void check_swap(void) /* the pipe is logged before it is touched, under the gate */
{
   LONG j=journal_next;
   while (j && !(journal.e[j-1].what==L_DISPLAY && journal.e[j-1].a==35 && journal.e[j-1].b==1)) j--;
   FAKE_CHECK(j && rf_busy);
}
#ifdef GW_VSYNC_IRQ /* after the thread has ended: off, and the ISR touches nothing */
#define IRQ_OFF() ((!IRQ_EN || irq_mask_fails || vi.on) && !vi.armed && !vi.live && (!irq_always || vi.line!=VI_LINE || irq_arms || vi.dead || rf_panel.disabled || fake_bad))
#else
#define IRQ_OFF() 1
#endif
#define CLEAN() do { CHECK(IRQ_OFF()); if (fake_bad) return __LINE__*1000+fake_bad; CHECK(!panel_locked && !lock_error && !rf_busy); } while (0)

static int swap_run_(unsigned mode, unsigned ms, unsigned at, void (*f)(void), int line) /* a failure in the event: line of the scenario * 1000 + its own */
{
   int r=swap_boot(mode);
   if (r) return r;
   event_at(at,f);
   run_loop(ms);
   if (fake_bad) return line*1000+fake_bad;
   CHECK(!event);
   CLEAN();
   return 0;
}
#define swap_run(mode,ms,at,f) swap_run_(mode,ms,at,f,__LINE__)
#ifdef GW_REDIRECT
void hw_tables_written(const void *p, uint32_t n) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n); }
static int redirect(void)
{
   static uint64_t table[512];
   static struct { MDL m; PFN_NUMBER pfn[3400]; } mdl;
   struct mmu_pte e[8];
   struct gw_surface s;
   DXGK_ALLOCATIONINFO o[4], w;
   HANDLE h[4];
   memset(rd_px,0x55,sizeof(rd_px));
   rd_start();
   CHECK(rd_held[0] && rd_held[1] && rd_held[2] && lines(43,~0ull)==3);
   CHECK(gs_describe(&s,1220,2712,87,1) && s.flags==(GW_PRIMARY|GW_CACHED));
   for (unsigned j=0;j<4;j++) {
      CHECK(!create(&s,sizeof(s),&o[j]) && !o[j].FlagsWddm2.Cached);
      h[j]=o[j].hAllocation;
      CHECK(((struct allocation *)h[j])->pa==(j<3 ? 0x90010000ull+j*0x1000000 : 0)); /* the fourth keeps Windows' pages */
   }
   for (unsigned j=0;j<3;j++) CHECK(!rd_px[j][0xf000] && !rd_px[j][0xf000+0xd40000-1] && rd_px[j][0xefff]==0x55);
   /* GPU mapping: ours for valid entries of an owner, Windows' for anybody else */
   A.mmu.wait=wait_idle;
   for (unsigned k=0;k<3;k++) {
      DXGKARG_BUILDPAGINGBUFFER b={.Operation=DXGK_OPERATION_UPDATE_PAGE_TABLE};
      DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *u=&b.UpdatePageTable;
      for (unsigned j=0;j<8;j++) e[j]=(struct mmu_pte){j!=5,j!=5 ? 0x1234+j*3 : 0};
      u->hAllocation=k==0 ? h[1] : k==1 ? h[3] : (HANDLE)&s;
      u->PageTableAddress.CpuVirtual=table;
      u->pPageTableEntries=(DXGK_PTE *)e;
      u->StartIndex=3; u->NumPageTableEntries=8; u->AllocationOffsetInBytes=0xd38000;
      u->Flags.InitialUpdate=1;
      u->UpdateMode=DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
      CHECK(!BuildPagingBuffer(&A,&b));
      for (unsigned j=0;j<8;j++)
         CHECK(table[3+j]==(j==5 ? 0 : ((k ? 0x1234000ull+j*0x3000 : 0x91010000ull+0xd38000+j*0x1000) | 0x443)));
      CHECK(e[0].page==0x1234); /* Windows' own list is left alone */
   }
   /* the copy reads the same pages */
   DXGKARG_BUILDPAGINGBUFFER b={.Operation=DXGK_OPERATION_MAP_APERTURE_SEGMENT};
   b.MapApertureSegment.hAllocation=h[2];
   b.MapApertureSegment.OffsetInPages=200;
   b.MapApertureSegment.MdlOffset=2;
   b.MapApertureSegment.NumberOfPages=3390;
   b.MapApertureSegment.pMdl=&mdl.m;
   for (unsigned j=0;j<3400;j++) mdl.pfn[j]=9;
   CHECK(!BuildPagingBuffer(&A,&b) && D.aperture[200].pfn==0x92012 && D.aperture[3589].pfn==0x92012+3389 && mdl.pfn[2]==9);
   /* given back, cleared, taken again. Never by the shared primary of Windows, nor by another size */
   DXGKARG_DESTROYALLOCATION kill={.NumAllocations=1,.pAllocationList=&h[1]};
   rd_px[1][0xf000]=7;
   CHECK(!DestroyAllocation(&A,&kill));
   s.flags=GW_PRIMARY;
   CHECK(!create(&s,sizeof(s),&w) && !((struct allocation *)w.hAllocation)->pa);
   kill.pAllocationList=(HANDLE *)&w.hAllocation; CHECK(!DestroyAllocation(&A,&kill));
   CHECK(gs_describe(&s,1080,2400,87,1) && !create(&s,sizeof(s),&w) && !((struct allocation *)w.hAllocation)->pa);
   CHECK(!DestroyAllocation(&A,&kill));
   CHECK(gs_describe(&s,1220,2712,87,1) && !create(&s,sizeof(s),&w) && ((struct allocation *)w.hAllocation)->pa==0x91010000 && !rd_px[1][0xf000]);
   CHECK(!DestroyAllocation(&A,&kill));
   /* stopped: the free one goes at once, the others with their owner */
   uint8_t *map=D.fb.map;
   D.fb.map=NULL;
   rd_trim();
   CHECK(rd_held[0] && !rd_held[1] && rd_held[2]);
   kill.pAllocationList=&h[0]; CHECK(!DestroyAllocation(&A,&kill) && !rd_held[0]);
   kill.pAllocationList=&h[2]; CHECK(!DestroyAllocation(&A,&kill) && !rd_held[2]);
   kill.pAllocationList=&h[3]; CHECK(!DestroyAllocation(&A,&kill));
   D.fb.map=map;
   rd_missing=1; rd_start(); rd_missing=0;
   CHECK(rd_held[0]==1 && rd_held[1]==1 && !rd_held[2]);
   rd_start(); /* only what is missing */
   CHECK(rd_held[2]==1);
   rd_trim();
   CHECK(!rd_held[0] && !rd_held[1] && !rd_held[2]);
   memset(D.aperture,0,APERTURE_PAGES*sizeof(*D.aperture));
   return 0;
}
#endif
#ifdef GW_REDIRECT
/* The same pipe and program, pictures in memory of the driver. swap_told() is strict here: the pipe shows the picture told, and the program
 * draws into the other one at once. */
static void ev_ramp_end(void) { FAKE_CHECK(pipe_writes==mark_writes && picture<=mark+2); contend=0; }
static void ev_ramp(void) { ev_mark(); contend=1; soon(ev_ramp_end,100000); }
static void ev_copy_gamma(void) { fs_direct_on=0; ev_gamma(); }
static void ev_copy_small(void) { fs_direct_on=0; ev_small(); }
static int told_at;
static void ev_finished(void) { FAKE_CHECK(pipe_writes<=mark_writes+3 && picture<=mark+2 && notified>told_at+2 && fs_waits); A.ex.head=A.ex.tail; }
static void ev_unfinished(void)
{
   ev_mark(); told_at=notified;
   A.mmu.processes[1].slot=1; A.mmu.processes[1].screen_flags=1;
   A.ex.fifo[A.ex.tail++%EX_FIFO]=(struct ex_entry){.kind=EX_RUN,.slot=1};
   soon(ev_finished,100000);
}
static void ev_others_work(void) /* a program that shows nothing holds nobody up */
{
   ev_mark();
   A.mmu.processes[1].slot=1; A.mmu.processes[1].screen_flags=0;
   A.ex.fifo[A.ex.tail++%EX_FIFO]=(struct ex_entry){.kind=EX_RUN,.slot=1};
}
static void ev_destroy(void)
{
   ev_mark(); playing=0;
   unsigned i=used()==(unsigned)((struct allocation *)prim[1].h)->pa, n=(unsigned)D.dp.present;
   FAKE_CHECK(fs_index(used())>2 && (holds(prim[i].px,n) || (fs.pending && holds(prim[i].px,n-1))));
   DXGKARG_DESTROYALLOCATION kill={.NumAllocations=1,.pAllocationList=&prim[i].h};
   FAKE_CHECK(!DestroyAllocation(&A,&kill) && on_home() && (holds(home_px,n) || holds(home_px,n+1)));
   own_px=1;
   FAKE_CHECK(!swap_primary(i,1220,2712,i ? 3600 : 100));
}
static unsigned told_gone;
static void ev_destroy_told(void) /* told to Windows, still being drawn */
{
   ev_mark();
   if (!fs_claim) return;
   unsigned i=0, pa=(unsigned)rd_buf[fs_claim-3].pa;
   while (((struct allocation *)prim[i].h)->pa!=pa) i=i==1 ? 3 : i+1;
   DXGKARG_DESTROYALLOCATION kill={.NumAllocations=1,.pAllocationList=&prim[i].h};
   FAKE_CHECK(!DestroyAllocation(&A,&kill) && !fs_claim && !fs_uses(pa));
   told_gone++;
   FAKE_CHECK(!swap_primary(i,1220,2712,i==3 ? 10700 : i ? 3600 : 100));
}
static void ex_nothing(void) {}
static int direct(void)
{
   int r;
   DXGKARG_DESTROYALLOCATION kill={.NumAllocations=1};
   static const struct ex_os jobs={ex_nothing,ex_nothing,NULL,NULL,NULL};
   A.ex.os=&jobs; A.ex.head=A.ex.tail=0;
   D.fb=(struct dp_fb){(uint8_t *)home_px,1220,2712,4880};
   for (unsigned i=0;i<2;i++) { kill.pAllocationList=&prim[i].h; CHECK(!DestroyAllocation(&A,&kill)); }
   rd_start();
   own_px=1;
   if ((r=swap_primary(0,1220,2712,100)) || (r=swap_primary(1,1220,2712,3600))) return r;
   for (unsigned mode=0;mode<3;mode++) for (unsigned delay=0;delay<=3800;delay+=1900) { /* one new picture per refresh, none copied */
      fs_direct_on=1;
      CHECK(!swap_boot(mode));
      submit_us=delay;
      run_loop(FS_WAIT_US/1000+1200);
      submit_us=0; submit_at=0;
      CLEAN();
      unsigned hz=60+30*mode;
      CHECK(fs_directs>=hz*11/10 && fs_directs<=hz*13/10 && !fs.lost && !fs_waits && !lines(36,~0ull));
      went_home(); CLEAN();
   }
   if ((r=swap_primary(3,1220,2712,10700))!=0) return r;
   ring3=1; slow_n=0;
   unsigned claims=0;
   for (unsigned mode=0;mode<3;mode++) for (unsigned late=0;late<=3000;late+=3000) for (unsigned part=0;part<=95;part+=5) { /* a GPU busy for up to 95 % of each refresh: every refresh still gets one */
      unsigned hz=60+30*mode;
      gpu_us=part*10000/hz; submit_us=late;
      A.ex.head=A.ex.tail=0; slow_n=0; fs_direct_on=1;
      CHECK(!swap_boot(mode));
      run_loop(FS_WAIT_US/1000+1200);
      if (fake_bad) return part*1000000+fake_bad;
      claims+=fs_waits;
      if (fs_directs<hz*11/10 || fs.lost || lines(36,~0ull)) return 900000000+part*1000+fs_directs;
      went_home(); CLEAN();
      submit_us=0; submit_at=0;
   }
   CHECK(claims>1000);
   void (*const early[])(void)={ev_reset,ev_rate,ev_ramp,ev_late,ev_power,ev_path_off,ev_hide,ev_stuck,ev_ignore,ev_destroy_told};
   rate_to=1;
   for (unsigned k=0;k<ARRAYSIZE(early);k++) for (unsigned j=0;j<9;j++) {
      gpu_us=7500; submit_us=j%2 ? 0 : 3000; A.ex.head=A.ex.tail=0; slow_n=0; fs_direct_on=1;
      r=swap_run(2,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+300+j,early[k]);
      submit_us=0; submit_at=0;
      if (r) return 800000000+k*10000000+r;
      CHECK(on_home() && fs_homed && picture>mark+40 && !fs_claim);
   }
   CHECK(told_gone);
   { /* a flip was left out: the primary dwm draws into next is on the screen */
      unsigned was=fs.address;
      for (unsigned j=0;j<3;j++) rd_last[j]=((struct allocation *)prim[slot(2-j)].h)->stamp;
      CHECK(fs_ring());
      fs.address=(unsigned)((struct allocation *)prim[slot(0)].h)->pa;
      CHECK(!fs_ring());
      fs.address=was;
   }
   gpu_us=ring3=0; A.ex.head=A.ex.tail=0; slow_n=0;
   kill.pAllocationList=&prim[3].h; CHECK(!DestroyAllocation(&A,&kill));
   void (*const events[])(void)={ev_reset,ev_rate,ev_ramp,ev_late,ev_power,ev_path_off,ev_hide,ev_unfinished,ev_others_work,ev_bugcheck,ev_stuck,ev_ignore};
   rate_to=1;
   for (unsigned k=0;k<ARRAYSIZE(events);k++) for (unsigned j=0;j<9;j++) {
      fs_direct_on=1; submit_us=j%2 ? 3000 : 0;
      r=swap_run(2,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+300+j,events[k]);
      A.ex.head=A.ex.tail;
      submit_us=0; submit_at=0;
      if (r) return k*100000000+r;
      if (k==9) { for (unsigned i=0;i<2;i++) CHECK(prim[i].px[0]==0x5707 && prim[i].px[2711*1280+1219]==0x5707); continue; }
      CHECK(on_home() && fs_homed && picture>mark+40 && (k<10 ? !fs.lost && fs_directs>40 : fs.lost));
   }
   for (unsigned j=0;j<10;j++) {
      fs_direct_on=1;
      if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200+j,j&1 ? ev_stuck_rate : ev_stuck_now))) return r;
      fs_direct_on=1;
      if ((r=swap_run(1,FS_WAIT_US/1000+500,FS_WAIT_US/1000+200+j,ev_destroy))) return r;
   }
   fs_direct_on=1;
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_copy_gamma))) return r;
   CHECK(colours>40 && !in_shown && fs_count>mark_count+40);
   const D3DKMDT_GAMMA_RAMP plain={.Type=D3DDDI_GAMMARAMP_DEFAULT};
   apply_ramp(&plain);
   fs_direct_on=1;
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+207,ev_copy_small))) return r;
   CHECK(scales>40 && !in_shown && fs_count>mark_count+40);
   /* stop: home. Stuck pipe: the next owner gets the picture on the screen with its pitch, black, and its memory stays */
   for (unsigned e=0;e<2;e++) {
      fs_direct_on=1;
      CHECK(!swap_boot(2));
      for (unsigned n=0;n<400 && !fs_directs;n++) { run_loop(1000); if (!fs_directs) { dp_run(&D.dp,1); CHECK(!commit(2)); next_picture(); } break; }
      dp_run(&D.dp,1); CHECK(!commit(2)); next_picture();
      CHECK(rf_enter()); CHECK(fs_latch(0)); fake_delay(20000); fs_tick(0); rf_leave();
      unsigned shown=used();
      CHECK(fs_index(shown)>2 && !fs_homed && !fs.pending);
      { struct dp_image w=D.dp.want; CHECK(!fs_draw(&w,0) && !fs_to); } /* the ramp took the panel after fs_latch() looked */
      pipe_stuck=e; pipe_free=0;
      uint64_t *pfns=D.pfns; PMDL scratch=D.scratch;
      D.thread=(PETHREAD)1; journal.n=journal_next+1; quiet=0;
      DXGK_DISPLAY_INFORMATION post={0};
      A.thread=NULL;
      CHECK(!StopAndRelease(&A,7,&post));
      CHECK(post.PhysicAddress.QuadPart==used() && post.Pitch==(e ? 5120u : 4880u) && (e ? used()==shown : on_home()));
      if (e) CHECK(holds(buffer_at(shown),0));
      for (unsigned i=0;i<2;i++) { kill.pAllocationList=&prim[i].h; CHECK(!DestroyAllocation(&A,&kill)); }
      CHECK(rd_held[0]+rd_held[1]+rd_held[2]==(int)e && (!e || rd_held[(shown>>24)-0x90]));
      D.pfns=pfns; D.scratch=scratch; A.started=0; A.ex.lost=0; A.stop=0; B.stopped=0; quiet=0;
      A.thread=(PETHREAD)2; A.started=1; pipe_stuck=0;
      D.fb=(struct dp_fb){(uint8_t *)home_px,1220,2712,4880};
      if (!e) {
         rd_start();
         if ((r=swap_primary(0,1220,2712,100)) || (r=swap_primary(1,1220,2712,3600))) return r;
      }
   }
   fs_direct_on=own_px=0;
   return 0;
}
#endif
#ifdef GW_VSYNC_IRQ
static int vsync_irq(void);
#endif
static int flip_swap(void)
{
   int r;
#ifdef GW_REDIRECT
   D.fb=(struct dp_fb){(uint8_t *)home_px,1220,2712,4880};
   journal_next=0;
   if ((r=redirect())!=0) return r;
#endif
   A.started=1; A.thread=(PETHREAD)2; race=0; slow=0;
   if ((r=swap_primary(0,1220,2712,100)) || (r=swap_primary(1,1220,2712,3600)) || (r=swap_primary(2,1080,2400,7000))) return r;
   /* The start must not wait for the disk: on the display thread a slow flush stops VSync and Windows resets the GPU (OBSERVED, 0.0.74.0). */
   CHECK(!swap_boot(0));
   unsigned before=flushed;
   CHECK(rf_enter());
   fs_start();
   rf_leave();
   CHECK(fs_state==FS_ON && flushed==before && !fake_bad);
   for (unsigned mode=0;mode<3;mode++) {
      /* every refresh shows a new picture, none is copied over the one on the screen, the last one is left at home */
      CHECK(!swap_boot(mode));
      run_loop(FS_WAIT_US/1000-100);
      CLEAN();
      CHECK(!pipe_writes && in_shown>20 && fs_state==FS_WAIT && lines(35,0)==1 && lines(35,~0ull)==1);
      if ((r=swap_run(mode,FS_WAIT_US/1000+1500,FS_WAIT_US/1000+300,ev_mark))) return r;
      unsigned hz=60+30*mode, shown=picture-mark;
      CHECK(shown+3>=hz*12/10 && shown<=hz*12/10+3 && !in_shown && !fs_late);
      CHECK(lines(35,1)==1 && lines(35,2)==1 && lines(35,3)==1 && !lines(36,~0ull) && !lines(31,~0ull) && lines(37,fs_count)==1);
      went_home(); CLEAN();
   }
   /* Count real latches. Delayed submissions cost v71 every other refresh. */
   for (unsigned mode=0;mode<3;mode++) for (unsigned delay=0;delay<=3000;delay+=3000) for (copy_us=3500;copy_us<=5000;copy_us+=1500) {
      CHECK(!swap_boot(mode));
      submit_us=delay;
      cadence=1;
#ifndef GW_FLIP_PIPELINE
      if (delay) cadence=2;
#endif
      run_loop(FS_WAIT_US/1000+1200);
      submit_us=0; submit_at=0;
      CLEAN();
      unsigned expected=last_edge-first_edge;
      CHECK(expected>=(60+30*mode)*11/10 && !in_shown);
#ifndef GW_FLIP_PIPELINE
      if (delay) expected/=2;
#endif
      CHECK(fs_count+2>=expected && fs_count<=expected+2 && !fs_late && !fs.lost && !D.dp.held);
      went_home(); CLEAN();
   }
   copy_us=3500;
   void (*const races[])(void)={ev_reset,ev_rate,ev_bright,ev_late,ev_stuck,ev_power,ev_hide,ev_bugcheck,ev_immediate};
   rate_to=1;
   for (unsigned k=0;k<ARRAYSIZE(races);k++) {
      submit_us=3000;
      if ((r=swap_run(2,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+300,races[k]))) return r;
      submit_us=0; submit_at=0;
      CHECK(on_home() && fs_homed && (k==7 || picture>mark+10));
      CHECK(k==4 ? fs.lost : !fs.lost);
      if (k==3) CHECK(!pipe_late); /* all five skipped fetches consumed; fs_late counts sampled edges */
   }
#ifdef GW_FLIP_PIPELINE
   submit_us=3000;
   if ((r=swap_run(2,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+300,ev_cancel))) return r;
   submit_us=0; submit_at=0;
   CHECK(missed && picture>mark+50);
   went_home(); CLEAN();
   submit_us=3000;
   if ((r=swap_run(2,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+300,ev_retry))) return r;
   submit_us=0; submit_at=0;
   CHECK(missed && picture>mark+50);
   went_home(); CLEAN();
#endif
   for (unsigned j=0;j<40;j++) { /* at any moment of a frame */
      rate_to=(j+1)%3;
      if ((r=swap_run(j%3,FS_WAIT_US/1000+800,FS_WAIT_US/1000+200+j%17,ev_rate))) return r;
      CHECK(fs_count>mark_count+15 && !in_shown && !fs.lost);
   }
   void (*const back[])(void)={ev_path_off,ev_power,ev_hide,ev_reset};
   for (unsigned e=0;e<4;e++) for (unsigned j=0;j<10;j++) {
      if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200+j,back[e]))) return r;
      CHECK(fs_count>mark_count+20 && !in_shown && !fs.lost && !lines(36,~0ull));
   }
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_bright))) return r;
   CHECK(fs_count>mark_count+10 && !in_shown);
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_gamma))) return r;
   CHECK(colours>40 && !in_shown && fs_count>mark_count+40);
   const D3DKMDT_GAMMA_RAMP plain={.Type=D3DDDI_GAMMARAMP_DEFAULT};
   apply_ramp(&plain);
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_small))) return r;
   CHECK(scales>40 && !in_shown && fs_count>mark_count+40);
   for (unsigned j=0;j<10;j++) if ((r=swap_run(1,FS_WAIT_US/1000+400,FS_WAIT_US/1000+200+j,ev_bugcheck))) return r;
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_late))) return r; /* five flips take a frame more */
   CHECK(!in_shown && fs_late==5 && !fs.lost && picture-mark>=50 && picture-mark<=62);
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_gpu_fails))) return r; /* the CPU draws, into the same hidden buffer */
   CHECK(!in_shown && fs_count>mark_count+40 && !fs.lost);
   if ((r=swap_run(1,FS_WAIT_US/1000+400,FS_WAIT_US/1000+200,ev_nothing))) return r;
   CHECK(fs_count<=mark_count+1 && D.dp.failed && D.dp.present==picture);
   /* lost flips: home, copies, one line, and Windows goes on */
   void (*const lose[])(void)={ev_stuck,ev_ignore,ev_fail,ev_fail,ev_fail};
   for (unsigned e=0;e<5;e++) {
      late_by=e-1;
      if ((r=swap_run(1,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+200,lose[e]))) return r;
      CHECK(fs.lost && fs_homed && on_home() && lines(36,~0ull)==1 && lines(37,~0ull)==1 && lines(35,3)==1 && fs_count<=mark_count+1);
      CHECK(picture>mark+40 && holds(home_px,(unsigned)D.dp.present)); /* copied there by the last tick */
      CHECK(!rf_panel.dead && !rf_panel.disabled);
   }
   if ((r=swap_run(1,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+200,ev_clocks))) return r;
   CHECK(fs.lost && !fs_homed && lines(36,~0ull)==1 && picture>mark+20);
   off=0;
   if ((r=swap_run(1,FS_WAIT_US/1000+1200,FS_WAIT_US/1000+200,ev_scan))) return r;
   CHECK(lines(36,~0ull)==1 && rf_panel.dead && picture>mark+20);
   stuck=0;
   for (unsigned j=0;j<10;j++) {
      if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200+j,ev_stuck_rate))) return r;
      if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200+j,ev_stuck_now))) return r;
      if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200+j,ev_stuck_scan))) return r;
   }
   if ((r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_gap))) return r;
   CHECK(gap==2 && fs.lost && lines(36,~0ull)==1 && picture>mark+30);
   /* not the pipe we know, or no memory: copies as before, no write */
   for (unsigned e=0;e<3;e++) {
      map_fails=e==2;
      CHECK(!swap_boot(1));
      map_fails=0;
      CHECK(fs_state==(e==2 ? FS_OFF : FS_WAIT));
      if (e<2) *reg(e ? RF_CTL+0xfc : FL_VIG0+0x24)=1;
      run_loop(FS_WAIT_US/1000+500);
      CLEAN();
      CHECK(!pipe_writes && !lines(36,~0ull) && lines(35,1)==(e==2 ? 0 : 1) && lines(31,~0ull)==(e==2 ? 0 : 1) && picture && fs_state==FS_OFF);
   }
#ifdef GW_RAM_SCAN
   CHECK(!swap_boot(1) && fs_at[1]==0x90010000 && hw_fb_ram==0x90010000 && lines(41,0x90010000)==1);
   ram_fails=1; /* the reserved buffer takes its place */
   r=swap_run(1,FS_WAIT_US/1000+900,FS_WAIT_US/1000+200,ev_mark);
   ram_fails=0;
   if (r) return r;
   CHECK(fs_at[1]==0xb99e0000 && !hw_fb_ram && lines(41,0)==1 && fs_count>mark_count+40 && !in_shown && !fs.lost);
   {
      struct mmu_pte e[8];
      DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE u={.hAllocation=prim[1].h,.pPageTableEntries=(DXGK_PTE *)e,.StartIndex=3,.NumPageTableEntries=8,.AllocationOffsetInBytes=0x10000};
      for (unsigned j=0;j<8;j++) e[j]=(struct mmu_pte){1,prim[1].pfn+16+j+(j==5)};
      journal_next=0;
      display_pt(&u);
      CHECK(journal_next==1 && journal.e[0].what==L_DISPLAY && journal.e[0].a==42 && journal.e[0].b==(0x10000ull<<32 | 3<<16 | 8) &&
            (uint32_t)(journal.e[0].c>>32)<<16==7u<<16 && (uint32_t)journal.e[0].c==prim[1].pfn+16);
      u.hAllocation=&u; display_pt(&u); /* not ours: never followed */
      u.hAllocation=prim[1].h; u.Flags.Repeat=1; display_pt(&u);
      CHECK(journal_next==1);
   }
#endif
   /* StopDevice while it has a flip on its way: three black buffers, pipe at home. Second: the flush goes through late. Third: never, and
    * the next owner gets the buffer that is on the screen. */
   for (unsigned e=0;e<3;e++) {
      CHECK(!swap_boot(2));
      run_loop(FS_WAIT_US/1000+300);
      dp_run(&D.dp,1);
      CHECK(!commit(2)); next_picture();
      CHECK(rf_enter()); dp_tick(&D.dp); fake_delay(20000); fs_tick(0); rf_leave();
      unsigned shown=used();
      CHECK(shown!=FP_BASE && !fs.pending && !fs_homed);
      next_picture();
      pipe_stuck=e>0;
      CHECK(rf_enter()); dp_tick(&D.dp); rf_leave();
      CHECK(fs.pending && !fs_homed);
      pipe_free=e==1 ? clock_us+400000 : 0;
      uint64_t *pfns=D.pfns; PMDL scratch=D.scratch;
      D.thread=(PETHREAD)1; journal.n=journal_next+1; quiet=0; not_black=0;
      DXGK_DISPLAY_INFORMATION post={0};
      A.thread=NULL; /* StopDevice joins the executor */
      CHECK(!StopAndRelease(&A,7,&post));
      CHECK(post.PhysicAddress.QuadPart==used());
      CHECK(e==2 ? used()==shown && period==8333 : on_home() && period==16667);
      CHECK(!fs_fb[0].map && !fs_fb[1].map && !not_black);
#ifdef GW_RAM_SCAN
      CHECK(ram_held==(e==2) && !ram_dirty); /* never freed under the pipe */
#endif
      CLEAN();
      D.pfns=pfns; D.scratch=scratch; A.started=0; A.ex.lost=0; A.stop=0; B.stopped=0; quiet=0;
      A.thread=(PETHREAD)2; A.started=1; pipe_stuck=0;
   }
#ifdef GW_REDIRECT
   if ((r=direct())!=0) return r;
#ifdef GW_VSYNC_IRQ
   if ((r=vsync_irq())!=0) return r;
#endif
#endif
   A.thread=NULL; A.started=0;
   fs_state=FS_OFF; fp_init(&fs,&rf_hw); fs_homed=1; /* the tests that follow know one buffer */
   playing=0; recommits=0; journal_next=0; journal.n=0; dp_drop(&D.dp,0); memset(&D.stats,0,sizeof(D.stats));
   return 0;
}
#ifdef GW_VSYNC_IRQ
static uint64_t last_c(unsigned a) { for (LONG j=journal_next;j--;) if (journal.e[j].what==L_DISPLAY && journal.e[j].a==a) return journal.e[j].c; return ~0ull; }
static int off_line(unsigned reason,int unquiet) { return lines(53,~0ull)==1 && lines(53,(uint64_t)reason<<32 | unquiet)==1; }
static unsigned unseen(void) { return (unsigned)(D.stats.why[1]+D.stats.why[2]+D.stats.why[3]+D.stats.why[4]); }
static unsigned looks(void) { unsigned n=0; for (unsigned j=5;j<11;j++) n+=(unsigned)D.stats.why[j]; return n; }
static unsigned irq_step, irq_case, irq_from;
static void switch_to(ULONG n) /* the logger, once per second */
{
   irq_want=n; irq_saved=~n; flushed=0;
   ULONG before=vi.want;
   vi_poll();
   FAKE_CHECK(vi.want==n && (n==before || (flushed==(unsigned)journal_next && irq_saved==before))); /* on disk, then done */
}
static void ev_switch(void) { ev_mark(); irq_from=irq_claimed; switch_to(irq_case); }
static void ev_again(void) { FAKE_CHECK(irq_claimed==irq_step/2+1u && !IRQ_EN && !vi.live); irq_step++; switch_to(irq_step&1 ? 0 : 1); if (irq_step<4) soon(ev_again,irq_step&1 ? 20000 : 40000); }
static void ev_one(void) { ev_mark(); irq_step=0; switch_to(1); soon(ev_again,40000); }
static void ev_sticky(void) { ev_mark(); irq_from=irq_claimed; irq_sticky=1; }
static void ev_burst(void) /* the thread is away while the source is twice as fast as the panel */
{
   ev_mark();
   irq_silent=1;
   if (irq_case) vi.frame0-=100; /* singles that Windows held back, over hours */
   for (unsigned j=0;j<10;j++) { fake_delay(3900); IRQ_STATUS|=VP_BIT; irq_deliver(); }
   FAKE_CHECK(!IRQ_EN && !vi.live && !vi.fault);
   irq_from=irq_arms;
   if (irq_case) fake_delay(60000); /* and then quiet: only the ISR knows when the lease ended */
   irq_silent=0;
}
static void ev_away(void) { ev_mark(); irq_from=irq_claimed; fake_delay(20*period); FAKE_CHECK(irq_claimed-irq_from<=8 && irq_claimed-irq_from>=7 && !IRQ_EN && !vi.live && !vi.fault); }
static void ev_foreign(void) { ev_mark(); irq_from=irq_entries; irq_stuck=irq_case; irq_begin=clock_us; irq_deliver(); }
static void ev_pulse(void) { if (!irq_step) ev_mark(); irq_pulse=1; irq_deliver(); if (++irq_step<20) soon(ev_pulse,3000); }
static void ev_mask_fails(void)
{
   ev_mark(); irq_mask_fails=!irq_case; *reg(VP_PARENT)=irq_case;
   rf_lock(); vi_off(1); rf_unlock();
   FAKE_CHECK(vi.dead && !vi.live && off_line(VI_UNRESOLVED,1));
   irq_mask_fails=0; IRQ_EN=0; *reg(VP_PARENT)=0;
}
static void ev_disabled(void) { ev_mark(); fs_direct_on=0; rf_lock(); fs_home(); rf_panel.disabled=1; rf_unlock(); irq_from=irq_claimed; }
static void ev_go_on(void) { FAKE_CHECK(rf_panel.disabled && !rf_panel.dead && !rf_panel.mode); display_hold(0); }
static void ev_stall(void) { ev_mark(); display_hold(1); fs_direct_on=0; stall_until=clock_us+60000; soon(ev_go_on,250000); } /* the scan stops for a moment: the recovery writes to the panel */
static void ev_inside(void) /* an ISR that does not end */
{
   ev_mark(); vi.inside=1;
   uint64_t t=clock_us;
   rf_lock(); vi_off(1); rf_unlock();
   FAKE_CHECK(clock_us-t>=1000000 && clock_us-t<1000100 && !vi.live && !IRQ_EN);
   vi.inside=0;
}
static void ev_paused(void) /* an ISR on another processor, late by 300 ms at its first display register */
{
   ev_mark(); irq_from=irq_entries;
   irq_start();
   FAKE_CHECK(!irq_left && vi.inside==1 && vi.live);
   irq_resume=clock_us+300000;
   uint64_t t=clock_us;
   rf_lock(); vi_off(1); rf_unlock();
   FAKE_CHECK(irq_left && irq_entries==irq_from+1 && clock_us-t>=300000 && clock_us-t<300100 && !vi.inside && !vi.live && !vi.dead && !IRQ_EN);
}
/* The clocks go while armed and come back with the enable still set: the thread masks it, not the ISR, and nobody arms again. */
static void ev_masked(void) { FAKE_CHECK(vi.dead && !vi.on && !IRQ_EN && irq_arms==1); }
static void ev_clocks_return(void)
{
   ev_mark();
   rf_lock(); off=1; vi_off(1); irq_pulse=1; irq_deliver(); off=0; rf_unlock();
   FAKE_CHECK(vi.dead && !vi.live && vi.on && IRQ_EN && off_line(VI_CLOCKS,1));
   irq_from=irq_reads; irq_pulse=1; irq_deliver();
   FAKE_CHECK(irq_reads==irq_from && IRQ_EN); /* the ISR stays off the registers, on or off: a transition may be under way */
   irq_silent=1;
   soon(ev_masked,40000);
}
static void ev_silent(void) { ev_mark(); irq_silent=1; }
static void ev_no_sync(void) { ev_mark(); irq_unsync=2; }
static void ev_clocks_isr(void) { ev_mark(); off=1; irq_pulse=1; irq_deliver(); off=0; FAKE_CHECK(vi.fault==VI_CLOCKS && !vi.live); }
static void ev_still(void) { FAKE_CHECK(irq_reads==irq_from && !IRQ_EN); ev_is_black(); }
static void ev_off_race(void) /* a VSync at the n-th register access of the path */
{
   irq_at=irq_case;
   if (irq_step==0) ev_rate();
   else if (irq_step==1) { ev_mark(); rf_power(0,0); FAKE_CHECK(!commit(3)); mark_writes=pipe_writes; }
   else { ev_mark(); D.dp.running=0; return; }
   irq_at=0;
   FAKE_CHECK(!IRQ_EN && !vi.live && !vi.armed && !vi.dead);
   if (irq_step==1) { irq_from=irq_reads; soon(ev_still,100000); }
}
static void ev_measure(void) { ev_mark(); irq_measure=1; irq_worst=0; }
static int vsync_irq(void)
{
   int r;
   const unsigned T=FS_WAIT_US/1000;
   PVOID ctx;
   fs_direct_on=own_px=1;
   D.fb=(struct dp_fb){(uint8_t *)home_px,1220,2712,4880};
   rd_start();
   if ((r=swap_primary(0,1220,2712,100)) || (r=swap_primary(1,1220,2712,3600))) return r;
   /* The old line, proven: no refusal and no register, whatever the display block looks like, no count, no switch.
    * Another, or none that can be read: refused unless quiet, never armed. The same VSyncs with the switch on. */
   irq_always=0;
   memset(&D.stats,0,sizeof(D.stats));
   CHECK(!swap_boot(2)); r=run_loop(T+900);
   uint64_t end=clock_us;
   unsigned looked=looks();
   CLEAN(); CHECK(!irq_entries && !irq_writes && r>100);
   int told=r;
   irq_always=1;
   for (unsigned k=0;k<3;k++) {
      irq_line=k==2 ? 332 : k ? 77 : 0;
      boot(); journal_next=0; journal.n=0;
      IRQ_EN=1; *reg(VP_PARENT)=1; off=k==2;
      CHECK(irq_fresh(VI_ALWAYS)==(k==2)); off=0;
      CHECK(!irq_mapped && !irq_writes && lines(50,irq_line | (k==2 ? 0 : (uint64_t)VI_SOURCE<<32))==1 && (k<2 || (!irq_reads && !last_c(50))));
      memset(&D.stats,0,sizeof(D.stats));
      CHECK(!swap_boot(2)); r=run_loop(T+900);
      CLEAN(); CHECK(r==told && clock_us==end && looks()==looked && irq_mapped==(k==2 ? 0 : 127u) && irq_reads==(k==2 ? 0 : 16u) && !irq_writes && !vi.armed && !vi.dead && !lines(53,~0ull));
      irq_pulse=3; irq_deliver();
      CHECK(!irq_claimed && vi.strays==(k==2 ? 0 : 3u));
      vi.want=vi.asked=0; irq_want=1; vi_poll();
      CHECK(vi.want==(k<2) && lines(51,~0ull)==(k<2));
   }
   irq_line=115;
   /* Refused before the line is connected; nothing written, nothing left mapped, and the next try gets the reason again. */
   {
      static const struct { unsigned at, value; } bad[]={{VP_EN,1},{VP_EN,VP_BIT},{VP_MDP+8,1},{VP_MDP+0x1c,1},{RF_INTF+0x1c0,2},{RF_INTF+0x800,4},
         {RF_DSI+0x110,2},{RF_DSI+0x110,0x02000000},{VP_PARENT,16}};
      static const unsigned gate[]={0x137004,0xaf09000,0xaf08094,0xaf08008,0xaf08024,0xaf08028,0xaf08004,0xaf0802c,0x13700c};
      struct bl_state kept=B;
      for (unsigned k=0;k<ARRAYSIZE(bad)+ARRAYSIZE(gate)+1+ARRAYSIZE(vi_pages);k++) {
         unsigned g=k-ARRAYSIZE(bad), m=g-ARRAYSIZE(gate);
         boot(); journal_next=0; journal.n=0; irq_writes=0;
         unsigned reason=k<ARRAYSIZE(bad) ? VI_SOURCE : m && g>ARRAYSIZE(gate) ? VI_MAP : VI_CLOCKS;
         if (k<ARRAYSIZE(bad)) *reg(bad[k].at)=bad[k].value;
         else if (g<ARRAYSIZE(gate)) irq_gate_bad=gate[g];
         else if (!m) off=1;
         else irq_map_fails=m;
         NTSTATUS s=AddDevice(NULL,&ctx);
         off=irq_gate_bad=irq_map_fails=0;
         CHECK(s==STATUS_DEVICE_CONFIGURATION_ERROR && !irq_mapped && !irq_writes && lines(50,(uint64_t)reason<<32 | 115)==1 && flushed==1);
         if (k<ARRAYSIZE(bad)) CHECK(last_c(50)==((uint64_t)bad[k].at<<32 | bad[k].value));
         else if (g<ARRAYSIZE(gate)) CHECK(last_c(50)>>32==gate[g]);
      }
      boot(); journal_next=0;
      CHECK(!AddDevice(NULL,&ctx) && irq_mapped==127 && !irq_writes && lines(50,115)==1);
      CHECK(AddDevice(NULL,&ctx)==STATUS_DEVICE_ALREADY_ATTACHED && irq_mapped==127 && journal_next==1);
      irq_pulse=5; irq_deliver(); /* connected before StartDevice and until RemoveDevice: the fake allows no register */
      off=1; irq_pulse=1; irq_deliver(); off=0;
      CHECK(vi.strays==6 && !irq_claimed && irq_mapped==127);
      B=kept;
   }
   /* The switch. Missing: on. Of another type, or not readable: off. */
   irq_always=0; irq_want=1;
   for (unsigned k=0;k<3;k++) {
      irq_key=k==1 ? 0 : k ? STATUS_ACCESS_DENIED : STATUS_OBJECT_NAME_NOT_FOUND; irq_type=k==1 ? REG_SZ : REG_DWORD;
      CHECK(!swap_boot(2)); vi_poll(); run_loop(T+500); CLEAN();
      if (!k) CHECK(vi.want==VI_ALWAYS && irq_arms==1 && lines(51,~0ull)==1 && !vi.dead);
      else CHECK(!vi.want && !irq_arms && !irq_entries && !irq_writes && !lines(51,~0ull) && !lines(53,~0ull));
   }
   irq_key=0; irq_type=REG_DWORD;
   for (unsigned k=0;k<3;k++) { /* line 51 not written, not flushed, not in a full log: a number has no effect, 0 has */
      CHECK(irq_fresh(0));
      journal_next=k==2 ? LOG_MAX : 0; journal.n=0;
      if (k==0) set_result=STATUS_UNSUCCESSFUL;
      if (k==1) flush_result=STATUS_UNSUCCESSFUL;
      irq_want=1; vi_poll(); ULONG on=vi.want;
      vi.want=1; irq_want=0; vi_poll();
      set_result=flush_result=STATUS_SUCCESS; journal_next=0; journal.n=0;
      CHECK(!on && !vi.want);
   }
   if ((r=swap_run(2,T+500,T+200,ev_one))) return r;
   CHECK(irq_claimed==3 && irq_arms==3 && irq_entries==3 && lines(51,~0ull)==5 && lines(52,1)==3 && lines(53,0)==3 && lines(53,~0ull)==3 && (unsigned)last_c(53)==1);
   irq_case=600;
   if ((r=swap_run(2,T+5600,T+200,ev_switch))) return r;
   CHECK(irq_claimed==600 && irq_entries==600 && irq_arms==1 && off_line(VI_OK,0) && (unsigned)last_c(53)==600 && last_c(53)>>32>=600 && last_c(53)>>32<=601);
   CHECK(lines(55,1ull<<32 | 1)+lines(55,0)==1 && !vi.spurious && !vi.strays);
   for (unsigned mode=0;mode<3;mode++) { /* one per frame; no look and no VSync more than without, but for the last one */
      unsigned n[2], v[2];
      for (irq_always=0;irq_always<2;irq_always++) {
         memset(&D.stats,0,sizeof(D.stats));
         CHECK(!swap_boot(mode)); v[irq_always]=run_loop(T+1500); CLEAN();
         n[irq_always]=looks();
      }
      irq_always=1;
      CHECK(n[1]<=n[0]+1 && v[1]>=v[0] && v[1]<=v[0]+1 && !unseen() && off_line(VI_OK,0) && irq_arms==1 && irq_claimed==irq_entries);
      CHECK((last_c(53)>>32)-(unsigned)last_c(53)<=1 && irq_claimed>=(T+1500)*(60+30*mode)/1000-6);
   }
   /* one that says yes without end; one that is only twice as fast, while the thread is away */
   r=swap_run(2,T+900,T+200,ev_sticky); irq_sticky=0; if (r) return r;
   CHECK(off_line(VI_STORM,0) && irq_arms==1 && irq_claimed-irq_from<=3 && picture>mark+40);
   for (irq_case=0;irq_case<2;irq_case++) {
      if ((r=swap_run(2,T+900,T+200,ev_burst))) return r;
      CHECK(off_line(irq_case ? VI_BURST : VI_EXTRA,0) && irq_arms==irq_from && picture>mark+40);
   }
   if ((r=swap_run(2,T+900,T+200,ev_away))) return r;
   CHECK(!vi.dead && irq_arms==2 && vi.again==1 && lines(52,~0ull)==1 && off_line(VI_OK,0) && last_c(54)>>32==1 && picture>mark+40);
   /* asserted, and none of our bits */
   irq_case=2;
   if ((r=swap_run(2,T+900,T+200,ev_foreign))) return r;
   CHECK(!irq_stuck && !irq_bugged && off_line(VI_UNCLAIMED,0) && vi.spurious==8 && picture>mark+40);
   irq_case=1;
   for (irq_cost=0;irq_cost<100;irq_cost+=90) { /* back to back; a very slow pass */
      if ((r=swap_run(2,T+900,T+200,ev_foreign))) return r;
      CHECK(irq_bugged==1 && irq_bug_at-irq_begin>200000 && irq_bug_at-irq_begin<201000);
   }
   irq_cost=0;
   irq_step=0;
   if ((r=swap_run(2,T+900,T+200,ev_pulse))) return r;
   CHECK(!vi.dead && vi.spurious==20 && irq_arms==1);
   irq_always=0;
   CHECK(!swap_boot(2));
   for (unsigned j=0;j<5000;j++) { fake_delay(10000); irq_pulse=1; irq_deliver(); vi_poll(); }
   CHECK(!irq_bugged && vi.strays==5000 && lines(56,~0ull)==12);
   for (unsigned j=0;j<5000;j++) { fake_delay(900); irq_pulse=1; irq_deliver(); } /* 4.5 s */
   CHECK(!irq_bugged && vi.strays==10000);
   irq_always=1;
   /* off that is not proven */
   for (irq_case=0;irq_case<2;irq_case++) if ((r=swap_run(2,T+900,T+200,ev_mask_fails))) return r; /* the enable stays, the parent stays */
   if ((r=swap_run(2,T+900,T+200,ev_disabled))) return r;
   CHECK(off_line(VI_OK,0) && irq_arms==1 && irq_claimed-irq_from<=1);
   fs_direct_on=1;
   if ((r=swap_run(2,T+900,T+200,ev_stall))) return r;
   CHECK(off_line(VI_OK,0) && irq_arms==1);
   fs_direct_on=1;
   if ((r=swap_run(2,T+900,T+200,ev_inside))) return r;
   CHECK(off_line(VI_UNRESOLVED,1) && irq_arms==1);
   if ((r=swap_run(2,T+900,T+200,ev_paused))) return r;
   CHECK(!vi.dead && irq_arms==2 && lines(53,0)==2);
   r=swap_run(2,T+900,T+200,ev_clocks_return); irq_silent=0; if (r) return r;
   CHECK(off_line(VI_CLOCKS,1) && irq_arms==1 && !IRQ_EN && !vi.on && picture>mark+40);
   irq_always=0; irq_case=1;
   for (unsigned k=0;k<2;k++) { /* the enable cannot be cleared (k: nor the status): nobody can silence the line */
      irq_mask_fails=1; irq_sticky=k;
      r=swap_run(0,T+900,T+200,ev_switch); irq_mask_fails=irq_sticky=0; IRQ_EN=0; if (r) return r;
      CHECK(irq_bugged==1 && off_line(VI_MASK,!k) && irq_arms==1);
   }
   irq_always=1;
   memset(&D.stats,0,sizeof(D.stats));
   r=swap_run(2,T+900,T+200,ev_silent); irq_silent=0; if (r) return r;
   CHECK(off_line(VI_LOST,0) && irq_arms==1 && !unseen() && (last_c(53)>>32)-(unsigned)last_c(53)==3 && picture>mark+40);
   if ((r=swap_run(2,T+900,T+200,ev_clocks_isr))) return r;
   CHECK(off_line(VI_CLOCKS,0) && irq_arms==1 && picture>mark+40);
   irq_unsync=1; CHECK(!swap_boot(2)); run_loop(T+500); irq_unsync=0; CLEAN();
   CHECK(!irq_arms && off_line(VI_SYNC,0));
   r=swap_run(2,T+900,T+200,ev_no_sync); irq_unsync=0; if (r) return r;
   CHECK(off_line(VI_SYNC,0) && irq_arms==1);
   irq_enable_fails=1; CHECK(!swap_boot(2)); run_loop(T+500); irq_enable_fails=0; CLEAN();
   CHECK(irq_arms==1 && off_line(VI_ENABLE,0));
   for (unsigned k=0;k<2;k++) { /* somebody else's, after AddDevice */
      CHECK(!swap_boot(2)); *reg(k ? VP_PARENT : RF_INTF+0x1c0)=16; run_loop(T+500); CLEAN();
      CHECK(!irq_arms && !irq_writes && off_line(VI_SOURCE,0) && last_c(55)==((uint64_t)(k ? VP_PARENT : RF_INTF+0x1c0)<<32 | 16));
   }
   /* power, rate, stop: off is the first thing, and a VSync at any point of it leaves nothing behind */
   for (irq_step=0;irq_step<3;irq_step++) for (irq_case=0;irq_case<60;irq_case+=irq_case<24 ? 1 : 5) {
      rate_to=irq_case%2;
      r=swap_run(2,T+800,T+200+irq_case%9,ev_off_race);
      irq_at=0;
      if (r) return r;
      CHECK(!vi.dead && irq_arms==(irq_step==2 ? 1u : 2u) && lines(53,0)==(irq_step==2 ? 1 : 2) && lines(53,~0ull)==lines(53,0));
      unsigned reads=irq_reads;
      IRQ_STATUS|=VP_BIT; irq_pulse=1; irq_deliver();
      CHECK(irq_reads==reads);
   }
   /* The point of it: a timer 5 ms late, and Windows still hears of the refresh as the frame begins. */
   irq_late=5000;
   for (irq_always=0;irq_always<2;irq_always++) {
      if ((r=swap_run(2,T+900,T+200,ev_measure))) { irq_late=0; return r; }
      CHECK(irq_measured>40);
      if (irq_always ? irq_worst>200 : irq_worst<2000) return 700000000+irq_worst;
   }
   irq_late=0;
   DXGKARG_DESTROYALLOCATION kill={.NumAllocations=1};
   for (unsigned i=0;i<2;i++) { kill.pAllocationList=&prim[i].h; CHECK(!DestroyAllocation(&A,&kill)); }
   fs_direct_on=own_px=0;
   fake_reset(); irq_always=0; irq_want=0;
   CHECK(irq_fresh(0)); /* the tests that follow know no interrupt */
   return 0;
}
#endif
