#!/bin/bash
# One GPU power cut or clock test, attended:  gpustop.sh idle|live|start|clock|clock295|clockauto <package dir>     Needs the package installed (go.sh -q).
#   idle, live: gpustop.ps1; live (from 0.0.109.0) cuts under an endless job of the driver. No GPU afterwards: restart Windows.   start: after that restart, gpustart.ps1.
#   clock (from 0.0.110.0): clock.ps1, 500 MHz for 10 s. The GPU stays in use.   clock295 (0.0.112.0 and 0.0.113.0 only): clock.ps1 -Slow, 295 MHz for 10 s.   clockauto (from 0.0.114.0): clock.ps1 -Auto, 295 or 345 MHz by load for 55 s.
umask 077; SD=$(cd "$(dirname "$0")" && pwd); . "$SD/link.sh"
M=${1:-} PKG=${2:-}; PKG=${PKG%/}
N=$(sed -nE 's/^DriverVer.*0\.0\.([0-9]+)\.0.*/\1/Ip' "$PKG/garnetwddm.inf" 2>/dev/null | head -1)
case $M in idle) A='gpustop.ps1 -Dir DIR';; live) [ "${N:-0}" -lt 109 ] && N= || A='gpustop.ps1 -Dir DIR -Live';; start) A=gpustart.ps1;; clock) [ "${N:-0}" -lt 110 ] && N= || A='clock.ps1 -Dir DIR';; clock295) [ "${N:-0}" -lt 112 ] || [ "${N:-0}" -gt 113 ] && N= || A='clock.ps1 -Dir DIR -Slow';; clockauto) [ "${N:-0}" -lt 114 ] && N= || A='clock.ps1 -Dir DIR -Auto';; *) N=;; esac
[ -n "$N" ] || { sed -n '2,4p' "$0"; exit 2; }
S=$("$SD/phone-status.sh") && grep -q '^FREE' <<<"$S" || { echo "$S"; exit 1; }
grep -q "0\.0\.$N\.0" <<<"$S" || { echo "STOP: 0.0.$N.0 is not the installed version"; echo "$S"; exit 1; }
D="C:\\drivers\\garnet-wddm-v$N"; L=$PKG.tests/gpustop-$M-$(date +%Y%m%dT%H%M%S)
mkdir -p "$PKG.tests" && mkdir -m700 "$L" || exit 1; printf '%s\n' "$S" > "$L/before.txt"
link && scp -q "${O[@]}" "$SD"/{gpustop,gpustart,clock}.ps1 "$T:C:/drivers/garnet-wddm-v$N/" || { echo 'STOP at copy'; exit 1; }
echo "HANDS OFF, at most 3 min"
timeout 180 ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File $D\\${A//DIR/$D}" 2>&1 | tr -d '\r' | tee "$L/result.txt"
if dump_pending; then echo 'DO NOT TOUCH: crash dump pending'; exit 3; fi
[ $M = start ] || { link 1; timeout 90 ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File $D\\wddm_log.ps1 -First 4096" > "$L/log.txt" 2>&1; }
echo "$L"; want='^GPUSTOP PASS'; [ $M != start ] || want='^GPUSTART PASS'; [[ $M != clock* ]] || want='^CLOCK PASS'
grep -q "$want" "$L/result.txt"
