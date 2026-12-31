#!/bin/bash
# One GPU power cut test, attended:  gpustop.sh idle|hung|start <package dir>     Needs the package installed (go.sh -q).
#   idle, hung: gpustop.ps1. No GPU afterwards: restart Windows.   start: after that restart, gpustart.ps1.
umask 077; SD=$(cd "$(dirname "$0")" && pwd); . "$SD/link.sh"
M=${1:-} PKG=${2:-}; PKG=${PKG%/}
N=$(sed -nE 's/^DriverVer.*0\.0\.([0-9]+)\.0.*/\1/Ip' "$PKG/garnetwddm.inf" 2>/dev/null | head -1)
case $M in idle) A='gpustop.ps1 -Dir DIR';; hung) A='gpustop.ps1 -Dir DIR -Hung';; start) A=gpustart.ps1;; *) N=;; esac
[ -n "$N" ] || { sed -n '2,3p' "$0"; exit 2; }
S=$("$SD/phone-status.sh") && grep -q '^FREE' <<<"$S" || { echo "$S"; exit 1; }
grep -q "0\.0\.$N\.0" <<<"$S" || { echo "STOP: 0.0.$N.0 is not the installed version"; echo "$S"; exit 1; }
D="C:\\drivers\\garnet-wddm-v$N"; L=$PKG.tests/gpustop-$M-$(date +%Y%m%dT%H%M%S)
mkdir -p "$PKG.tests" && mkdir -m700 "$L" || exit 1; printf '%s\n' "$S" > "$L/before.txt"
link && scp -q "${O[@]}" "$SD"/{gpustop,gpustart}.ps1 "$T:C:/drivers/garnet-wddm-v$N/" || { echo 'STOP at copy'; exit 1; }
echo "HANDS OFF, at most 3 min"
timeout 180 ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File $D\\${A//DIR/$D}" 2>&1 | tr -d '\r' | tee "$L/result.txt"
if dump_pending; then echo 'DO NOT TOUCH: crash dump pending'; exit 3; fi
[ $M = start ] || { link 1; timeout 60 scp -q "${O[@]}" "$T:C:/drivers/garnet-wddm-v$N/gpustop.out" "$L/" 2>/dev/null; timeout 90 ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File $D\\wddm_log.ps1 -First 4096" > "$L/log.txt" 2>&1; }
echo "$L"; want='^GPUSTOP PASS'; [ $M != start ] || want='^GPUSTART PASS'
grep -q "$want" "$L/result.txt"
