#!/bin/bash
# Offline: a failed install must never reach display.ps1 (disarms rescue).
set -eu
cd "$(dirname "$0")"
pwsh -NoProfile -File ./test-previous.ps1
pwsh -NoProfile -File ./test-gpustart.ps1
L=$(mktemp -d)
trap 'rm -rf "$L"' EXIT
sed -n '/^bad() /,/^health() /p; /^if \[ \$donly -eq 1 \]; then$/,/^fi$/p' go.sh > "$L/runner"
dry=0 donly=1 N=71 P=mock T=mock O=() HZ=
link() { :; }
sleep() { :; }
lsusb() { :; }
timeout() {
  case ${!#} in
    *swap.ps1) echo 'packages 0';;
    *kmd.ps1*) printf '%b\n' "$reply"; return "$rc";;
    *display.ps1) touch "$L/display";;
    *wddm_log.ps1*) echo 'entries 1';;
    *Get-ScheduledTask*) echo 'RESCUE ARMED';;
    *) exit 99;;
  esac
}
pass='rescue tasks 0\r\nKMD PASS\r'
for case_id in timeout missing armed good; do
  reply=$pass rc=0
  case $case_id in
    timeout) rc=124;;
    missing) reply='trace entered 0';;
    armed) reply='KMD PASS';;
  esac
  result=0
  (set +eu; source "$L/runner") > "$L/out" 2>&1 || result=$?
  if [[ $case_id == good ]]; then
    [[ $result == 0 && -f $L/display ]]
    grep -q 'DISPLAY RUN DONE' "$L/out"
  else
    [[ $result == 1 && ! -f $L/display ]] || { cat "$L/out"; exit 1; }
    grep -q 'STOP at kmd' "$L/out"
    grep -q 'RESCUE ARMED' "$L/left.txt"
  fi
  echo "$case_id PASS"
done
