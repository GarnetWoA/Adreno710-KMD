#!/bin/bash
# Repeats the sequence that froze dwm on 2026-12-25 (stop/start, then sizes at 60, 90 and 120 Hz) and stops at the first freeze with the stacks of dwm.
#   freezeloop.sh <evidence dir> [rounds] [-Native: rates only]     Sign of a freeze: three changes cost dwm almost no CPU (nothing is asked of dwm itself).
cd "$(dirname "$0")/../../.."; W=$1; R=${2:-10}; X=${3:-}; mkdir -p "$W"
O=(-o BatchMode=yes -o ConnectTimeout=8 -o ServerAliveInterval=5 -o ServerAliveCountMax=6); P='powershell -NoProfile -ExecutionPolicy Bypass -File C:\drivers\garnet-cycle'
scp -q "${O[@]}" drivers/garnet-wddm/phone/{modes,cycle,dwmstacks,display}.ps1 collect/gpu/wddm/2026-12-24-wddm-a710/v53/wddm_log.ps1 garnet:C:/drivers/garnet-cycle/ || exit 1
cpu() { timeout 30 ssh "${O[@]}" garnet '[int]((Get-Process dwm | measure CPU -Sum).Sum*1000)' | tr -d '\r'; }
for r in $(seq "$R"); do
  timeout 100 ssh "${O[@]}" garnet "$P\\cycle.ps1 -N 1 -Out C:\\drivers\\cycle" | tail -1
  for hz in 60 90 120; do
    timeout 60 ssh "${O[@]}" garnet "$P\\display.ps1" > /dev/null; a=$(cpu); timeout 100 ssh "${O[@]}" garnet "$P\\modes.ps1 -Hz $hz -Hold 7 $X" > "$W/modes.txt"; b=$(cpu)
    echo "$(date +%T) round $r $hz Hz: dwm $((b-a)) ms, $(tail -1 "$W/modes.txt")" | tee -a "$W/loop.txt"
    if [ $((b-a)) -lt 150 ]; then echo "FREEZE at round $r $hz Hz" | tee -a "$W/loop.txt"
      timeout 90 ssh "${O[@]}" garnet "$P\\dwmstacks.ps1" > "$W/stacks.txt" 2>&1; timeout 60 ssh "${O[@]}" garnet "$P\\wddm_log.ps1 -First 5000" > "$W/log.txt"; exit 3; fi
  done
done
echo "NO FREEZE in $R rounds" | tee -a "$W/loop.txt"
