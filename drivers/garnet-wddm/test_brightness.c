/* Real WDK callbacks, fake registry and frame-synchronous LP transport. */
#include <ntddk.h>
#include <initguid.h>
#include <dispmprt.h>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
static ULONG saved, type, bytes, writes, frames, fail_at, outcome, last, limit, finished;
static int locked, bad, ready, deny, cleanup_error;
static NTSTATUS read_value(PKEY_VALUE_PARTIAL_INFORMATION v)
{
   v->Type = type;
   v->DataLength = bytes;
   RtlCopyMemory(v->Data, &saved, sizeof(saved));
   return STATUS_SUCCESS;
}
static NTSTATUS save(ULONG t, ULONG *p, ULONG n)
{
   if (!locked || t != REG_DWORD || n != 4) bad++;
   if (deny) return STATUS_ACCESS_DENIED;
   writes++; saved = *p;
   return STATUS_SUCCESS;
}
static int priority=8, worker;
#undef KeGetCurrentThread
#define KeGetCurrentThread() ((PKTHREAD)0)
static KPRIORITY set_priority(KPRIORITY p) {
   KPRIORITY old=priority;
   if (!worker || !locked) bad++;
   priority=p;
   return old;
}
#define KeSetPriorityThread(t,p) set_priority(p)
#define KeInitializeMutex(m,l) ((void)(m))
#define KeWaitForSingleObject(m,...) ((void)(m), bad += locked++)
#define KeReleaseMutex(m,w) ((void)(m), bad += --locked)
#define IoOpenDeviceRegistryKey(p,f,a,k) ((void)(p), *(k)=(HANDLE)1, STATUS_SUCCESS)
#define ZwClose(k) ((void)(k))
#define ZwQueryValueKey(k,n,t,b,s,r) ((void)(n),(void)(r),read_value((PKEY_VALUE_PARTIAL_INFORMATION)(b)))
#define ZwSetValueKey(k,n,i,t,d,s) ((void)(n),save(t,d,s))
#include "brightness.c"
int panel_ready(void) { if (!locked) bad++; return ready; }
unsigned panel_lp(ULONG header, ULONG data, unsigned ms)
{
   if (priority!=8) bad++;
   bl_boost();
   if (priority!=(worker ? LOW_REALTIME_PRIORITY : 8)) bad++;
   bl_restore();
   if (priority!=8) bad++;
   if (!locked || header != 0xc0390003 || (data & 0xff0000ff) != 0xff000051) bad++;
   last = (data & 0xff00) | ((data >> 16) & 255);
   if (last < 52 || last > 2047) bad++;
   limit = ms;
   return ++frames == fail_at ? outcome : BL_DONE;
}
int panel_finish(void) { if (!locked) bad++; finished++; return !cleanup_error; }
int test(void)
{
   DXGK_BRIGHTNESS_INTERFACE i = {0};
   QUERY_INTERFACE q = {0};
   q.Interface = (PINTERFACE)&i;
   q.InterfaceType = &GUID_DEVINTERFACE_BRIGHTNESS;
   q.Size = sizeof(i); q.Version = 1;
   type = REG_DWORD; bytes = 4; saved = 50;
   bl_init(NULL);
#ifdef GW_PANEL_ONCE
   ready=1; bl_start(); bl_start();
   CHECK(frames==1 && last==52 && finished==1 && !writes);
   CHECK(QueryInterface(NULL,&q)==STATUS_NOT_SUPPORTED);
   CHECK(!NT_SUCCESS(bl_set(NULL,2)) && frames==1);
   return 0;
#endif
   bl_start();
   CHECK(!frames && QueryInterface(NULL,&q) == STATUS_NOT_SUPPORTED);
   ready = 1; bl_start();
   CHECK(frames == 1 && last == 551 && !writes && limit == 200);
   q.Version = 2; CHECK(!NT_SUCCESS(QueryInterface(NULL,&q)));
   q.Version = 1; q.Size--; CHECK(!NT_SUCCESS(QueryInterface(NULL,&q)));
   q.Size++; q.InterfaceType = &GUID_DEVINTERFACE_BRIGHTNESS_2;
   CHECK(!NT_SUCCESS(QueryInterface(NULL,&q)));
   q.InterfaceType = &GUID_DEVINTERFACE_BRIGHTNESS;
   CHECK(QueryInterface(NULL,&q) == STATUS_SUCCESS && i.Size == sizeof(i) && i.Version == 1);
   UCHAR levels[102]={0}, n=0, p=0;
   CHECK(i.GetPossibleBrightness(i.Context,100,&n,levels)==STATUS_BUFFER_TOO_SMALL && !levels[1]);
   CHECK(!i.GetPossibleBrightness(i.Context,102,&n,levels) && n==101 && !levels[101]);
   for (unsigned j=0;j<=100;j++) CHECK(levels[j]==j);
   CHECK(!i.GetBrightness(i.Context,&p) && p==50);
   CHECK(!i.SetBrightness(i.Context,50) && !writes && frames==1);
   CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,101)) && frames==1);
   CHECK(!i.SetBrightness(i.Context,100) && frames==5 && last==2047 && saved==100 && writes==1);
   CHECK(!i.SetBrightness(i.Context,0) && frames==9 && last==52 && saved==0 && writes==2);
   deny=1; CHECK(i.SetBrightness(i.Context,1)==STATUS_ACCESS_DENIED && !saved && last==52);
   deny=0; CHECK(!i.SetBrightness(i.Context,1) && frames==10 && saved==1);
   bl_power(0,0); CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,20)) && frames==10);
   bl_power(0,1); CHECK(!i.SetBrightness(i.Context,2) && frames==11);
   bl_stop(); CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,9)) && frames==11);
   i.InterfaceDereference(i.Context);
   for (unsigned j=0;j<3;j++) {
      saved=j==0?101:55; type=j==1?REG_BINARY:REG_DWORD; bytes=j==2?1:4;
      bl_init(NULL); bl_start(); CHECK(last==311); bl_stop();
   }
   for (unsigned flags=0;flags<32;flags++) {
      if (flags==BL_DONE) continue;
      bl_init(NULL); bl_start(); CHECK(!QueryInterface(NULL,&q));
      fail_at=frames+2; outcome=flags;
      ULONG prior=writes, clean=finished;
      CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,100)) && frames==fail_at && finished==clean+1);
      CHECK(!i.GetBrightness(i.Context,&p) && p==52 && writes==prior);
      bl_power(0,0); bl_power(0,1); bl_start();
      CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,10)) && frames==fail_at && writes==prior);
      i.InterfaceDereference(i.Context);
   }
   bl_init(NULL); bl_start(); CHECK(!QueryInterface(NULL,&q));
   fail_at=frames+1; outcome=BL_LATE; /* no fault: the next change works */
   CHECK(!i.SetBrightness(i.Context,100) && !B.failed && !i.SetBrightness(i.Context,100) && last==2047);
   i.InterfaceDereference(i.Context);
   CHECK(priority==8);
   fail_at=frames+1; saved=40; bytes=4;
   bl_init(NULL); bl_start();
   CHECK(!B.valid && !QueryInterface(NULL,&q));
   ULONG prior=writes;
   worker=1; bl_retry(); worker=0;
   CHECK(!i.GetBrightness(i.Context,&p) && p==40 && writes==prior);
   fail_at=frames+2;
   CHECK(!i.SetBrightness(i.Context,100) && saved==40); /* accepted: an error makes Windows go back to the level before */
   CHECK(!i.GetBrightness(i.Context,&p) && p==100 && B.current==55);
   bl_power(0,0);
   worker=1; bl_retry(); worker=0;
   CHECK(frames==fail_at && saved==40);
   bl_power(0,1);
   worker=1; bl_retry(); bl_retry(); worker=0;
   CHECK(frames==fail_at+1 && last==2047 && saved==100 && writes==prior+1);
   fail_at=frames+1;
   CHECK(!i.SetBrightness(i.Context,0) && !i.SetBrightness(i.Context,90));
   worker=1; bl_retry(); worker=0;
   CHECK(!i.GetBrightness(i.Context,&p) && p==90 && saved==90);
   fail_at=frames+1;
   CHECK(!i.SetBrightness(i.Context,0));
   bl_stop();
   worker=1; bl_retry(); worker=0;
   CHECK(frames==fail_at && priority==8);
   i.InterfaceDereference(i.Context);
   bl_init(NULL); bl_start(); CHECK(!QueryInterface(NULL,&q));
   fail_at=frames+1; outcome=BL_LATE;
   CHECK(!i.SetBrightness(i.Context,0));
   fail_at++; outcome=BL_ERROR;
   worker=1; bl_retry(); bl_retry(); worker=0;
   CHECK(B.failed && frames==fail_at && saved==90 && priority==8);
   i.InterfaceDereference(i.Context);
   bl_init(NULL); bl_start(); CHECK(!QueryInterface(NULL,&q));
   bl_power(DISPLAY_ADAPTER_HW_ID,0); bl_power(0,1);
   CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,30)));
   bl_power(DISPLAY_ADAPTER_HW_ID,1);
   cleanup_error=1;
   ULONG before=frames;
   CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,30)) && frames==before+1);
   CHECK(!NT_SUCCESS(i.SetBrightness(i.Context,30)) && frames==before+1);
   i.InterfaceDereference(i.Context);
   CHECK(!B.refs && !bad && !locked);
   return 0;
}
