#!/bin/bash
# Something failed: take the evidence of the running Windows, then print what it says. Changes nothing on the phone except its own new directory.
#   triage.sh <new evidence dir> [-s <since, 2026-12-25T21:00:00>] [-u <UMD dir of the build>] [-d]     -d: also bring the newest dwm dump (about 500 MB; stays on this PC)
#   Offline, on evidence already here: python3 -I triage.py <dir> [-u <UMD dir>]
set -uo pipefail; umask 077
SD=$(cd "$(dirname "$0")" && pwd); G=$SD; while [ ! -e "$G/AGENTS.md" ] && [ "$G" != / ]; do G=$(dirname "$G"); done
W=${1:?evidence dir}; shift; since=; umd=(); dump=0
while getopts s:u:d a; do case $a in s) since=$OPTARG;; u) umd=(-u "$OPTARG");; d) dump=1;; *) exit 2;; esac; done
[[ -z $since || $since =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9:]{8}$ ]] || { echo 'bad -s'; exit 2; }
[ ! -e "$W" ] || { echo "STOP: $W exists"; exit 1; }
. "$SD/link.sh"; link 1
r=garnet-triage-$(date +%Y%m%d-%H%M%S); R="C:\\drivers\\$r"
ssh "${O[@]}" garnet "New-Item $R -ItemType Directory | Out-Null" && scp -q "${O[@]}" "$SD/triage.ps1" "$G/drivers/garnet-wddm/wddm_log.ps1" "$G/tools/win/gpu_reset_trace.ps1" "garnet:C:/drivers/$r/" || { echo 'STOP: phone does not answer. No restart yet: USB crashdump (lsusb -d 05c6:)? then the capture procedure'; exit 1; }
timeout 120 ssh "${O[@]}" garnet "powershell -NoProfile -ExecutionPolicy Bypass -File $R\\triage.ps1 -Out $R\\out ${since:+-Since $since}" | grep '^TRIAGE READY' || { echo 'STOP: collector failed'; exit 1; }
mkdir -p "$W" && scp -q "${O[@]}" "garnet:C:/drivers/$r/out/*" "$W/" || { echo "STOP: copy failed, evidence is still in $R"; exit 1; }
if [ $dump = 1 ]; then f=$(grep -ioE 'C:\\drivers\\dumps\\.*dwm.*\.dmp' "$W/dumps.txt" | tr -d '\r' | tail -1); [ -z "$f" ] && echo 'no dwm dump' || scp -q "${O[@]}" "garnet:${f//\\//}" "$W/" || echo 'dump copy FAILED'; fi
python3 -I "$SD/triage.py" "$W" "${umd[@]}" | tee "$W/summary.txt"
