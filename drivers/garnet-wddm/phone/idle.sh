#!/bin/bash
# What the GPU costs at rest:  idle.sh <package dir> <fresh evidence dir>     at most 30 min with the driver running, power cut (gpustop.sh idle), at most 30 min without the GPU.
# Charger unplugged, screen on, hands off, about 65 min. No GPU afterwards: restart Windows, then gpustop.sh start <package dir>.
set -euo pipefail; umask 077
echo 'STOP: the battery counter lags the real charge, the result would be wrong (2026-12-31, see idle.ps1)'; exit 1 # remove with a proven power source
SD=$(cd "$(dirname "$0")" && pwd); [ $# = 2 ] || { sed -n '2,3p' "$0"; exit 2; }
PKG=${1%/} out=$2; . "$SD/link.sh"; link
bash "$SD/phone-status.sh" | tee /dev/stderr | grep -q '^FREE'
W='C:\Windows\Temp'; run() { ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File $W\\$1" | tr -d '\r'; }
[ "$(ssh "${O[@]}" "$T" '(Get-CimInstance -Namespace root\wmi BatteryStatus | select -First 1).PowerOnline' | tr -d '\r')" = False ] || { echo 'STOP: unplug the charger'; exit 1; }
mkdir -m700 "$out"; scp -q "${O[@]}" "$SD"/{idle,awake}.ps1 "$T:C:/Windows/Temp/"
run 'awake.ps1 -Seconds 4500'
sleep 60 # the copies and the checks end
run 'idle.ps1 -Label on' | tee "$out/on.txt"; grep -q '^IDLE on ' "$out/on.txt"
bash "$SD/gpustop.sh" idle "$PKG" | tee "$out/stop.txt"
sleep 60
run 'idle.ps1 -Label off' | tee "$out/off.txt"; grep -q '^IDLE off ' "$out/off.txt"
grep -h '^IDLE' "$out"/{on,off}.txt; echo 'IDLE DONE. Restart Windows to get the GPU back.'
