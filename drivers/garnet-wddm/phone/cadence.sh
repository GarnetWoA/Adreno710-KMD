#!/bin/bash
# cadence.sh <fresh evidence dir> [60|90|120]. Called by go.sh with its verified rt_test.
set -euo pipefail
umask 077
sd=$(cd "$(dirname "$0")" && pwd)
pkg=$sd/../../../collect/gpu/wddm/2026-12-27-presentmon/pkg
dest=${1:?fresh evidence directory}
hz=${2:-}
[[ -z $hz || $hz =~ ^(60|90|120)$ ]] || exit 2
pm=$pkg/PresentMon.exe
rt=${RT_TEST:-$pkg/rt_test.exe}
[[ $(sha256sum "$pm") == 809c339627136cb618b1c702a330045614d90bed42a9a4c74f0d817d8142845a* ]]
if [[ -z ${RT_TEST:-} ]]; then
    [[ $(sha256sum "$rt") == fc34d9de848da239d0cc570911502332ee00808f21f4470f24e267cf9591444b* ]]
fi
CADENCE_SCRIPT="$sd/cadence.ps1" pwsh -NoProfile -Command '$e=$null; [void][System.Management.Automation.Language.Parser]::ParseFile($env:CADENCE_SCRIPT,[ref]$null,[ref]$e); if($e){$e;exit 1}'
if [[ -z ${RT_TEST:-} ]]; then
    bash "$sd/phone-status.sh" | tee /dev/stderr | grep -q '^FREE'
fi
. "$sd/link.sh"
link 2
mkdir -m700 "$dest"
dir="C:/drivers/garnet-cadence-$(date +%Y%m%d-%H%M%S)-$$"
echo "$dir" > "$dest/dir.txt"
ssh "${O[@]}" "$T" "New-Item -ErrorAction Stop -ItemType Directory -Path '$dir' | Out-Null"
scp -q "${O[@]}" "$pm" "$rt" "$sd/cadence.ps1" "$T:$dir/"
timeout 240 ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File $dir/cadence.ps1 ${hz:+-Hz $hz}" 2>&1 |
    tr -d '\r' | tee "$dest/run.txt"
grep -qx 'CADENCE PASS' "$dest/run.txt"
scp -q "${O[@]}" "$T:$dir/frames.csv" "$dest/"
python3 -I "$sd/cadence.py" "$dest/frames.csv" | tee "$dest/summary.txt"
