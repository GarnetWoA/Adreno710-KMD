#!/bin/bash
# GPU reset trial on the phone, KMDF driver (out/reset). Waits for a boot where no GPU driver ran, then every step in order; stops at the first failure.
#   bash drivers/garnet-gpu/reset_go.sh <new evidence dir>          start, oob, halt, wait: nothing is reset; read the trace
#   bash drivers/garnet-gpu/reset_go.sh <same evidence dir> reset   same boot: idle and hung resets
#   bash drivers/garnet-gpu/reset_go.sh <new evidence dir> all      both halves in one go
umask 077
cd "$(dirname "$0")/../.."
L=${1:?evidence dir}; R=drivers/garnet-gpu/out/reset; A=drivers/garnet-gpu/out/a710; X=collect/gpu/bringup/2026-12-23-gpu-m2
two=0; [ "${2:-}" = reset ] && two=1
all=0; [ "${2:-}" = all ] && all=1
[ $two -eq 1 ] || [ -z "$(ls -A "$L" 2>/dev/null)" ] || { echo "STOP: $L already has files"; exit 1; }
FILES=("$R/garnetgpu.sys" "$R/gpu_reset.exe" "$A/garnetgpu.fw" "$A/gpu_m2.exe" "$X/stg.bin" "$X/mesa.bin" tools/win/gpu_m2.ps1 tools/win/gpu_client.ps1 tools/win/gpu_reset_trace.ps1)
ls "${FILES[@]}" >/dev/null || exit 1
if [ $two -eq 1 ]; then sha256sum -c --quiet "$L/SHA256SUMS" && grep -q "^RESULT PASS" "$L/wait.txt" || { echo "STOP: files changed or first half not passed"; exit 1; }
else mkdir -p "$L"; sha256sum "${FILES[@]}" >"$L/SHA256SUMS"; fi
O=(-o BatchMode=yes -o ConnectTimeout=6 -o ServerAliveInterval=5 -o ServerAliveCountMax=4); T=garnet; D='C:\drivers\garnet-gpu-reset'
P="powershell -NoProfile -ExecutionPolicy Bypass -File $D"
if [ $two -eq 0 ]; then
prev=
for i in $(seq 700); do
  S=$(ssh "${O[@]}" $T '"up"; (Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString("s"); "gpu [$((Get-CimInstance Win32_SystemDriver | ? { $_.Name -match "^garnet(gpu|wddm|gmuboot|scm)$" -and $_.State -eq "Running" }).Name)]"' 2>/dev/null)
  if ! grep -q '^up' <<<"$S"; then r="waiting: phone does not answer"; elif ! grep -q 'gpu \[\]' <<<"$S"; then r="waiting: a GPU driver is loaded, restart needed"; else break; fi
  [ "$r" = "$prev" ] || { echo "$r"; prev=$r; }; sleep 5
done
echo "$S"; grep -q 'gpu \[\]' <<<"$S" || { echo "NOT READY"; exit 1; }
sleep 60 # Windows settles after the start
ssh "${O[@]}" $T "New-Item $D -ItemType Directory -Force | Out-Null" && scp -q "${O[@]}" "${FILES[@]}" "$T:C:/drivers/garnet-gpu-reset/" || { echo "copy failed"; exit 1; }
fi
trace() { timeout 40 ssh "${O[@]}" $T "$P\\gpu_reset_trace.ps1" 2>&1 | tee -a "$L/trace.txt"; }
step() { # name, wanted text, command
  echo "== $1"; echo "== $1" >>"$L/trace.txt"
  timeout 200 ssh "${O[@]}" $T "$3" >"$L/$1.txt" 2>&1
  grep -E 'reset op|RESULT|FAIL|PASS|trace|E1|exit|whea' "$L/$1.txt" | cut -c1-200
  grep -q "$2" "$L/$1.txt" || { echo "STOP at $1"; tail -15 "$L/$1.txt" | cut -c1-240; trace; lsusb -d 05c6:; exit 1; }
}
client() { step "$1" '^RESULT PASS' "$P\\gpu_client.ps1 -Exe $D\\gpu_reset.exe -Arguments '$D $2'"; [ "${2%% *}" = wait ] || trace; }
if [ $two -eq 0 ]; then
step start '^RESULT PASS' "$P\\gpu_m2.ps1 -Dir $D -Rounds 3"
client oob "oob 3"
client halt "halt 3"
client wait "wait 1"
[ $all -eq 1 ] || { echo "FIRST HALF PASS: read $L/trace.txt, then run again with: reset"; exit 0; }
fi
client idle1 "idle 1"
client idle5 "idle 5"
client hung1 "hung 1"
client hung5 "hung 5"
echo "ALL PASS"
