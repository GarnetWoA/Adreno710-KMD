#!/bin/bash
# Files for one trial in a new directory, with SHA256SUMS for the installer. Run build.sh first.
#   package.sh a710|full <new directory> [directory with garnet_d3d11umd.dll and libvulkan_freedreno.dll]
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
v=$1 to=$2 umd=${3:-}
[ -z "$umd" ] || umd=$(realpath -s "$umd")
[[ $v = a710 || $v = full ]] || { echo "variant a710 or full"; exit 1; }
[ $v = a710 ] || [ -n "$umd" ] || { echo "full needs the user-mode driver"; exit 1; }
from=("$D/out/$v/garnetwddm.sys" "$D/out/$v/garnetwddm.inf" "$D/wddm_install.ps1" "$D/wddm_log.ps1" "$D/wddm_swap.ps1")
[ -z "$umd" ] || from+=("$umd/garnet_d3d11umd.dll" "$umd/libvulkan_freedreno.dll")
[ $v = a710 ] || from+=("$umd"/{libgallium_wgl,garnet_d3d12umd,amdgpu_wddm_vkd3d,garnet_d3d12vk}.dll "$D/garnet_vulkan.json")
ls "${from[@]}" >/dev/null
mkdir -m 700 "$to"
to=$(realpath -s "$to")
trap '[ $? = 0 ] || rm -rf "$to"' EXIT # a package that is not in the catalog does not stay
cp "${from[@]}" "$to/"
cd "$to"
sha256sum -- * >SHA256SUMS.new && mv SHA256SUMS.new SHA256SUMS
cat SHA256SUMS
python3 -I "$D/../../patches/catalog.py" package "$v" "$PWD" "$umd"
