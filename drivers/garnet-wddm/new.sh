#!/bin/bash
# Next package, from changed source to a checked catalog entry:  new.sh "what changed" [build.sh arguments; default: those of the last package]
# Commit, version, Turnip, D3D11 driver, host tests, miniport, package. Unchanged user-mode files: the last directory is used again.
# After a failure fix the source and run it again: same number, nothing to clean. GL=<dll>: another libgallium_wgl.dll. D3D12=<directory>: another Direct3D 12 driver (build.sh installed). TURNIP=<dll>: this Turnip instead of a new build.
# D3D11 and Mesa come from the sibling checkouts, which must be committed.
set -euo pipefail
umask 077
cd "$(dirname "$0")/../.."
root=$PWD W=drivers/garnet-wddm P=collect/gpu/wddm/2026-12-24-wddm-a710
[ -n "${1:-}" ] || { sed -n '2,4p' "$0"; exit 2; }
msg=$1; shift
exec 9>.git/new.lock; flock -n 9 || { echo "another new.sh is running"; exit 1; }
# Separate checkouts can share the same package store.
exec 8>>collect/.new.lock; flock -n 8 || { echo "package store is busy"; exit 1; }
[[ -d $P && -d patches/manifests && -f patches/recipe-20261126/README.md ]] ||
    { echo "STOP: incomplete lab links"; exit 1; }
step() { printf '%4ds  %s\n' $SECONDS "$*"; }
quiet() { local l=$log/$1.log; shift; "$@" >"$l" 2>&1 || { tail -25 "$l"; echo "FAILED: $* (log $l)"; exit 1; }; }
log=$(mktemp -d "${TMPDIR:-/tmp/opencode}/gwnew.XXXXXX")
# Last package: number, its user-mode directory, its build arguments.
mapfile -t last < <(python3 -I - <<'PY'
import json, pathlib
rows = [json.loads(p.read_text()) for p in pathlib.Path("patches/manifests").glob("full-0.0.*.json")]
r = max(rows, key=lambda r: int(r["version"].split(".")[2]))
print(r["version"].split(".")[2], r["dependencies"]["umd"], *r["args"], sep="\n")
PY
)
n=$((last[0] + 1)) old=${last[1]} pkg=$P/v$((last[0] + 1)) prev=$P/v${last[0]}
[ $# -gt 0 ] || set -- "${last[@]:2}"
[ ! -e "$pkg" ] || { echo "$pkg exists without a manifest"; exit 1; }
sed -i -E "s|^DriverVer=.*|DriverVer=$(date +%m/%d/%Y),0.0.$n.0|" "$W/garnetwddm_full.inf"
grep -q "^DriverVer=.*,0\.0\.$n\.0" "$W/garnetwddm_full.inf"
step "0.0.$n.0 ($*), commit"
M=../Adreno710-Mesa U=../Adreno710-D3D11
clean() { [ -z "$(git -C "$1" status --porcelain)" ] || { echo "FAILED: commit $1 first"; exit 1; }; }
clean $M; clean $U
mesa() { (cd -P "$M/.deps/mesa"; find src include subprojects/DirectX-Headers-1.0 meson.build meson.options VERSION -type f ! -path '*/__pycache__/*' -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) | sha256sum; }
mesa0=$(mesa)
[ "$mesa0" = "$(cat $M/tree.sha256)" ] || { echo "FAILED: $M/.deps/mesa is not the recorded tree. Update mesa-t3.diff and tree.sha256 there: $mesa0"; exit 1; }
git add -A drivers patches; git diff --cached --quiet || quiet commit git commit -m "0.0.$n.0: $msg"; clean .
src=$(git rev-parse HEAD) from="kmd $(git rev-parse HEAD) d3d11 $(git -C $U rev-parse HEAD) mesa $(git -C $M rev-parse HEAD)${GL:+ gl $GL}${D3D12:+ d3d12 $D3D12}"
# User-mode files, always built from the source; .part until everything passed.
new=$(dirname "$old")/$(date +%F)-umd-v$n part=$(dirname "$old")/umd.part
[ ! -e "$new" ] || [ -e "$new/SOURCE" ] || { echo "$new exists"; exit 1; }
rm -rf "$part" "$new"; mkdir "$part"
cp "${GL:-$old/libgallium_wgl.dll}" "$part/libgallium_wgl.dll"
cp "${D3D12:-$old}"/{garnet_d3d12umd,amdgpu_wddm_vkd3d,garnet_d3d12vk}.dll "$part/"
export GARNET_UMD_OUT=$root/$part GARNET_CACHE=1 GARNET_MESA=$root/$M/.deps/mesa # shaders are kept on disk by Turnip, not by DXVK
if [ -n "${TURNIP:-}" ]; then step "Turnip: $TURNIP"; from+=" turnip $TURNIP"; cp "$TURNIP" "$part/libvulkan_freedreno.dll"; sha256sum "$TURNIP" >"$log/turnip.log"
else step "Turnip"; quiet turnip bash $M/build-turnip.sh; fi
step "D3D11 driver"; quiet umd bash $U/build.sh
step "D3D11 host tests"; quiet host bash $U/host/test.sh
same=1
for f in {garnet_d3d11umd,libvulkan_freedreno,libgallium_wgl,garnet_d3d12umd,amdgpu_wddm_vkd3d,garnet_d3d12vk}.dll {umd_test,umd_rt_test,rt_test}.exe; do cmp -s "$old/$f" "$part/$f" || same=0; done
# Miniport tests: skipped only if the last PASS had exactly these files and compiler.
. "$W/testkey.sh"
if [ "$(cat .git/tests-pass 2>/dev/null)" = "$key" ]; then step "miniport tests: same files as the last PASS"
else step "miniport tests"; quiet tests bash "$W/test.sh"; fi
step "miniport"; quiet miniport bash "$W/build.sh" "$@"
# What was built must be the commit: nothing edited meanwhile, here or in Mesa. The phone scripts may change.
[ "$(mesa)" = "$mesa0" ] && [ -z "$(git -C $U status --porcelain; git -C $M status --porcelain)" ] && git diff --quiet "$src" -- drivers ':!drivers/garnet-wddm/phone' ||
   { echo "FAILED: sources changed during the build, run it again"; exit 1; }
if [ $same = 1 ]; then rm -rf "$part"; umd=$old
else echo "$from" >"$part/SOURCE"; cp "$log"/{turnip,umd,host}.log "$part/"; mv "$part" "$new"; umd=$new; fi
quiet package bash "$W/package.sh" full "$pkg" "$umd"
quiet verify python3 -I patches/catalog.py verify
step "PACKAGE READY $pkg  (user-mode: $umd)"
echo "changed against v${last[0]}:"
for f in "$pkg"/*; do b=${f##*/}; [ "$b" = SHA256SUMS ] || cmp -s "$f" "$prev/$b" || echo "   $b $(sha256sum <"$f" | cut -c1-8)"; done
python3 -I patches/phone_tests.py plan "$pkg" || echo "no test plan: patches/phone_tests.py plan $pkg"
