#!/bin/bash
# Host runner: checks the package, waits for a usable boot, then all phone tests in order; stops at the first failure.
#   go.sh [-n] [-q|-k|-d] [-r rounds] <package dir>    (-n: offline; default FULL)
#   -q: QUICK; PART=kernel,d3d11,d3d12,turnip,inf,temp (any of them) adds focused checks. -r repeats mode/stop only.
#   Which parts: python3 patches/phone_tests.py plan <package dir>. FULL needs WHY="reason"; a risky miniport change needs its review.
#   -k: kernel driver only (no D3D11 driver installed) and fault_client.exe, which faults and hangs on purpose. The full run needs another boot.
#   -d: first look at a package with display: install, then what the screen half did. The log is saved whatever happens.
umask 077
SD=$(cd "$(dirname "$0")" && pwd)
dry=0; konly=0; donly=0; quick=0; rounds=1; PART=${PART:-base}
while getopts nkdqr: arg; do
  case $arg in n) dry=1;; k) konly=1;; d) donly=1;; q) quick=1;; r) rounds=$OPTARG;; *) exit 2;; esac
done
shift $((OPTIND-1))
[[ $# = 1 && $rounds =~ ^[1-9][0-9]{0,3}$ && $PART =~ ^(base|kernel|d3d11|d3d12|turnip|inf|temp)(,(kernel|d3d11|d3d12|turnip|inf|temp))*$ ]] && (( quick+konly+donly <= 1 )) || exit 2
part() { [[ ,$PART, = *,$1,* ]]; }
PKG=${1:-}; PKG=${PKG%/}
[ -n "$PKG" ] || { echo "usage: go.sh [-n] [-k|-d] <package dir>"; exit 1; }
[ -d "$PKG" ] || { echo "STOP: package dir $PKG not found"; exit 1; }
(cd "$PKG" && sha256sum -c SHA256SUMS) || { echo "STOP: sha256sum -c failed in $PKG"; exit 1; }
dv=$(grep -i 'DriverVer=' "$PKG/garnetwddm.inf" 2>/dev/null | head -1)
N=$(printf '%s' "$dv" | sed -E 's/.*0\.0\.([0-9]+)\.0.*/\1/')
case "$N" in ''|*[!0-9]*) echo "STOP: no 0.0.N.0 DriverVer in $PKG/garnetwddm.inf"; exit 1;; esac
if (( quick && N<53 )); then echo 'STOP: QUICK needs scaled modes (v53+)'; exit 1; fi
D=C:\\drivers\\garnet-wddm-v$N; L=$PKG.tests/live; F=${FAULT_CLIENT:-$SD/../out/fault_client.exe}; K=; R=
[ $konly -eq 0 ] || { L=$PKG.tests/live-k; K=-DriverOnly; R=-Resets; }; { [ -f "$F" ] || { echo "STOP: $F missing, run build.sh"; exit 1; }; }
[ $donly -eq 0 ] || L=$PKG.tests/live-d
[ $quick -eq 0 ] || L=$PKG.tests/quick
mode=full; [ $konly -eq 0 ] || mode=kernel; [ $donly -eq 0 ] || mode=display; [ $quick -eq 0 ] || mode=quick
[ $dry = 1 ] || [ "$N" -le 45 ] || python3 -I "$SD/../../../patches/phone_tests.py" gate "$PKG" $mode || exit 1
[ $dry = 1 ] || { base=$L; for ((k=2; ; k++)); do [ -e "$L" ] || break; L=$base$k; done; } # a repeat gets its own directory, here and on the phone
echo "version 0.0.$N.0 phone $D evidence $L"
# The test programs load the DLLs beside them: the ones of the package, and the programs built with them.
B=$SD/../../../collect/2026-12-25-umd4
if [ "$N" -gt 45 ]; then
    B=$(python3 -I "$SD/../../../patches/catalog.py" runner "$PKG") || exit 1
fi
# umd11..13 printed the same PASS without rotating runtime allocations.
if (( N>=61 && !konly && !donly )); then
  model=$(sha256sum "$B/umd_rt_test.exe") || exit 1
  [[ $model != 1d1ddaf327eca61e2b162bd53fa886496f92ae278a71832fcc51bd542c4f120d* ]] || { echo 'STOP: obsolete rotation model'; exit 1; }
fi
checks=checks-${L##*/}-$(date +%H%M%S); X="$D\\$checks"
extra=("$SD"/{cycle,modes,health,temp,hungstop}.ps1 "$B/rt_test.exe" "$PKG/wddm_log.ps1")
if (( !konly && !donly && N>=58 )) && { (( !quick )) || part inf || part turnip; }; then
  extra+=("$SD/gl_installed.ps1" "$SD"/../../../collect/gpu/opengl/2026-12-25-mesa-main/bin-arm64/{smoke,scene}.exe "$SD/../../../collect/2026-12-25-umd11/vkinfo.exe")
fi
if (( !konly && !donly && N>=74 )) && { (( !quick )) || part d3d12; }; then
  D12=$SD/../../../collect/gpu/d3d12; extra+=("$SD/d12_installed.ps1" "$D12/2026-12-27-present/gears/gears.exe" "$D12/2026-12-27-cputex/d12cputex.exe" "$D12/2026-12-27-shared/d12shared.exe")
fi
for f in "${extra[@]}"; do [ -f "$f" ] || { echo "missing $f"; exit 1; }; done
. "$SD/link.sh"; P='powershell -NoProfile -ExecutionPolicy Bypass -File C:\drivers'
if [ $dry -eq 1 ]; then echo "wait: phone answers, GRNT0710 present, garnetwddm not Running (700 x 5 s)";
else mkdir -p "$PKG.tests" && mkdir -m700 "$L" || exit 1; prev=''
printf '%s\n' "mode $mode PART=$PART WHY=${WHY:-} REVIEW=${REVIEW:-}" > "$L/why.txt"
for i in $(seq 700); do link 1; S=$(ssh "${O[@]}" $T '"up"; "g109 $([bool](Get-PnpDevice -InstanceId "ACPI\GRNT0710*" -PresentOnly -EA 0))"; "boot $((Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("s"))"; "time $((Get-Date).ToString("s"))"; "wddm $((Get-CimInstance Win32_SystemDriver | ? Name -eq garnetwddm).State)"; "uptime $([int]([Environment]::TickCount/1000))"' 2>/dev/null) || { [ "${stopped:-0}" = 0 ] || exit 1; S=; }
  if grep -q 'g109 True' <<<"$S"; then
    boot=$(awk '/^boot /{print $2}' <<<"$S" | tr -d '\r')
    now=$(awk '/^time /{print $2}' <<<"$S" | tr -d '\r')
    [[ $boot =~ ^[0-9T:-]{19}$ && $now =~ ^[0-9T:-]{19}$ ]] || exit 1
    [[ ${startboot:-$boot} = "$boot" ]] || { echo 'STOP: reboot'; exit 1; }
    T0=$now; [[ ${stopped:-0} != 1 ]] || ready=1 # after the stop: a crash of the old build is not the new one's
  fi
  grep -q '^up' <<<"$S" && grep -q 'g109 True' <<<"$S" && ! grep -q 'wddm Running' <<<"$S" && { up=$(sed -n "s/^uptime \([0-9]*\).*/\1/p" <<<"$S"); [ "${up:-9999}" -lt 600 ] && break; [ "${ready:-0}" = 1 ] && break; ready=1; sleep 20; continue; } # twice unless just started: a Windows that is shutting down looks ready too
  ready=0
  # From 0.0.50.0 a running driver can be stopped live: with Start 4 the device comes back without it (problem 32), as after a restart
  if grep -q 'wddm Running' <<<"$S" && [ "${stopped:-0}" = 0 ]; then
    stopped=1; startboot=$boot
    # The next start empties the log of the driver that runs now: keep it (lost once, 2026-12-28)
    timeout 90 ssh "${O[@]}" $T "$P\\garnet-wddm-a710\\wddm_log.ps1 -First 4096" > "$L/previous-driver.txt" 2>&1 && grep -q '^entries [1-9]' "$L/previous-driver.txt" || [ "${NOLOG:-}" = 1 ] || { echo 'STOP: log of the previous driver not saved; NOLOG=1 goes on without it'; exit 1; }
    timeout 90 ssh "${O[@]}" $T '$ErrorActionPreference="Stop"; $i="ACPI\GRNT0710\0"; $v=[version](Get-PnpDeviceProperty -InstanceId $i -KeyName DEVPKEY_Device_DriverVersion).Data; if ($v.Build -ge 50) { Set-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm Start 4; pnputil /disable-device $i | Out-Null; $a=$LASTEXITCODE; if ($a) { throw "disable $a" }; Start-Sleep 3; pnputil /enable-device $i | Out-Null; "live stop of ${v}: rc $a $LASTEXITCODE problem $((Get-PnpDeviceProperty -InstanceId $i -KeyName DEVPKEY_Device_ProblemCode).Data) driver $((Get-CimInstance Win32_SystemDriver | ? Name -eq garnetwddm).State)" }' > "$L/stop.txt" 2>&1 &&
      grep -q 'rc 0 0 problem 32 driver Stopped' "$L/stop.txt" || { echo 'STOP at stop'; exit 1; }
    continue
  fi
  if ! grep -q '^up' <<<"$S"; then r="waiting: phone does not answer"; elif ! grep -q 'g109 True' <<<"$S"; then r="waiting: GRNT0710 absent"; else r="waiting: garnetwddm already Running; before a new build: ssh garnet 'Set-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm Start 4', then restart"; fi
  [ "$r" = "$prev" ] || { echo "$r"; prev=$r; }; sleep 5; done
echo "$S"; grep -q 'g109 True' <<<"$S" && ! grep -q 'wddm Running' <<<"$S" || { echo "NOT READY"; lsusb -d 05c6:; exit 1; }
fi
if (( !dry )); then
  if (( quick )); then min=$(( (100 + 35*(rounds-1))/60 + 1 )); else min=8; fi
  [[ $PART = base ]] || min="$min min plus the $PART checks; at least $min"
  echo "HANDS OFF until 'PHONE FREE', about $min min (screen on, no touch)"
  trap 'rc=$?; if dump_pending; then m="DO NOT TOUCH: crash dump pending"; else m="PHONE FREE (rc $rc)"; fi; echo "$m"; notify-send Garnet "$m" 2>/dev/null' EXIT
fi
bad() { echo "STOP at $1"; link; tail -25 "$L/$1.txt" | cut -c1-240; lsusb -d 05c6:; timeout 30 ssh "${O[@]}" $T "$P\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096" > "$L/failure.txt" 2>&1; echo 'Phone state: phone-status.sh'; timeout 40 ssh "${O[@]}" $T '$r=Get-ScheduledTask | ? TaskName -eq GarnetWddmRescue; if ($r) { "RESCUE ARMED: Windows restarts at $(($r | Get-ScheduledTaskInfo).NextRunTime)" } else { "rescue not armed" }; "problem $((Get-PnpDeviceProperty -InstanceId ACPI\GRNT0710\0 -KeyName DEVPKEY_Device_ProblemCode).Data) (22: device left disabled)"' 2>&1 | tee "$L/left.txt"; exit 1; }
state() { [ $dry -eq 1 ] && return 0; ssh "${O[@]}" $T 'powershell -NoProfile -ExecutionPolicy Bypass -File '$D'\wddm_log.ps1 -First 0; $b=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime; "whea $(@(Get-WinEvent -FilterHashtable @{LogName="System";ProviderName="Microsoft-Windows-WHEA-Logger";StartTime=$b} -EA 0).Count) boot $($b.ToString("s")) version $((Get-PnpDeviceProperty -InstanceId ACPI\GRNT0710\0 -KeyName DEVPKEY_Device_DriverVersion).Data)"' > $L/state.txt 2>&1; tail -3 $L/state.txt; }
step() {
  local n=$1 want=$2 s=$3 file="$L/$1.txt"; shift 3
  if [ $dry = 1 ]; then echo "== $n want '$want' timeout ${s}s :: $*"; return; fi
  echo "== $n"
  link || bad "$n" # reconnect before the command, never repeat it
  timeout "$s" ssh "${O[@]}" $T "$*" > "$file" 2>&1 || bad "$n"
  grep -E 'PASS|FAIL|RESULT|trace|exit|presents|ANALYZE' "$file" | tail -14 | cut -c1-200
  grep -qE "$want" "$file" || bad "$n"
}
cleanlog() {
  [ $dry = 1 ] || sleep 2 # the driver saves its log once a second
  step "$1" '^entries [1-9]' 90 "$P\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096"
  [ $dry = 0 ] || return 0
  local file="$L/$1.txt"
  grep -q '^== counts' "$file" && grep -qE '^(ANALYZE:|no stop condition)' "$file" || bad "$1"
  if grep -qE '^entries 4096 |^(FAULT|LOST|STOP) |^ *[0-9]+ (FAULT|LOST) |^ANALYZE:.*LOST' "$file"; then bad "$1"; fi
  if [[ ${2:-0} = 1 ]]; then grep -qE '^RESET 1[[:space:]]*$' "$file" || bad "$1"
  elif grep -q '^RESET ' "$file"; then bad "$1"; fi
}
health() { step "$1" '^HEALTH PASS' 60 "$P\\garnet-wddm-v$N\\$checks\\health.ps1 -Since $T0 -Boot $boot -Version 0.0.$N.0"; }
U="cd C:\\drivers\\garnet-umd4; \$env:GARNET_UMD_LOG='C:\\drivers\\garnet-umd4\\umd.log'"
if [ $dry -eq 1 ]; then echo "copy: mkdir $D; scp $PKG/* + $SD/kmd.ps1 -> $D; scp $SD/window.ps1 -> C:/drivers/garnet-umd4/";
else
  step prepare '^READY' 60 "\$ErrorActionPreference='Stop'; Get-ScheduledTask | ? TaskName -eq GarnetWddmRescue | Unregister-ScheduledTask -Confirm:\$false; New-Item $X -ItemType Directory | Out-Null; 'READY'"
  scp -q "${O[@]}" "$PKG"/* "$SD"/{kmd,busy,display,stress,window}.ps1 "$SD/../../../tools/win/gpu_reset_trace.ps1" "$F" "$B"/{umd_test,umd_rt_test}.exe "$T:C:/drivers/garnet-wddm-v$N/" &&
    scp -q "${O[@]}" "${extra[@]}" "$T:C:/drivers/garnet-wddm-v$N/$checks/" || { echo 'STOP at copy'; exit 1; }
  step stage '^READY' 60 "\$ErrorActionPreference='Stop'; cd $D; Copy-Item garnet_d3d11umd.dll,libvulkan_freedreno.dll,umd_test.exe,umd_rt_test.exe,$X\\rt_test.exe,window.ps1 C:\\drivers\\garnet-umd4\\; Copy-Item wddm_log.ps1,stress.ps1 C:\\drivers\\garnet-wddm-a710\\; Copy-Item libvulkan_freedreno.dll C:\\drivers\\garnet-turnip-wddm\\; 'READY'"
fi
# Windows settles after the start: desktop there and CPU under 15 % twice, 90 s at most
[ $konly -eq 1 ] || [ "${stopped:-0}" = 1 ] || step settled '^settled 2 ' 120 '$t=Get-Date; $q=0; while ($q -lt 2 -and ((Get-Date)-$t).TotalSeconds -lt 90) { Start-Sleep 4; if ((Get-Process explorer -EA 0) -and (Get-CimInstance Win32_Processor | measure LoadPercentage -Average).Average -lt 15) { $q++ } else { $q=0 } }; "settled $q in $([int]((Get-Date)-$t).TotalSeconds) s"'
if [ $donly -eq 1 ]; then
  step swap 'packages 0' 90 "$P\\garnet-wddm-a710\\swap.ps1"
  C="$P\\garnet-wddm-v$N\\kmd.ps1 -Dir C:\\drivers\\garnet-wddm-v$N"; G="$P\\garnet-wddm-v$N\\display.ps1"; W="$P\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096"
  if [ $dry -eq 1 ]; then printf '%s\n' "$C" "$W" "$G"; exit 0; fi
  # display.ps1 disarms rescue. Require a clean install before any display probe.
  step kmd '^KMD PASS[[:space:]]*$' 240 "$C"
  grep -q '^rescue tasks 0[[:space:]]*$' "$L/kmd.txt" || bad kmd
  [ "${HZ:-}" != 2 ] || { scp -q "${O[@]}" "$SD/hzset.ps1" $T:C:/drivers/garnet-wddm-v$N/ && timeout 150 ssh "${O[@]}" $T "$P\\garnet-wddm-v$N\\hzset.ps1" | tee $L/hzset.txt; } # refresh: Windows itself changes the rate
  [ "${HZ:-}" != 1 ] || { scp -q "${O[@]}" "$SD/hz.ps1" $T:C:/drivers/garnet-wddm-v$N/ && timeout 60 ssh "${O[@]}" $T "$P\\garnet-wddm-v$N\\hz.ps1"
    for i in $(seq 50); do timeout 60 ssh "${O[@]}" $T "$W" > $L/trial.txt 2>&1; grep -qE '^L_DISPLAY 15 (6 |[0-9]+ 0)' $L/trial.txt && break; sleep 2; done; grep '^L_DISPLAY' $L/trial.txt; } # refresh-trial: shows the running step, waits for the end
  for r in 1 2; do timeout 60 ssh "${O[@]}" $T "$W" > $L/log$r.txt 2>&1; timeout 90 ssh "${O[@]}" $T "$G" > $L/display$r.txt 2>&1; echo "== look $r"; cat $L/display$r.txt | cut -c1-200; sed -n '/^== counts/,$p' $L/log$r.txt; [ $r = 2 ] || sleep 8; done
  grep -E '^ *[0-9]+ (START|POST|DISPLAY|SHOW_FAILED|SYNC_FAILED|LOST|RESET|UNEXPECTED|FAULT|CALL)' $L/log2.txt | head -60; lsusb -d 05c6:; echo "DISPLAY RUN DONE"; exit 0
fi
step swap 'packages 0' 90 "$P\\garnet-wddm-a710\\swap.ps1"
step edid_on '^DisableEdid 0' 60 'New-Item HKLM:\SOFTWARE\GarnetWddm -EA 0 | Out-Null; Set-ItemProperty HKLM:\SOFTWARE\GarnetWddm DisableEdid 0 -Type DWord; "DisableEdid $((Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm).DisableEdid)"'
step kmd '^KMD PASS' 180 "$P\\garnet-wddm-v$N\\kmd.ps1 -Dir C:\\drivers\\garnet-wddm-v$N $K"
[ $dry = 1 ] || grep -q '^rescue tasks 0' "$L/kmd.txt" || bad kmd
[ $konly -eq 1 ] || { step edid '^monitor .*TianMa N16' 60 'Get-PnpDevice -Class Monitor -PresentOnly | % { $e = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Enum\$($_.InstanceId)\Device Parameters" -EA 0).EDID; "monitor $($_.InstanceId) edid $($e.Count) $(if ($e) { [Text.Encoding]::ASCII.GetString($e, 77, 11) })" }; Get-CimInstance Win32_VideoController | % { "mode $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) $($_.CurrentRefreshRate) Hz" }' # WmiMonitorID: not supported here
  if (( !quick )); then step busy_after '^BUSY DONE' 90 "$P\\garnet-wddm-v$N\\busy.ps1"; cleanlog idle; fi
  if (( N>=61 )); then
    step umd_rt '^exit 0[[:space:]]*$' 150 "$U; .\\umd_rt_test.exe; \"exit \$LASTEXITCODE\""
    [ $dry = 1 ] || grep -q '^destroy while rotated PASS' "$L/umd_rt.txt" || bad umd_rt
  fi
  hz=120; (( quick )) || hz=0
  for ((r=1; r<=rounds && N>=53; r++)); do
    step modes$r '^MODES PASS' 110 "$P\\garnet-wddm-v$N\\$checks\\modes.ps1 -Cycle $r -Hz $hz -Hold 0"
    if (( !dry )); then
      grep -q 'CYCLE PASS' "$L/modes$r.txt" && grep -q '^window PASS' "$L/modes$r.txt" && grep -qE '^STOP 1[[:space:]]*$' "$L/modes$r.txt" && ! grep -qE 'CYCLE FAIL|^(FAULT|RESET|LOST) ' "$L/modes$r.txt" || bad modes$r
    fi
    cleanlog log$r
    health health$r
  done
  # Record timing, with no speed threshold. The test still has to run safely.
  if (( N>=71 )) && [ -f "$SD/../../../collect/gpu/wddm/2026-12-27-presentmon/pkg/PresentMon.exe" ]; then
    if (( dry )); then echo '== cadence (PresentMon, current mode, after first hardware flip)'
    else
      # modes restarts the driver. Its first minute uses the firmware buffer.
      if grep -q '^L_DISPLAY 35 0 1' "$L/log$rounds.txt"; then
        step flip_ready '^L_DISPLAY 35 3 ' 100 "for (\$i=0; \$i -lt 14; \$i++) { \$f = $P\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096 | ? { \$_ -match '^L_DISPLAY (35 3|36) ' }; if (\$f) { \$f; break }; Start-Sleep 4 }"
        grep -q '^L_DISPLAY 36 ' "$L/flip_ready.txt" && bad flip_ready
      fi
      RT_TEST="$B/rt_test.exe" bash "$SD/cadence.sh" "$L/cadence" > "$L/cadence.txt" 2>&1 || bad cadence
      cat "$L/cadence/summary.txt"
      health cadence_health
    fi
  fi
  if (( N>=58 )) && { (( !quick )) || part inf || part turnip; }; then
    step gl '^GL PASS' 120 "$P\\garnet-wddm-v$N\\$checks\\gl_installed.ps1"
    step vk '^PASS[[:space:]]*$' 60 "$X\\vkinfo.exe"
  fi
  if (( N>=74 )) && { (( !quick )) || part d3d12; }; then step d3d12 '^D3D12 PASS' 200 "$P\\garnet-wddm-v$N\\$checks\\d12_installed.ps1"; fi
  if part temp || (( !quick && N>=63 )); then step temp 'status 0 temperature [1-9]' 60 "$P\\garnet-wddm-v$N\\$checks\\temp.ps1 -N 1"; fi
  if (( quick )); then
    for one in ${PART//,/ }; do case $one in
      kernel) step stress '^STRESS PASS' 200 "$P\\garnet-wddm-a710\\stress.ps1";;
      turnip) step turnip 'TURNIP PASS' 200 "$P\\garnet-turnip-wddm\\run.ps1";;
      d3d11) step umd_test '^exit 0' 120 "$U; .\\umd_test.exe; \"exit \$LASTEXITCODE\""
             for m in keyed shared; do step rt_$m '^exit 0' 120 "$U; .\\rt_test.exe 100 $m; \"exit \$LASTEXITCODE\""; done;;
    esac; done
    if [[ $PART != base ]]; then cleanlog log; health end; fi
    if (( dry )); then echo 'DRY RUN OK (no ssh/scp)'; else echo 'QUICK PASS (Start stays 4)'; fi
    exit 0
  fi
  if (( N>=53 )); then
    cleanlog before_hungstop
    step hungstop '^HUNGSTOP PASS' 100 "$P\\garnet-wddm-v$N\\$checks\\hungstop.ps1 -Dir $D"
    cleanlog after_hungstop
    health hungstop_health
  fi
}
if [ $konly -eq 1 ]; then
  step faults '^FAULTS PASS' 120 "$D\\fault_client.exe"
  [ $dry -eq 1 ] || sleep 3
  step faultlog '^entries ' 60 "$P\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096"
  [ $dry -eq 1 ] || { cat $L/faults.txt; grep -E '^ *[0-9]+ (FAULT|LOST)|^ANALYZE|^no stop' $L/faultlog.txt | head -30; ! grep -qE '^LOST ' $L/faultlog.txt || bad faultlog; }
  for r in 1 2 3; do # a job that never ends: Windows must reset the GPU, and the next program must work
    step hang$r '^HANG PASS' 60 "$D\\fault_client.exe hang"
    [ $dry -eq 1 ] || sleep 5
    step after$r '^FAULTS PASS' 120 "$D\\fault_client.exe"
  done
  step hangtrace '^reset op 4 step 11 ' 60 "$P\\garnet-wddm-v$N\\gpu_reset_trace.ps1"
  step hanglog '^RESET 3[[:space:]]*$' 60 "$P\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096"
fi
step stress '^STRESS PASS' 200 "$P\\garnet-wddm-a710\\stress.ps1 $R"
step turnip 'TURNIP PASS' 200 "$P\\garnet-turnip-wddm\\run.ps1"
if [ $konly -eq 1 ]; then
  if (( dry )); then echo 'DRY RUN OK (no ssh/scp)'; else state; echo "KERNEL ONLY: ALL PASS"; fi
  exit 0
fi
step umd_test '^exit 0' 120 "$U; .\\umd_test.exe; \"exit \$LASTEXITCODE\""
(( N>=61 )) || step umd_rt '^exit 0' 150 "$U; .\\umd_rt_test.exe; \"exit \$LASTEXITCODE\""
step rt '^exit 0' 120 "$U; .\\rt_test.exe; \"exit \$LASTEXITCODE\""
step rt_shared '^exit 0' 120 "$U; .\\rt_test.exe 100 shared; \"exit \$LASTEXITCODE\""
step rt_keyed '^exit 0' 120 "$U; .\\rt_test.exe 100 keyed; \"exit \$LASTEXITCODE\""
step window '^exit 0' 100 "$P\\garnet-umd4\\window.ps1"
for r in 2 3 4 5; do step window$r '^exit 0' 100 "$P\\garnet-umd4\\window.ps1"; done
step blit '^exit 0' 100 "$P\\garnet-umd4\\window.ps1 -Mode blit" # never run before 0.0.32.0: DxgkDdiPresent copies the window
# desk.ps1 says GPU RESET when the count rises; a warm start already counts 1. Desktop load, 10 times what the 0.0.28.0 hang took, with the brightness moved meanwhile
HR=$SD/../../../collect/gpu/wddm/2026-12-24-hang-repro
[ $dry -eq 1 ] || { ssh "${O[@]}" $T 'New-Item C:\drivers\hang-repro -ItemType Directory -Force | Out-Null' && scp -q "${O[@]}" $HR/desk.ps1 $HR/hang_repro.exe $T:C:/drivers/hang-repro/ || { echo "desk copy failed"; exit 1; }; }
BR='$n="root\wmi"; $m=Get-CimInstance -Namespace $n WmiMonitorBrightnessMethods; function now { (Get-CimInstance -Namespace $n WmiMonitorBrightness).CurrentBrightness }; $o=now; "start $o"; $ok=$null -ne $o; foreach ($p in 100,0,50,1,75,$o) { $null=Invoke-CimMethod -InputObject $m -MethodName WmiSetBrightness -Arguments @{Timeout=[uint32]0;Brightness=[byte]$p}; Start-Sleep 4; $g=now; "set $p now $g"; if ($g -ne $p) { $ok=$false } }; if ($ok) { "BRIGHT PASS" } else { "BRIGHT FAIL" }'
[ $dry -eq 1 ] || { sleep 15; timeout 80 ssh "${O[@]}" $T "$BR" > $L/bright.txt 2>&1; } & BP=$!
step desk ' DESK (both programs ended|time over), toggles' 220 "$P\\hang-repro\\desk.ps1 -Seconds 100"
wait $BP; [ $dry -eq 1 ] || { cat $L/bright.txt; [ "$(grep -c 'EXIT finished, no hang seen' $L/desk.txt)" = 2 ] || bad desk; grep -q '^BRIGHT PASS' $L/bright.txt || bad bright; }
cleanlog before_hang
[ $dry -eq 1 ] || { grep -E 'CALL +510[1-9]' $L/before_hang.txt; grep -E 'CALL +51' $L/before_hang.txt | grep -qvE 'CALL +(510[127] +0|5109 +1) ' && bad before_hang; }
# Last: a hang with the desktop on our GPU. The desktop must come back and new programs must work.
A='Get-Process dwm, explorer | % { "$($_.ProcessName) $($_.Id) $([bool]($_.Modules.ModuleName -contains "garnet_d3d11umd.dll"))" }; "ALIVE"'
step alive_before '^ALIVE' 60 "$A"
step hang '^HANG PASS' 60 "$D\\fault_client.exe hang"
step recovery '^RECOVERED' 40 'for ($i=0; $i -lt 30; $i++) { if (((Get-Process dwm -EA 0).Modules.ModuleName -contains "garnet_d3d11umd.dll") -and ((Get-Process explorer -EA 0).Modules.ModuleName -contains "garnet_d3d11umd.dll")) { "RECOVERED"; break }; Start-Sleep -Milliseconds 500 }'
step alive_after '^ALIVE' 60 "$A"
cleanlog hanglog 1
step resettrace '^reset op 4 step 11 ' 60 "$P\\garnet-wddm-v$N\\gpu_reset_trace.ps1"
step dwmcrash '^dwm crashes 0[[:space:]]*$' 60 '$b=[datetime]"'"${T0:-2026-01-01T00:00:00}"'"; "dwm crashes $(@(Get-WinEvent -FilterHashtable @{LogName="Application";Id=1000;StartTime=$b} -EA 0 | ? { $_.Properties[0].Value -eq "dwm.exe" }).Count)"' # 0.0.24.0: the new dwm overflowed its stack in Turnip
step window_after '^exit 0' 100 "$P\\garnet-umd4\\window.ps1"
step umd_rt_after '^exit 0' 150 "$U; .\\umd_rt_test.exe; \"exit \$LASTEXITCODE\""
[ $dry -eq 1 ] || { cat $L/alive_before.txt; echo "-- after the hang"; cat $L/alive_after.txt; }
cleanlog log 1
health state
step start '^Start 3' 30 'Set-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm Start 3 -EA Stop; "Start $((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm).Start)"'
if [ $dry = 1 ]; then echo "DRY RUN OK (no ssh/scp)"; else echo "ALL PASS"; fi
