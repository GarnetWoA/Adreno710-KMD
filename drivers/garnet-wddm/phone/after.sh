#!/bin/bash
# After go.sh ALL PASS: OpenGL beside the program, then stop/start cycles at 120 Hz.   after.sh <package dir> <OpenGL directory>
umask 077; SD=$(cd "$(dirname "$0")" && pwd); L=${1%/}.tests/after; G=$2; mkdir -p "$L"
O=(-o BatchMode=yes -o ConnectTimeout=8 -o ServerAliveInterval=5 -o ServerAliveCountMax=6); P='powershell -NoProfile -ExecutionPolicy Bypass -File C:\drivers'
r=garnet-gl-$(sha256sum "$G/bin-arm64/libgallium_wgl.dll" | cut -c1-8)
ssh "${O[@]}" garnet "New-Item C:\\drivers\\$r,C:\\drivers\\garnet-cycle -ItemType Directory -Force | Out-Null" && scp -q "${O[@]}" "$G"/bin-arm64/* "$SD/../../../collect/gpu/opengl/2026-12-25-scene-fix/phone_gl.ps1" "garnet:C:/drivers/$r/" && scp -q "${O[@]}" "$SD/cycle.ps1" "$SD/hzset.ps1" garnet:C:/drivers/garnet-cycle/ || { echo "copy failed"; exit 1; }
timeout 150 ssh "${O[@]}" garnet "$P\\$r\\phone_gl.ps1" > "$L/gl.txt" 2>&1; tail -25 "$L/gl.txt" | cut -c1-180
timeout 150 ssh "${O[@]}" garnet "$P\\garnet-cycle\\hzset.ps1" > "$L/hzset.txt" 2>&1; tail -6 "$L/hzset.txt" # ends at 120 Hz: the cycles must keep it
timeout 300 ssh "${O[@]}" garnet "$P\\garnet-cycle\\cycle.ps1 -N 3 -Out C:\\drivers\\cycle" > "$L/cycle.txt" 2>&1; cat "$L/cycle.txt"
grep -q '^GL PASS' "$L/gl.txt" && grep -q '^HZSET PASS' "$L/hzset.txt" && grep -q 'start: .* 120 ' "$L/cycle.txt" && grep -q 'CYCLE PASS' "$L/cycle.txt" && echo "AFTER PASS" || { echo "AFTER FAIL"; exit 1; }
