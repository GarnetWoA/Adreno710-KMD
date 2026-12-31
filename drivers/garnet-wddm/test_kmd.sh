#!/bin/bash
# kmd.c with the WDK headers, built as x64 code and called on the host. A kernel import that is reached crashes the test.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=$D/../../tools/kmdf_toolchain/wdk/c
S=$D/../../tools/kmdf_toolchain/sdk/c
K=10.0.26100.0
O=$(mktemp -d "${TMPDIR:-/tmp/opencode}"/gwkmd.XXXXXX)
trap 'rm -rf "$O"' EXIT
source "$D/par.sh"
cat >"$O/load.c" <<'C'
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
static uint8_t f[1 << 22];
int main(int n, char **v)
{
   FILE *in = fopen(v[n - 1], "rb");
   if (!in || !fread(f, 1, sizeof(f), in)) return 2;
   uint8_t *h = f + *(uint32_t *)(f + 60), *o = h + 24, *s = o + *(uint16_t *)(h + 20);
   uint64_t base = *(uint64_t *)(o + 24);
   uint8_t *m = mmap((void *)base, *(uint32_t *)(o + 56), 7, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
   if (m != (void *)base) return 3;
   for (int i = 0; i < *(uint16_t *)(h + 6); i++, s += 40)
      memcpy(m + *(uint32_t *)(s + 12), f + *(uint32_t *)(s + 20), *(uint32_t *)(s + 16));
   int line = ((int(__attribute__((ms_abi)) *)(void))(m + *(uint32_t *)(o + 16)))();
   if (line) printf("line %d failed\n", line);
   return line ? 1 : 0;
}
C
clang -O1 -w "$O/load.c" -o "$O/load"
T=test_kmd.c X=()
build() { # directory that holds kmd.c, output
   local o=() f
   clang-cl --target=x86_64-pc-windows-msvc /kernel /nologo /c /O1 /Gy /GS- /W4 /WX /std:c11 -Wno-unused-command-line-argument -Wno-unused-function \
      /D_AMD64_ /D_WIN64 /D_M_AMD64=100 /D_KERNEL_MODE_ /DNT_TARGET_VERSION=0x0A00 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 \
      /DDXGKDDI_INTERFACE_VERSION=0xC004 /DHW_MINIPORT "${X[@]}" "/I$1" "/I$D" \
      /imsvc "$W/Include/$K/km/crt" /imsvc "$W/Include/$K/km" /imsvc "$S/Include/$K/shared" /imsvc "$W/Include/$K/shared" /Fo"$O/t.obj" "$1/$T"
   printf 'void *memset(void *d,int c,unsigned long long n){char *p=d;while(n--)*p++=(char)c;return d;}\nvoid *memcpy(void *d,const void *s,unsigned long long n){char *p=d;const char *q=s;while(n--)*p++=*q++;return d;}\n' >"$O/rt.c"
   clang-cl --target=x86_64-pc-windows-msvc /nologo /c /O1 /GS- /clang:-fno-builtin -w /Fo"$O/rt.obj" "$O/rt.c"
   cat >>"$O/rt.c" <<'C'
#define IMPORT(name, stub) extern int stub(); void *__imp_##name = (void *)stub;
IMPORT(ExAllocatePool2, stub_alloc) IMPORT(ExFreePoolWithTag, stub_free) IMPORT(KeInitializeEvent, stub_event) IMPORT(KeInitializeSpinLock, stub_nothing)
IMPORT(ExAcquireFastMutex, stub_nothing) IMPORT(ExReleaseFastMutex, stub_nothing)
IMPORT(KeAcquireSpinLockAtDpcLevel, stub_nothing) IMPORT(KeReleaseSpinLockFromDpcLevel, stub_nothing)
IMPORT(MmMapLockedPagesSpecifyCache, stub_map) IMPORT(MmUnmapLockedPages, stub_unmap) IMPORT(MmUnmapIoSpace, stub_unmap_io) IMPORT(KeDelayExecutionThread, stub_delay) IMPORT(ExAllocateTimer, stub_notimer)
IMPORT(ZwOpenKey, stub_open) IMPORT(ZwSetValueKey, stub_set) IMPORT(ZwFlushKey, stub_flush) IMPORT(ZwClose, stub_close)
IMPORT(KeAcquireSpinLockRaiseToDpc, stub_raise) IMPORT(KeReleaseSpinLock, stub_nothing)
IMPORT(ExSetTimer, stub_timer) IMPORT(KeWaitForSingleObject, stub_wait) IMPORT(KeSetEvent, stub_nothing) IMPORT(ObfDereferenceObject, stub_nothing)
C
   clang-cl --target=x86_64-pc-windows-msvc /nologo /c /O1 /GS- /clang:-fno-builtin -w /Fo"$O/rt.obj" "$O/rt.c"
   local part=exec
   if [ $T = test_full.c ]; then part=display; fi
   if [ $T = test_full.c ]; then # ex_submit for the paging test; ex_request and ex_cancel_copy stay the test's own
      clang-cl --target=x86_64-pc-windows-msvc /nologo /c /O1 /Gy /GS- /D_AMD64_ /DGW_DISPLAY /Dex_request=ex_request_real /Dex_cancel_copy=ex_cancel_copy_real -w "/I$D" /imsvc "$W/Include/$K/km/crt" /imsvc "$S/Include/$K/shared" /Fo"$O/ex.obj" "$D/exec.c"
      o+=("$O/ex.obj")
   fi
   for f in "$part" mmu ../garnet-gpu/core; do clang-cl --target=x86_64-pc-windows-msvc /nologo /c /O1 /GS- /D_AMD64_ -w "${X[@]}" "/I$D" /imsvc "$W/Include/$K/km/crt" /imsvc "$S/Include/$K/shared" /Fo"$O/${f##*/}.obj" "$D/$f.c"; o+=("$O/${f##*/}.obj"); done
   lld-link /nologo /dll /entry:test /nodefaultlib /subsystem:native /opt:ref /force:unresolved /base:0x10000000 /fixed /dynamicbase:no /out:"$2" "$O/t.obj" "$O/rt.obj" "${o[@]}" 2>"$O/link.txt"
}
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
mutant() { [ -n "${BASE:-}" ] || par mutant1 "$@"; } # BASE=1: only the unchanged code, about seconds: test.sh runs it first
mutant1() { # name, sed expression, file (kmd.c)
   local w=${3:-kmd.c}
   rm -rf "$O/src"; mkdir -p "$O/src"; cp "$D/$T" "$D/kmd.c" "$D/vidpn.c" "$O/src/"; cp "$D/test_stubs.h" "$O/src/"
   if [[ $w == flip_trial.h || $w == flip.h || $w == flip_swap.h || $w == vsync_irq.h ]]; then cp "$D/refresh_thread.h" "$O/src/"; fi
   if [[ $w == refresh.h || $w == flip_swap.h ]]; then cp "$D/refresh_fake.h" "$O/src/"; fi
   sed "$2" "$D/$w" >"$O/src/$w"
   sed -i "s,\"../garnet-,\"$D/../garnet-," "$O/src/$w"
   sed "s,\"../garnet-,\"$D/../garnet-," "$D/$w" | cmp -s - "$O/src/$w" && { echo "mutant '$1' did not apply"; exit 1; }
   build "$O/src" "$O/bad.dll"
   local r=0; "$P/load" "$O/bad.dll" >"$O/out" || r=$?
   [ "$r" = 1 ] || { echo "mutant '$1' not caught cleanly (rc $r)"; exit 1; }
   echo "mutant '$1' caught: $(cat "$O/out")"
}
mutant 'live PTE released on timeout' '/note(L_WAIT_EXPIRED/a\         return;'
mutant 'clock question looks like a hang' 's/note(L_CALL, 6, 0, 0);/note(L_CALL, 5, 0, 0);/'
mutant 'physical adapter handle missing' '/o->DxgkPhysicalAdapterHandle = /d'
mutant 'local memory group empty' 's/Flags.LocalBudgetGroup = 1;/Flags.NonLocalBudgetGroup = 1;/'
mutant 'live entry changed under a hung job' 's/ex_abandon(&A.ex, job);/return;/'
mutant 'odd entry not logged' '/note(L_PTE_ODD/d'
mutant 'errors lost when the log is full' 's/journal_next >= LOG_ROUTINE \&\& (/journal_next >= 2 * LOG_MAX \&\& (/'

mutant 'surface not validated' 's/if (!gs_valid(data, bytes, s))/if (bytes != sizeof(*s) || !data || !memcpy(s, data, bytes))/'
mutant 'cache attribute overridden' 's/o->FlagsWddm2.Cached = in.flags & GW_CACHED;/o->FlagsWddm2.Cached = 1;/'
mutant 'second device accepted' 's/      return STATUS_DEVICE_ALREADY_ATTACHED;/      ;/'
T=test_full.c X=(/DGW_DISPLAY /DGW_TSENS)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
X+=(/DGW_DDR_VOTE)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
echo "DDR VOTE PASS"
mutant 'vote: value of an earlier start obeyed' 's/if (!ddr.primed)/if (0)/'
mutant 'normal state ended by the guard' '/^static void ddr_guard/,/^}/s/if (hw_ddr_high())/if (hw_ddr.set != 2)/'
mutant 'normal state logged' '/^static void ddr_log/,/^}/s/^   if (!hw_meter \&\& hw_ddr.result .*/   if (0)/'
mutant 'failed vote of the normal state hidden' 's/if (!hw_meter \&\& hw_ddr.result == HW_DDR_ACK \&\& /if (!hw_meter \&\& /'
mutant 'normal state measured' 's/^   hw_meter = index != 2;/   hw_meter = 1;/'
mutant 'normal state blocks every trial' 's/hw_ddr.set == 5) \/\* no longer/hw_ddr.set >= 5) \/* no longer/'
mutant 'shown clock: always 345 MHz' 's/level == HW_295 ? 295 : //'
mutant 'shown clock: no 500 MHz' 's/level == 5 ? 500 : //'
mutant 'shown clock: a guess for an unknown level' 's/mhz = !level || /mhz = /'
mutant 'shown clock: a guess after a failed vote' 's/ || (level == HW_295 \&\& hw_ddr.result == HW_DDR_FAILED)//'
mutant 'shown clock: runs without power' 's/ || hw_stopped.result == HW_STOP_OFF ? 0/ ? 0/'
mutant 'shown clock: above its maximum' '/o->MaxFrequency = max(/d'
mutant 'turned primary described as not turned' 's/a->Rotation = s->rotation ? .*/a->Rotation = D3DDDI_ROTATION_IDENTITY;/' vidpn.c
mutant 'vote: any index' 's/want >= 3 \&\& want <= 5/want >= 3/'
mutant 'vote: no time limit' 's/ \&\& seconds <= (want == 5 ? 60u : 600u)//'
mutant 'vote: 500 MHz for ten minutes' 's/(want == 5 ? 60u : 600u)/600u/'
mutant 'vote: no time at all' 's/ \&\& seconds >= 1//'
mutant 'vote: never over' 's/at >= ddr.until/0/'
mutant 'vote: heat ignored' 's/>= DDR_HOT/>= 9 * DDR_HOT/'
mutant 'vote: deleted key keeps it' '/^static uint32_t ddr_poll/,/^}/s/^      raw = 2;/      raw = ddr.raw;/'
mutant 'vote: high with the panel off' 's/(t <= 0 || t >= DDR_HOT)/(t >= DDR_HOT)/'
mutant 'guard: waiting raise kept' '/^static void ddr_guard/,/^}/s/ex_unvote(&A.ex);/;/'
mutant 'guard: waits for the logger' '/^static void ddr_guard/,/^}/s/ex_vote(&A.ex, 2);/;/'
mutant 'guard: old temperature trusted' 's/ddr_age(at) <= DDR_OLD/1/'
mutant 'guard: time over ignored' 's/ \&\& at < ddr.until;/;/'
mutant 'guard: raise survives a reset' 's/^   ddr.until = 0;$/   ;/'
mutant 'guard: reset during a poll unseen' 's/^   ex_vote_over(&A.ex);.*/   ex_vote(\&A.ex, 2);/'
mutant 'guard: reset looked for too late' '/^static uint32_t ddr_poll/,/^}/{s/^   ddr.polled = .*/   ;/;s/^   uint64_t at = KeQueryInterruptTime();$/&\n   ddr.polled = ex_vote_seen(\&A.ex);/}'
mutant 'guard: late raise not looked at again' 's/ex_raise(&A.ex, ddr_ok() ? vote : 2, ddr.polled)/ex_vote(\&A.ex, vote)/'
mutant 'guard: reading not dated' 's/InterlockedExchange64(&T.at, .*/;/'
mutant 'guard: heat ignored' 's/t >= DDR_STOP ? 5/0 ? 5/'
mutant 'guard: no reading ignored' 's/> DDR_STALE ? 6/> 100ull * DDR_STALE ? 6/'
mutant 'guard: stops the normal level' 's/if (!hw_ddr_high() || ddr.guarded)/if (ddr.guarded)/'
mutant 'guard: unknown level trusted' 's/if (!hw_ddr_high() ||/if (hw_ddr.set < 3 ||/'
mutant 'guard: repeated' '/^static void ddr_guard/,/^}/s/ddr.guarded = 1;/;/'
mutant 'stop test without its switch' 's/ \&\& on <= 2 ? (int)on : 0;/ ? 1 : 0;/'
mutant 'stop test: job without being asked' 's/if (test == 2) {/if (test) {/'
mutant 'stop test: no job' 's/int live = hw_hang(&A.hw);/int live = 1;/'
mutant 'vote: answer not logged' '/note(L_DISPLAY, 58/d'
mutant 'vote: 500 MHz renewed' 's/if (ddr.index >= 5 || hw_ddr.set == 5)/if (0)/'
mutant 'vote: 500 MHz replaced before its end' 's/if (ddr.index >= 5 || hw_ddr.set == 5)/if (ddr.index >= 5)/'
mutant 'vote: 295 MHz replaced by a higher level' 's/if (ddr.index >= 5 || hw_ddr.set == 5)/if (ddr.index == 5 || hw_ddr.set == 5)/'
mutant 'vote: 295 MHz for any time' 's/ \&\& seconds == 10) ||/) ||/'
mutant 'vote: dynamic clock for any time' 's/want == EX_AUTO \&\& seconds >= 1 \&\& seconds <= 60/want == EX_AUTO/'
mutant 'vote: dynamic clock refused' 's/want == EX_AUTO \&\&/0 \&\&/'
mutant 'guard: endless job keeps the level' 's/ddr.due \&\& at - ddr.due > DDR_LATE ? 7 : 0/0/'
mutant 'guard: old end kept' 's/ddr.due = ddr.guarded = 0;/ddr.guarded = 0;/'
mutant 'guard: off after a reset' 's/ddr.due = ddr.guarded = 0;/ddr.due = 0;/'
mutant 'guard: end forgotten when it cools down' 's/^   else if (!ddr.due .*/   else if (ddr_ok()) ddr.due = 0; else if (!ddr.due)/'
mutant 'clock: read during a reset' 's/^   if (A.ex.resetting) .*/   if (0)/'
mutant 'clock: logged at every step' 's/measured_at >= 10000000/measured_at >= 0/'
mutant 'clock: old samples logged again' 's/hw_clock.samples != measured \&\&/hw_clock.samples + 1 != measured \&\&/'
X=(/DGW_DISPLAY)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
v() { mutant "$1" "$2" vidpn.c; }
mutant 'dump past its buffer' 's/hw_dump((char \*)a->pBuffer + n, size - n)/hw_dump((char *)a->pBuffer + n, size)/'
mutant 'dump names a finished job' 's/if (x->running \&\& x->ibs)/if (x->ibs)/'
mutant 'dump takes the look of an older job' 's/A.hw.job.ibs \&\& A.hw.job.fence == e->fence/A.hw.job.ibs/'
mutant 'dump keeps the start of the log' 's/\&journal.e\[end - n\]/\&journal.e[0]/'
mutant 'destroy calls NULL MPO3' 's/SET(SetVidPnSourceAddressWithMultiPlaneOverlay3);//'
mutant 'NULL visibility callback' 's/SET(SetVidPnSourceVisibility);//'
v 'no EDID at boot' 's/D.no_edid = NT_SUCCESS(status) \&\&/D.no_edid = !NT_SUCCESS(status) ||/'
v 'MPO3 disable without ID hides a pending flip' '/^static NTSTATUS SetVidPnSourceAddressWithMultiPlaneOverlay3/,/^}/s/if (p->PresentId)/if (1)/'
v 'MPO3 disable loses ID' '/^static NTSTATUS SetVidPnSourceAddressWithMultiPlaneOverlay3/,/^}/s/D.dp.want.present = p->PresentId;//'
v 'adapter mask not declared' 's/^   d.Flags.ValidPhysicalAdapterMask = 1;/   ;/'
v 'odd flips flood the journal' 's/if (odd \& ~InterlockedOr(\&D.odd_flips, odd))/if (odd)/'
v 'partial destination unseen' 's/^   const RECT \*r\[\] = .*/   const RECT *r[] = {\&p->PlaneAttributes.SrcRect}, *part = r[0];/'
v 'second plane unseen' 's/LONG odd = a->PlaneCount > 1;/LONG odd = a->PlaneCount > 9;/'
v 'immediate flip unseen' 's/^         odd |= 4;/         ;/'
v 'MPO3 loses ID' 's/primary_flip(&f, p->PresentId)/primary_flip(\&f, 0)/'
v 'MPO3 reports legacy VSync' 's/d.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;/d.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;/'
mutant 'Present submit read as an IB list' 's/(((a)->Flags.Present || (a)->Flags.Flip)/(((a)->Flags.Flip)/'
mutant 'resubmission flag lost' 's/progress->value, a->Flags.Resubmission/progress->value, 0/'
mutant 'early signal invisible' '/note(L_UNEXPECTED, 15,/s/15,/7,/'
mutant 'replay reported as preemption' 's/what != EX_PREEMPTED/what == EX_COMPLETED/'
mutant 'replay invisible' '/note(L_UNEXPECTED, 16,/s/16,/7,/'
v 'stale magic kept' 's/\*(uint32_t \*)a->pDmaBufferPrivateData = 0;/;/'
v 'wait is an absolute time' 's/-10000000ll \/ DP_HZ/-10000000 \/ DP_HZ/'
v 'slow copy ends GPU copies' 's/if (!ok \&\& (hw_fault.count/if ((hw_fault.count/'
v 'hidden source logged as a failure' 's/int on = D.dp.visible \&\& D.dp.active;/int on = 1;/'
v 'visible failure not logged' 's/int on = D.dp.visible \&\& D.dp.active;/int on = 0;/'
v 'CPU timing dropped' 's/s->total += ticks;/;/'
v 'claimed copy released on timeout' 's/if (result == STATUS_TIMEOUT)$/if (0)/'
v 'unmap allowed during copy' 's/ExAcquireFastMutexUnsafe(&D.pages);/;/'
mutant 'second start takes the screen' 's/^   if (r != HW_OK) {$/   if (0) {/'
mutant 'GPU taken over and left running' 's/^   A.started = warm;/   ;/'
v 'no framebuffer accepted' 's/if (!dp_fb_ok(D.post.Width, D.post.Height, D.post.Pitch) || .*/if (/'
v 'mode set leaked' '/^static NTSTATUS pinned_source/,/^}/s/v->pfnReleaseSourceModeSet(vidpn, set);/;/'
v 'path leaked' '/^static void close_vidpn/,/^}/s/n->ti->pfnReleasePathInfo(n->t, n->path);/;/'
v 'pivot changed' 's/a->EnumPivotType != D3DKMDT_EPT_VIDPNSOURCE \&\& //'
v 'pinned mode replaced' 's/ \&\& !n.source_pinned)/)/'
v 'known mode is an error' 's/if (NT_SUCCESS(s) || s == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)/if (NT_SUCCESS(s))/'
v 'pinned source not judged' 's/s = source_ok(m) ? .*/s = STATUS_SUCCESS;/'
v 'pinned target not judged' 's/s = target_ok(m) ? .*/s = STATUS_SUCCESS;/'
v 'path not judged' 's/if (!path_ok(n->path))/if (0)/'
v 'path update not judged' 's/if (!path_ok(p))/if (0)/'
v 'half a mode committed' 's/if (NT_SUCCESS(s) \&\& on \&\& (.*/if (0)/'
v 'power off keeps the picture' 's/ \&\& !a->Flags.PathPoweredOff//'
v 'commit does not end scanout' 's/^      dp_active(&D.dp, on);/      dp_active(\&D.dp, 1);/'
v 'MDL offset ignored' 's/ + a->MapApertureSegment.MdlOffset;/;/'
v 'pages not locked' 's/D.scratch->MdlFlags |= MDL_PAGES_LOCKED;/;/'
v 'mapping without owner' 's/map \&\& al ? al->stamp : 0, \&primary/1, \&primary/'
v 'same stamp after unmap' 's/^      al->stamp = new_stamp(); .*/      ;/'
v 'unmap keeps the image' 's/^      dp_forget(&D.dp, .*/      ;/'
v 'destroyed primary stays known' 's/^         D.primaries\[i\] = NULL;/         ;/'
v 'destroyed image kept' 's/^   dp_drop(&D.dp, al->stamp);/   ;/'
v 'cache attribute guessed' 's/MmWriteCombined/MmCached/'
v 'failure logged each time' 's/D.failed_at != want->address \&\& D.failures/D.failures/'
v 'screen taken before the test' 's/^   int ran = 0;/   int ran = 0; A.dxgk.DxgkCbAcquirePostDisplayOwnership(A.dxgk.DeviceHandle, \&D.post);/'
v 'flip not bound at a destroy' 's/^      bind_flip(); .*/      ;/'
v 'disconnect keeps the image' 's/^         dp_drop(&D.dp, 0);.*/         ;/'
v 'power off drops the image' 's/if (!n.paths) {/if (!on) {/'
v 'synchronization not tried' 's/if (!NT_SUCCESS(s) || !ran || !told) {/if (0) {/'
v 'synchronization failure ignored' 's/if (!NT_SUCCESS(s) \&\& D.sync_errors++ < 16)/if (0)/'
mutant 'copies during a GPU reset' 's/^      display_hold(1);/      ;/'
mutant 'no picture after a GPU reset' 's/^   display_hold(0);/   ;/'
v 'release names no target' 's/^   info->TargetId = target;.*/   UNREFERENCED_PARAMETER(target);/'
v 'release leaves the picture' '/^static void display_stop/,/^}/s/^      black();.*/      ;/'
v 'black before the last copy' '/^static void display_stop/,/^}/{s/^   display_quiesce();/   if (D.fb.map) black(); display_quiesce();/;s/^      black();.*/      ;/}'
v 'stop screen shared' 's/^   D.dp.running = 0; .*/   ;/'
v 'multipass offset lost' 's/a->MultipassOffset = base + done;/;/'
v 'sub rectangle not clipped' 's/if (r.left < a->DstRect.left || /if (/'
v 'scaling ignored' 's/a->SrcRect.right - a->SrcRect.left != a->DstRect.right - a->DstRect.left || //'
mutant 'primary not checked for the screen' 's/return dp_primary_ok(s, &D.fb);/return 1;/'
mutant 'finished job not shown' 's/^      display_damage();/      (void)0;/'
mutant 'panel off ends the GPU' 's/if (uid != DISPLAY_ADAPTER_HW_ID)/if (0)/'
mutant 'display runs without power' 's/^      display_quiesce();/      ;/'
mutant 'cached primary' 's/surface.flags &= ~GW_CACHED;/;/'
mutant 'primary not mapped' 's/o->FlagsWddm2.AccessedPhysically = 1;/;/'
v 'EDID checksum broken' 's/0x1e, 0x54, 0x10/0x1e, 0x54, 0x11/'
v 'EDID on another panel' 's/if (!d || !panel_ok())/if (!d)/'
v 'mode missing blanking' 's/TotalSize.cx=1300/TotalSize.cx=1220/'
v 'short primary accepted after queue' 's/if (al \&\& dp_primary_ok(\&al->surface, \&D.fb))/if (al)/'
v 'bad ramp costs the mode' 's/return !p->VidPnSourceId/return valid_ramp(\&p->GammaRamp) \&\& !p->VidPnSourceId/'
v 'ramps flood the journal' 's/D.ramps_logged < 32/1/'
mutant 'last pixels of a row lost' 's/memcpy(d+x,part,n\*4)/memcpy(d,part,n*4)/' colour.c
v 'colour update lost' '/^static int apply_ramp/,/^}/s/dp_damage(&D.dp);/;/'
v 'mode reset lost' 's/if (on) apply_ramp.*/;/'
mutant 'matrix cap absent' 's/Transform_Matrix_V2 = 1/Transform_Matrix_V2 = 0/'
mutant 'RGB channels swapped' 's/l->Red\[j\]/l->Blue[j]/' colour.c
mutant 'matrix offset lost' 's/if (!k) val/if (0) val/' colour.c
mutant 'V2 no-change cleared' 's/!s->v2 || v->StageControlColorMatrix3x3/1/' colour.c
mutant 'CPU copy at high priority' 's/KPRIORITY before = KeSetPriorityThread(KeGetCurrentThread(), 8 .*/KPRIORITY before = 16;/' vidpn.c
mutant 'priority stays low' 's/^      KeSetPriorityThread(KeGetCurrentThread(), before);/      (void)before;/' vidpn.c
# Lower desktop sizes (GW_SCALED): off unless built with it.
X=(/DGW_DISPLAY /DGW_SCALED '/DDP_SIZES={30,12},{20,8}')
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
v 'small size on a 1:1 path' 's/return source <= 1 || scaling != D3DKMDT_VPPS_IDENTITY;/return source < 100 || scaling;/'
v 'one size listed' 's/for (unsigned size = 0; dp_size(&D.fb, size, &w, &h) \&\& pair_ok/for (unsigned size = 0; !size \&\& dp_size(\&D.fb, size, \&w, \&h) \&\& pair_ok/'
v 'stretch not offered' 's/ScalingSupport.Stretched = 1; .*/ScalingSupport.Stretched = 0;/'
v 'stretch works at the panel size, not offered' 's/ScalingSupport.Stretched = 1; .*/ScalingSupport.Stretched = n.source_pinned != 1;/'
v 'small flip logged as partial' 's/|| (al \&\& r->right/|| (0 \&\& al \&\& r->right/'
v '1:1 offered for a small size' 's/ScalingSupport.Identity = n.source_pinned <= 1;/ScalingSupport.Identity = 1;/'
v 'visible part not judged' 's/ \&\& g->VisibleRegionSize.cx == w//'
v 'small primary not stretched' 's/int scaled = dp_scale(&scale, &D.fb, &i);/int scaled = 0; scale.colour = 0;/'
v 'GPU ignores the size' 's/scaled ? &scale : NULL);$/NULL);/'
v 'night light lost on a small size' 's/scale.colour = D.colour.active;/scale.colour = 0;/'
v 'tables read without a transform' 's/colour_blit(D.colour.active ? &D.colour.tables : NULL,/colour_blit(\&D.colour.tables,/'
v 'scaler not reported' 's/DriverScaling = n.source_pinned > 1;/DriverScaling = 0;/'
T=test_brightness.c X=(/DGW_DISPLAY /DGW_BRIGHTNESS)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
b() { mutant "$1" "$2" brightness.c; }
b 'late level reported as an error' 's/^            s=STATUS_SUCCESS;/            ;/'
b 'pending level not reported' 's/B.retry ? B.retry-1 : B.current/B.current/'
b 'wrong GUID version' 's/q->Version != DXGK_BRIGHTNESS_INTERFACE_VERSION_1/0/'
b 'startup send unlocked' '/^static void bl_start/,/^}/s/bl_\(un\)\?lock();/;/'
b 'brightness ramp unlocked' '/^static NTSTATUS bl_set/,/^}/s/bl_\(un\)\?lock();/;/'
b 'short interface overwritten' 's/q->Size < sizeof(DXGK_BRIGHTNESS_INTERFACE)/0/'
b 'short level buffer' 's/size < 101/size < 100/'
b 'bad registry type' 's/v->Type != REG_DWORD || //'
b 'bad registry length' 's/ || v->DataLength != sizeof(\*value)//'
b 'out of range restore' 's/if (\*value > 100)/if (0)/'
b 'no smoothing' 's/int i = 1/int i = 4/'
b 'power guard missing' 's/ \&\& !B.off//g'
b 'unsafe shutdown' 's/B.stopped = 1;/B.stopped = 0;/'
b 'ignore FIFO residue' 's/result != BL_DONE/(result \& ~BL_RESIDUE) != BL_DONE/'
b 'cleanup before idle' 's/result != BL_DONE || !panel_finish()/!panel_finish() || result != BL_DONE/'
b 'late send is a fault' 's/if (result == BL_LATE) return STATUS_DEVICE_BUSY;//'
b 'priority stays raised' 's/^   KeSetPriorityThread(KeGetCurrentThread(), B.before);/   ;/'
b 'send at normal priority' 's/, LOW_REALTIME_PRIORITY)/, 8)/'
b 'retry after trigger' 's/B.failed = 1;/B.failed = 0;/'
b 'persist partial ramp' 's/NT_SUCCESS(s) \&\& B.dirty/B.dirty/'
b 'bad LP deadline' 's/data, 200/data, 201/'
b 'wrong byte order' 's/(v \& 0xff00) | ((v \& 255) << 16)/(v << 8)/'
X+=(/DGW_PANEL_ONCE)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
b 'once publishes the slider' 's,B.stopped = 1; /\* No,/* No,'
b 'once sends another level' 's/bl_apply(0);/bl_apply(9);/'
echo "BRIGHTNESS PASS"
echo "KMD PASS"

# 90/120 Hz (PLAN.md): off unless built with GW_REFRESH. The default build must not contain it.
T=test_full.c X=(/DGW_DISPLAY /DGW_REFRESH /DGW_REFRESH_TEST /DGW_BRIGHTNESS)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
r() { mutant "$1" "$2" "${3:-vidpn.c}"; }
X+=(/DGW_SCALED '/DDP_SIZES={30,12},{20,8}')
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
r 'refused size moves the panel rate' 's/if (NT_SUCCESS(s) \&\& !pair_ok(n->source_pinned, .*/if (0)/'
X=(/DGW_DISPLAY /DGW_REFRESH /DGW_REFRESH_TEST /DGW_BRIGHTNESS /DGW_FLIP_PROBE)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
r 'pipe read before the log is saved' '/^static void fl_advance/,/^}/{0,/save_journal();/s/   save_journal();/   ;/}' refresh_thread.h
r 'pipe read although CTL0 names another' 's/if (result || fl_step==2)/if (fl_step==2)/' refresh_thread.h
r 'pipe read too early' 's/start>=fl_due/1/' refresh_thread.h
r 'pipe read again and again' 's/^      fl_step=3;/      fl_step=1;/' refresh_thread.h
X+=(/DGW_FLIP_TRIAL)
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
ft() { r "trial $1" "$2" "${3:-flip_trial.h}"; }
ft 'arm reused' 's/!ft_save(\&arm,0)/0/'
ft 'no phase 3 proof' 's/ft_get(\&state)!=399/0/'
ft 'no durable checkpoint' 's/!ft_save(\&state,phase\*100)/0/'
ft 'registry under lock' '/^   rf_lock();/a\   save_journal();'
ft 'result under lock' 's/ft_result(4,elapsed && ok);/rf_lock(); ft_result(4,elapsed \&\& ok); rf_unlock();/'
ft 'multi accepted' 's/0x170,0,1/0x170,1,1/' flip.h
ft 'multi not logged' 's/log(r\[j\].at,v,r\[j\].want);/if (r[j].at!=FL_VIG0+0x170) log(r[j].at,v,r[j].want);/' flip.h
ft 'old shadow rejected' 's/ \&\& src!=from//'
ft 'shadow not logged' 's/fl_note(FT_SRC,src,to);//'
ft 'wrong phase 3 target' 's/phase==3 ? FT_HOME : FT_SLOT/FT_SLOT/'
ft 'wrong tail' 's/0xb8ca0000u/0xb8cb0000u/'
ft 'short hold' 's/+2000000/+100000/'
ft 'no ticks during hold' 's/ft_due=rf_hw.us()+2000000;/ft_due=rf_hw.us()+2000000; rf_hw.delay(2000000);/'
ft 'missing band' 's/0xff00ffff/0xffff00ff/'
ft 'no return' 's/int ok=ft_at(FT_SLOT) .*;/int ok=1;/'
ft 'outward timeout strands tail' 's/if (!ok && phase==4) ft_rescue();/;/'
ft 'rescue requires CURRENT' 's/if (!pending) {/if (!pending \&\& ft_at(FT_SLOT)) {/'
ft 'rescue gives up before late clear' 's/pending!=1 ||/pending ||/'
ft 'rescue writes over pending flush' 's/if (!pending) {/if (pending<=1) {/'
ft 'lost request dropped' 's/ft_request=rf_publish();/rf_publish();/'
ft 'request under mutex' '/^   if (notify) rf_request();/d; /^   int notify=ft_request;/a\   if (notify) rf_request();' refresh_thread.h
ft 'late wake rejected' '/int expired=/a\      if (expired) return 0;'
ft 'no frame progress' 's/frame!=first \&\& //'
ft 'pending ignored' 's/ft_read(FT_FLUSH)==0 \&\& //'
ft 'current ignored' 's/ft_read(FT_CURRENT)==target \&\& //'
ft 'src ignored' 's/ft_read(FT_SRC)==target \&\& //'
ft 'pitch ignored' 's/ \&\& ft_read(FT_PITCH)==4880//'
ft 'deliberate bugcheck' '/ft_lost=1;/a\      KeBugCheckEx(1,0,0,0,0);'
ft 'gate reopened' 's/if (!ft_lost) return 1;/if (rf_busy) return 1;/' refresh_thread.h
ft 'lost survives start' 's/ft_lost=0;/;/' refresh_thread.h
ft 'stop restores rate after loss' 's/rf_panel.dead=rf_panel.disabled=1;/rf_panel.disabled=1;/'
ft 'copies stop after loss' 's/vsync(); dp_tick(\&D.dp);/vsync(); if (!ft_lost) dp_tick(\&D.dp);/' refresh_thread.h
ft 'power before home' '/^static void rf_power/,/^}/s/ft_return();/;/' refresh_thread.h
ft 'stop leaves tail' 's/if (ft_due) ft_end(0);/;/' refresh_thread.h
join
# flip-swap: each event against the pipe, then with the driver broken there.
for pipeline in '' /DGW_FLIP_PIPELINE /DGW_RAM_SCAN /DGW_REDIRECT; do
X=(/DGW_DISPLAY /DGW_REFRESH /DGW_REFRESH_TEST /DGW_BRIGHTNESS /DGW_FLIP_SWAP /DFS_WAIT_US=500000 /DGW_SCALED '/DDP_SIZES={1080,2400},{30,12}')
if [[ $pipeline ]]; then X+=("$pipeline"); fi
if [[ $pipeline == /DGW_REDIRECT ]]; then
   X+=(/DGW_FLIP_PIPELINE)
   build "$D" "$O/good.dll"
   "$O/load" "$O/good.dll"
   echo "REDIRECT PASS"
   Y=("${X[@]}"); X+=(/DGW_VSYNC_IRQ /DGW_WHY)
   build "$D" "$O/good.dll"
   "$O/load" "$O/good.dll"
   echo "VSYNC IRQ PASS"
   v() { mutant "$1" "$2" "${3:-vsync_irq.h}"; }
   v 'not masked when the lease ends' 's/if (!--vi.lease || vi.fault) vi_mask();/if (--vi.lease,vi.fault) vi_mask();/'
   v 'register before it is armed' 's/if (vi.live \&\& !vi_gates())/if (!vi_gates())/'
   v 'ISR without a clock check' 's/^   if (vi.live \&\& !vi_gates()).*/   ;/'
   v 'ISR with the gates that map' 's/if (vi.live \&\& !vi_gates())/if (vi.live \&\& !rf_hw.gates())/'
   v 'ISR calls dxgkrnl' 's/^         if (vi.stage==VI_ALWAYS) KeInsertQueueDpc(.*/         vsync();/'
   v 'bus clock not looked at' 's/if (j==8 ? v==~0u || !(v\&1) : /if (j<8 \&\& /'
   v 'clears every bit' 's/vi_wr(VP_CLEAR,VP_BIT)/vi_wr(VP_CLEAR,~0u)/'
   v 'enables another bit' 's/vi_wr(VP_EN,VP_BIT)/vi_wr(VP_EN,VP_BIT|1)/'
   v 'unclaimed entries without limit' 's/if (vi.run+1>=VI_LEASE)/if (0)/'
   v 'stuck line hangs' 's/^      if (t-vi.first>200\*vi.ms) .*/      ;/'
   v 'slow stray bugchecks' 's/if (t-vi.last>vi.ms\/10)/if (t-vi.last>vi.ms)/'
   v 'bugcheck by count only' 's/if (t-vi.first>200\*vi.ms)/if (vi.run>1000)/'
   v 'strays add up' 's/^   if (t-vi.last>vi.ms\/10) vi.run=0;/   ;/'
   v 'off: clears before it masks' 's/^   vi_wr(VP_EN,0);$/   vi_wr(VP_CLEAR,VP_BIT); vi_wr(VP_EN,0);/'
   v 'off: enable not read back' 's/quiet=!vi_rd(VP_EN);/quiet=1;/'
   v 'off: parent not looked at' 's/quiet\&=j<4;/;/'
   v 'off: ISR stays live' 's/^      vi.live=0;$/      ;/'
   v 'off: running ISR not awaited' 's/^      for (uint64_t end=rf_hw.us()+1000000; .*/      ;/'
   v 'off: late ISR not awaited' 's/rf_hw.us()+1000000; /rf_hw.us()+1000; /'
   v 'after off: ISR at the registers' 's/^   } else vi.strays++; .*/   } else { vi.strays++; if (vi.on \&\& vi_gates()) (void)vi_quiet(); }/'
   v 'clocks back: thread does not mask' 's/^   if (vi.dead) vi_off(0);/   ;/'
   v 'event for nobody' 's/if (vi.stage==VI_ALWAYS) KeInsert/KeInsert/'
   v 'unknown line trusted' 's/^   if (vi.line!=VI_OLD) {/   if (vi.line==VI_LINE) {/'
   v 'old image: interrupts counted' 's/^   if (vi.line==VI_OLD) return FALSE;/   ;/'
   v 'old image: switch read' 's/^   if (vi.line==VI_OLD) return;/   ;/'
   v 'on without its line on disk' 's/if (kept || !want) vi.want=want;/if (kept || 1) vi.want=want;/'
   v 'on with a full log' 's/int kept=note_kept(/int kept=1; note(/'
   v 'off refused' 's/if (kept || !want) vi.want=want;/if (kept) vi.want=want;/'
   v 'off without a clock check' 's/^      if (vi_gates()) {$/      if (1) {/'
   v 'armed beside a foreign source' 's/^   vi.fault=vi_sources();/   vi.fault=VI_OK;/'
   v 'armed on another line' 's/^   if (vi.line!=VI_LINE || vi.dead) return;/   if (vi.dead) return;/'
   v 'old image checked and refused' 's/^   if (vi.line!=VI_OLD) {/   if (1) {/'
   v 'bad source accepted at AddDevice' 's/^      if (!bad) bad=vi_sources();/      ;/'
   v 'mapping left after a refusal' '/^static NTSTATUS vi_add/,/^}/s/^   vi_remove();/   ;/'
   v 'off by default' 's/^   ULONG want=VI_ALWAYS; .*/   ULONG want=0;/'
   v 'on with a wrong type' 's/^   if (!NT_SUCCESS(s) \&\& s!=STATUS_OBJECT_NAME_NOT_FOUND) want=0; .*/   (void)s;/'
   v 'on before the log is saved' 's/^   kept\&=write_journal(); .*/   ;/'
   v 'armed again after a fault' 's/^   vi.dead=vi.fault!=VI_OK;/   vi.fault=VI_OK;/'
   v 'away thread ends it' 's/ || vi.live) return;/) return;/'
   v 'fast source not seen' 's/if (t-vi.t2<4\*vi.ms) vi.fault=VI_STORM;/(void)0;/'
   v 'more than frames not seen' 's/^   if ((int)(vi.count-vi.count0-(f-vi.frame0))>1) vi.fault=VI_EXTRA;/   if (0) ;/'
   v 'fast lease not seen' 's/vi.fault=VI_BURST;/(void)0;/'
   v 'end of the interrupts not seen' 's/vi.fault=VI_LOST;/(void)0;/'
   v 'refused synchronization ignored' 's/vi.fault=VI_SYNC;/(void)0;/'
   v 'enable not read back' 's/vi.fault=VI_ENABLE;/(void)0;/'
   v 'thread woken before the edge' 's/if ((LONG64)rf_hw.us()>=vi.due) //; s/ \&\& rf_hw.us()>=due) break;/) break;/'
   v 'thread not woken' 's/^         if (vi.stage==VI_ALWAYS) KeInsertQueueDpc(.*/         ;/'
   v 'rate change while armed' 's/^   if (m!=rf_panel.mode) vi_off(1);.*/   ;/' refresh_thread.h
   v 'power off while armed' 's/^      vi_off(1); .*/      ;/' refresh_thread.h
   v 'stop while armed' 's/^   vi_off(1);$/   ;/' refresh_thread.h
   v 'disabled panel while armed' 's/^            vi_off(1);$/            ;/' refresh_thread.h
   v 'lost scan while armed' 's/^            if (tick<0) vi_off(1);/            if (tick<0) ;/' refresh_thread.h
   v 'refusal ignored' '/^static NTSTATUS AddDevice/,/^}/s/if (!NT_SUCCESS(s)) {/if (0) {/' kmd.c
   v 'refused for ever' 's/^      used = 0; .*/      ;/' kmd.c
   join
   X=("${Y[@]}")
   s() { mutant "$1" "$2" "${3:-vidpn.c}"; }
   s 'picture of another program' 's/^      RtlZeroMemory(map, RD_BYTES);.*/      ;/'
   s 'one buffer for two' 's/if (rd_buf\[i\].base && !rd_buf\[i\].owner && !fs_uses(rd_buf\[i\].pa)) {$/if (rd_buf[i].base) {/'
   s 'buffer never given back' 's/^         rd_buf\[i\].owner = NULL;/         ;/'
   s 'offset in the allocation lost' 's/(al->pa + u->AllocationOffsetInBytes)/al->pa/'
   s 'empty entry made valid' 's/^      if (e\[i\].flags & 1)$/      own[i].flags = 1;/'
   s 'copy reads the unused pages' 's/^      pfn = D.pfns;/      ;/'
   s 'freed under its owner' 's/if (rd_buf\[i\].base && !rd_buf\[i\].owner && !fs_uses(rd_buf\[i\].pa)) {$/if (rd_buf[i].base) {/;s/^      if (!D.fb.map)$/      if (0)/'
   s 'kept after the stop' 's/^   if (!D.fb.map)$/   if (0)/'
   s 'freed under the pipe' 's/ && !fs_uses(rd_buf\[i\].pa)) {$/) {/'
   s 'destroyed on the screen' 's/^      fs_let_go(al->pa);.*/      ;/'
   s 'stuck screen not black' 's/^         dp_clear(&(struct dp_fb){rd_buf.*/         ;/'
   s 'pitch lost at the stop' 's/^      info->Pitch = fs.stride;/      ;/'
   s 'crash text missing' 's/^         dp_write(&(struct dp_fb){rd_buf.*/         ;/'
   s 'queue end not taken' 's/^   rd_jobs = A.ex.tail;/   ;/'
   p() { mutant "$1" "$2" flip_swap.h; }
   p 'unfinished picture shown' 's/^   if (at \&\& to!=fs.address \&\& fs_unfinished(rd_jobs)) {/   if (0) {/'
   p 'work of others waited for' 's/ && A.mmu.processes\[e->slot\].screen_flags;/;/'
   p 'colours not applied' 's/D.colour.active ? NULL : primary_with/primary_with/'
   p 'told early over a picture' 's/^   if (fs_index(fs.address)>2) return 0; .*/   ;/'
   p 'pitch of the copy' 's/rd_buf\[at-3\].pa,RD_PITCH)/rd_buf[at-3].pa,FP_STRIDE)/'
   p 'half the rate with a busy GPU' 's/return next \&\& rd_buf.*/return next \&\& 0;/'
   p 'told early with two primaries' 's/ \&\& fs_ring() \&\& / \&\& /'
   p 'drawn into the one on the screen' 's/return next \&\& rd_buf.*/return next;/'
   p 'told, then shown half drawn' 's/^         if (fs_unfinished(fs_claim_jobs)) fs_claim=at;/         if (0) fs_claim=at;/'
   p 'waits for the jobs of the next one' 's/if (fs_unfinished(fs_claim_jobs)) fs_waits++;/if (fs_unfinished(rd_jobs)) fs_waits++;/'
   p 'claim forgotten at home' 's/^   if (fs_claim) { fs_claim=0; .*/   ;/'
   p 'home without the picture' 's/^      dp_blit(&D.fb,rd_buf\[fs_newest-3\].map,&own);/      ;/'
   p 'drawn into a picture of Windows' 's/^   if (!flip && fs_to>2) .*/   ;/'
   p 'ramp not respected' 's/^   if (!fs_own()) { \/\* a brightness.*/   fs_own(); if (0) {/'
   p 'pitch lost after a reset' 's/fs_index(fs.address)>2 ? RD_PITCH : FP_STRIDE;/FP_STRIDE;/'
   s 'GDI primary redirected' 's/ours = surface.flags & GW_CACHED;/ours = 1;/' kmd.c
   join
   continue
fi
if [[ $pipeline == /DGW_RAM_SCAN ]]; then # as built: on top of the pipeline
   X+=(/DGW_FLIP_PIPELINE)
   build "$D" "$O/good.dll"
   "$O/load" "$O/good.dll"
   echo "FLIP SWAP RAM SCAN PASS"
   s() { mutant "$1" "$2" "${3:-flip_swap.h}"; }
   s 'RAM freed under the pipe' 's/if (fs_homed) MmFree/MmFree/'
   s 'RAM kept after a clean stop' 's/if (fs_homed) MmFree/if (0) MmFree/'
   s 'RAM not aligned' 's/at=(pa+0xffff)&~0xffffull;/at=pa;/'
   s 'no RAM: no flips' 's/ && (fs_fb\[j\].map=fs_ram_map())!=NULL) continue;/) { fs_fb[j].map=fs_ram_map(); if (!fs_fb[j].map) fs_state=FS_OFF; continue; }/'
   s 'foreign handle followed' 's/al = primary_of(u->hAllocation);/al = u->hAllocation;/' vidpn.c
   join
   continue
fi
build "$D" "$O/good.dll"
"$O/load" "$O/good.dll"
echo "FLIP SWAP${pipeline:+ PIPELINE} PASS"
# flip-swap: every event of flip_swap.h, broken.
s() { mutant "$1" "$2" "${3:-flip_swap.h}"; }
s 'flip told before the pipe shows it' 's/if (s==FP_PENDING) {/if (0) {/'
s 'copied over the picture on the screen' 's/fs_to==1 ? 2 : 1;/1;/'
s 'VSync lost while a flip is on its way' 's/fs_owed|=tick;/;/'
s 'rate change over a flip' 's/^   if (!fs_home() && m!=rf_panel.mode).*/   ;/' refresh_thread.h
s 'rate change with the pipe away' 's/^   if (!fs_home() && m!=rf_panel.mode).*/   fs_home();/' refresh_thread.h
s '60 Hz refused' 's/{ rf_unlock(); return !m; }/{ rf_unlock(); return 0; }/' refresh_thread.h
s 'panel power off over a flip' '/^static void rf_power/,/^}/s/home=fs_home();/home=1;/' refresh_thread.h
s 'panel power off with the pipe away' '/^static void rf_power/,/^}/s/if (home && /if ((home || 1) \&\& /' refresh_thread.h
s 'stop leaves the pipe away' 's/^   fs_stop();/   ;/' refresh_thread.h
s 'stop changes the rate with the pipe away' 's/^   if (fs_homed)$/   if (1)/' refresh_thread.h
s 'stop does not wait for a late flush' 's/n<20 /n<1 /'
s 'next owner gets a buffer nobody sees' 's/^      info->PhysicAddress.QuadPart = fs.address;.*/      ;/' vidpn.c
s 'stopped scan leaves the flip' 's/^            if (!fs_home()) rf_panel.dead=.*/            if (0) {}/' refresh_thread.h
s 'recovery with the pipe away' 's/^            if (!fs_home()) rf_panel.dead=.*/            if (fs_home(),0) {}/' refresh_thread.h
s 'home not tried on software ticks' 's/^            fs_tick(0);.*/            ;/' refresh_thread.h
s 'GPU reset leaves the pipe away' 's/^      fs_leave();/      ;/' vidpn.c
s 'flips during a brightness ramp' 's/ \&\& !rf_off \&\& fs_own();/ \&\& !rf_off; if (own) panel_locked=1;/'
s 'night light drawn on the screen' 's/int flip=own \&\& fs_state==FS_ON;/int flip=own \&\& fs_state==FS_ON \&\& !D.colour.active;/'
s 'lower size drawn on the screen' 's/int flip=own \&\& fs_state==FS_ON;/int flip=own \&\& fs_state==FS_ON \&\& want->bytes>13000000;/'
s 'stop screen in one buffer' 's/^         dp_write(&fs_fb\[i\].*/         ;/' vidpn.c
s 'black in one buffer' 's/^         dp_clear(&fs_fb\[i\]);/         ;/' vidpn.c
s 'old picture at home' 's/^   dp_blit(&D.fb.*/   ;/'
s 'told while the pipe shows the other buffer' 's/^   if (fs.lost) dp_blit(.*/   ;/'
s 'lost pipe: only the UEFI picture drawn' 's/fs_to<3/fs_to<1/'
s 'picture of a failed flip not kept' 's/   if (ok) fs_newest=fs_to;/   if (ok \&\& (!flip || rf_hw.gates())) fs_newest=fs_to;/'
s 'flips again after a loss' 's/ \&\& !fs.lost \&\& !rf_panel/ \&\& !rf_panel/'
s 'home not tried again after a loss' 's/ || (fs.lost \&\& !fs_homed)) {/) {/'
s 'loss not brought home' '/^      if (s==FP_LOST) {/,/^      }/s/^            fs_home();/            ;/'
s 'loss logged at every tick' 's/fs_told=1;/;/g'
s 'failed copy flipped' 's/if (flip \&\& ok)/if (flip)/'
s 'flips during the installation' 's/ \&\& rf_hw.us()>=fs_due//'
s 'unknown pipe flipped' 's/fs_state=result ? FS_OFF : FS_ON;/fs_state=FS_ON;/'
s 'flips without the memory' 's/if (!fs_fb\[j\].map) fs_state=FS_OFF;/;/'
if [[ $pipeline ]]; then
   s 'delayed compositor loses every other latch' 's/tick \&\& !fs_pipeline()/tick/' refresh_thread.h
   s 'copies next submission instead of claim' 's/fs_draw(\&i,1)/fs_draw(\&d->want,1)/'
fi
join
done
X=(/DGW_DISPLAY /DGW_REFRESH /DGW_REFRESH_TEST /DGW_BRIGHTNESS)
r 'lost ticks blamed on the gate' 's/known=1; busy=0;/known=1;/' refresh_thread.h
r 'busy gate not blamed' 's/>=1000;/>=1000000;/' refresh_thread.h
r 'slow copy not blamed' 's/if (tick) copied=cost;/;/' refresh_thread.h
r 'display thread at normal priority' 's/^   KeSetPriorityThread(KeGetCurrentThread(),LOW_REALTIME_PRIORITY);/   ;/' refresh_thread.h
r 'lost ticks not counted' 's/rf_panel.edge-seen-1/0*seen/' refresh_thread.h
r 'one mode listed' 's/static unsigned mode_count(void) { return (unsigned)rf_count; }/static unsigned mode_count(void) { return 1; }/'
r 'commit does not switch' 's/!rf_commit(on ? (unsigned)n.target_pinned - 1 : 0,on)/0/'
r 'power off keeps 120 Hz' 's/rf_commit(on ? (unsigned)n.target_pinned - 1 : 0,on)/rf_commit(on ? (unsigned)n.target_pinned - 1 : rf_panel.mode,on)/'
r 'fallback keeps three modes' 's/if (rf_panel.disabled) InterlockedExchange(&rf_count,1);/;/' refresh_thread.h
r '60 Hz commit fails after a fault' 's/return ok || !m;/return ok;/' refresh_thread.h
r 'dead panel stops VSync' 's/vsync(); dp_tick(&D.dp);$/if (!rf_panel.dead) { vsync(); dp_tick(\&D.dp); }/' refresh_thread.h
r 'left at 120 Hz by the stop' 's/if (!rf_panel.dead && rf_panel.mode) { rf_set/if (0) { rf_set/' refresh_thread.h
r 'failed start offers 120 Hz' 's/rf_count=ok ? .*/rf_count=3;/' refresh_thread.h
r 'no OS recommit' 's/if (request) rf_request();/if (request) {}/' refresh_thread.h
r 'late copy dropped at 120 Hz' 's/^   if (!ok) {$/   if (!ok \&\& rf_index != 2) {/'
r 'dead panel asks no recommit' 's/int request=rf_panel.disabled \&\& rf_count>1;/int request=rf_panel.disabled \&\& !rf_panel.dead \&\& rf_count>1;/' refresh_thread.h
r 'test 3 sends once' 's/rf_gamma(&rf_panel,0) \&\& rf_gamma(&rf_panel,0)/rf_gamma(\&rf_panel,0)/' refresh_thread.h
r 'test 4 keeps the Linux fetch' 's/if (!rf_latch(&rf_panel,0,rf_panel.fetch,1,0)) rf_panel.dead=1;/;/' refresh_thread.h
r 'test 5 does not return' 's/ \&\& rf_set(&rf_panel,0);$/;/' refresh_thread.h
r 'test 6 injects nothing' 's/,0,1);$/,0,0);/' refresh_thread.h
r 'phone test repeats' 's/rf_once=1;/;/' refresh_thread.h
r '120 Hz cap offers 90' 's/slot \&\& rf_case==7120/0/' refresh_thread.h
r 'wrong mode total accepted' 's/return v == PANEL_TOTAL;/return v == 0x157f022c || v == 0x0e54022c || v == 0x0abf022c;/' panel_plan.h
r 'wrong total at trigger' 's/!same(0x02c, PANEL_TOTAL)/0/' panel.c
r 'init unlocked' '/^static void rf_start/,/^}/ {s/rf_lock();/rf_enter();/;s/rf_unlock();/rf_leave();/;}' refresh_thread.h
r 'commit unlocked' '/^static int rf_commit/,/^}/ {s/rf_lock();/rf_enter();/;s/rf_unlock();/rf_leave();/;}' refresh_thread.h
r 'stop unlocked' '/^static void rf_loop/,/^}/ {s/^   rf_lock();/   rf_enter();/;s/^   rf_unlock();/   rf_leave();/;}' refresh_thread.h
r 'watchdog unlocked' 's/(lost || advance) \&\& rf_try()/(lost || advance) \&\& (lost ? rf_enter() : rf_try())/;s/^         rf_unlock();/         if (lost) rf_leave(); else rf_unlock();/' refresh_thread.h
r 'trial unlocked' 's/(lost || advance) \&\& rf_try()/(lost || advance) \&\& (advance ? rf_enter() : rf_try())/;s/^         rf_unlock();/         if (advance) rf_leave(); else rf_unlock();/' refresh_thread.h
r 'power unlocked' '/^static void rf_power/,/^}/ {s/rf_lock();/rf_enter();/;s/rf_unlock();/rf_leave();/;}' refresh_thread.h
r 'reversed lock order' '/^static void rf_lock/,/^}/ { /KeWaitForSingleObject/{N;s/\(.*;\)\n\(.*{}\)/\2\n\1/;};}' refresh_thread.h
r 'VSync waits for brightness' '/^static void rf_loop/,/^}/s/if (rf_enter()) {/KeWaitForSingleObject(rf_mutex(),Executive,KernelMode,FALSE,NULL); KeReleaseMutex(rf_mutex(),FALSE); if (rf_enter()) {/' refresh_thread.h
r 'trial continues after failure' 's/rf_step=passed \&\&/rf_step=/' refresh_thread.h
r 'stop leaves hold open' '/^static void rf_loop/,/^}/s/rf_cancel();/;/' refresh_thread.h
r 'hold ignores commit off' 's/if (!on) rf_cancel();/;/' refresh_thread.h
r 'hold ignores panel power' '/^static void rf_power/,/^}/s/rf_cancel();/;/' refresh_thread.h
r 'powered commit ends hold' 's/if (on \&\& !m \&\& rf_since)/if (0)/' refresh_thread.h
r 'trial step not flushed' 's/save_journal();/;/' refresh_thread.h
r 'trial during the installation' 's/RF_WAIT_US=30000000/RF_WAIT_US=1000000/' refresh_thread.h
r 'panel off in the wait ends the trial' 's/if (rf_step==1) rf_once=0;//' refresh_thread.h
r 'hold too short' 's/RF_HOLD_US=15000000/RF_HOLD_US=1000000/' refresh_thread.h
r 'hold drops frame copies' 's/if (tick) { vsync(); dp_tick/if (tick) { vsync(); if (!rf_since) dp_tick/' refresh_thread.h
r 'wrong return measurement' 's/r->mean_us=(unsigned)((now-first)\/2);/r->mean_us=m ? (unsigned)((now-first)\/2) : 0;/' refresh.h
join
# Exercise the exact build selectors without running a build.
for variant in '' refresh-trial refresh; do
   set -- "$variant"
   source <(sed -n '/^panel=()/,/^esac/p' "$D/build.sh")
   case $variant in
      '') [[ ${panel[*]} == /DGW_BRIGHTNESS && ! ${refresh[*]} ]];;
      refresh-trial) [[ ${panel[*]} == '/DGW_BRIGHTNESS /DGW_PA_PROBED /DGW_RF_CASE=1' && ${refresh[*]} == /DGW_REFRESH ]];;
      refresh) [[ ${panel[*]} == '/DGW_BRIGHTNESS /DGW_PA_PROBED /DGW_RF_CASE=0' && ${refresh[*]} == /DGW_REFRESH ]];;
   esac
done
# Ninth word: without it no object gets the flag, and never together with ifpc-a.
words() { (f=$3; set -- '' '' temperature '' "$1" '' '' '' "$2"; source <(sed -n '/^vote=()/,/^case .*esac/p' "$f"); echo "${vote[*]}"); }
voteword() { [[ ! $(words '' '' "$1") && $(words '' ddr-vote "$1") == /DGW_DDR_VOTE ]] && ! words '' other "$1" >/dev/null && ! words ifpc-a ddr-vote "$1" >/dev/null; }
voteword "$D/build.sh"
sed 's/^vote=()/vote=(\/DGW_DDR_VOTE)/' "$D/build.sh" >"$O/build.sh"
if voteword "$O/build.sh"; then echo "mutant 'vote without its word' survived"; exit 1; fi
echo "mutant 'vote without its word' caught"
# The ARM64 code of the opt-in compiles; objects only, never linked. It also refuses to build without the qualification flag.
arm() { clang-cl --target=aarch64-pc-windows-msvc /kernel /nologo /c /O2 /Gy /W4 /WX /std:c11 -Wno-unused-command-line-argument \
   /D_ARM64_ /D_WIN64 /D_M_ARM64=1 /D_KERNEL_MODE_ /DNT_TARGET_VERSION=0x0A00 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 \
   /DDXGKDDI_INTERFACE_VERSION=0xC004 /DHW_MINIPORT /DGW_DISPLAY /DGW_REFRESH "$@" "/I$D" \
   /imsvc "$W/Include/$K/km/crt" /imsvc "$W/Include/$K/km" /imsvc "$S/Include/$K/shared" /imsvc "$W/Include/$K/shared" /Fo"$O/arm.obj"; }
for test in 0 1 2 3 4 590 5120 6 790 7120; do
   arm /DGW_PA_PROBED /DGW_RF_CASE=$test "$D/kmd.c"
done
arm /DGW_PA_PROBED /DGW_RF_CASE=0 /DGW_SCALED /DGW_FLIP_PROBE "$D/kmd.c"
arm /DGW_PA_PROBED /DGW_RF_CASE=0 /DGW_SCALED /DGW_FLIP_SWAP "$D/kmd.c"
arm /DGW_PA_PROBED /DGW_RF_CASE=0 /DGW_SCALED /DGW_FLIP_SWAP /DGW_FLIP_PIPELINE /DGW_RAM_SCAN "$D/kmd.c"
arm /DGW_PA_PROBED /DGW_RF_CASE=0 /DGW_SCALED /DGW_FLIP_SWAP /DGW_FLIP_PIPELINE /DGW_REDIRECT "$D/kmd.c"
arm /DGW_PA_PROBED /DGW_RF_CASE=0 /DGW_SCALED /DGW_FLIP_SWAP /DGW_FLIP_PIPELINE /DGW_REDIRECT /DGW_VSYNC_IRQ /DGW_WHY "$D/kmd.c"
arm /DGW_PA_PROBED /DGW_RF_CASE=0 /DGW_SCALED /DGW_FLIP_SWAP /DGW_FLIP_PIPELINE /DGW_REDIRECT /DGW_WHY "$D/kmd.c"
arm "$D/display.c"
echo "opt-in ARM64 objects compile (12 cases)"
if arm "$D/kmd.c" >"$O/out" 2>&1; then echo "built without GW_PA_PROBED"; exit 1; fi
grep -q 'Qualify the exact PA handoff' "$O/out" && echo "opt-in refused without GW_PA_PROBED"
