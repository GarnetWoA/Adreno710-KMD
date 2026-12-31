#!/bin/bash
# Three unsigned miniports from the same source. Offline.
#   out/none/garnetwddm.sys  no hardware (hw_none.c), for the first load; must not be able to reach hardware
#   out/a710/garnetwddm.sys  real GPU (../garnet-gpu/hw_a710.c); needs garnetgpu.fw (PRIVATE)
#   out/full/garnetwddm.sys  a710 plus the display half (vidpn.c, display.c): takes the screen
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
G=$D/../garnet-gpu
W=$D/../../tools/kmdf_toolchain/wdk/c
S=$D/../../tools/kmdf_toolchain/sdk/c
K=10.0.26100.0
check=0
if [[ ${1:-} == --check ]]; then
    check=1
    shift
elif [[ ! -f $D/../../patches/catalog.py ]]; then
    echo "Packaging requires the private catalog. Use --check for an offline build." >&2
    exit 1
fi
# Fifth argument enables the experimental A ownership protocol only for the full driver.
ifpc=()
case ${5:-} in
   ifpc-a) [[ ${3:-} != temperature ]] || { echo "temperature cannot be used with ifpc-a"; exit 2; }; ifpc=(/DGW_IFPC_A);;
   '') ;;
   *) exit 2;;
esac
if ((check)); then
    mkdir -m700 "$D/out"
    trap 'rm -rf -- "$D/out"' EXIT
else
    rm -rf "$D/out"
fi
mkdir -p "$D/out/none" "$D/out/a710" "$D/out/full"
python3 -I "$G/gen.py" "$D/out/a710"
CC=(clang-cl --target=aarch64-pc-windows-msvc /kernel /nologo /c /O2 /Gy /W4 /WX /std:c11 -Wno-unused-command-line-argument
   /D_ARM64_ /D_WIN64 /D_M_ARM64=1 /D_KERNEL_MODE_ /DNT_TARGET_VERSION=0x0A00 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00
   /DDXGKDDI_INTERFACE_VERSION=0xC004 /DHW_MINIPORT "/I$D/out/a710"
   /imsvc "$W/Include/$K/km/crt" /imsvc "$W/Include/$K/km" /imsvc "$S/Include/$K/shared" /imsvc "$W/Include/$K/shared")
for f in kmd exec mmu hw_none; do "${CC[@]}" /Fo"$D/out/$f.obj" "$D/$f.c"; done
# brightness: the slider by default (0.0.40.0 PASS)
panel=()
refresh=()
case ${1:-} in
   none) ;; # no panel code
   panel-once) panel=(/DGW_BRIGHTNESS /DGW_PANEL_ONCE);;
   refresh|refresh-trial)
      trial=0
      if [[ $1 == refresh-trial ]]; then trial=1; fi
      refresh=(/DGW_REFRESH)
      panel=(/DGW_BRIGHTNESS /DGW_PA_PROBED /DGW_RF_CASE=$trial);;
   '') panel=(/DGW_BRIGHTNESS);;
   *) exit 2;;
esac
# second argument "scaled": lower desktop sizes, stretched by the GPU copy
case ${2:-} in scaled) CC+=(/DGW_SCALED);; '') ;; *) exit 2;; esac
case ${3:-} in temperature) panel+=(/DGW_TSENS);; '') ;; *) exit 2;; esac
# fourth argument "flip-probe": one read-only look at the display pipe (flip.h), 60 s after the start. Needs refresh.
swap=()
case ${4:-} in
   flip-trial) [[ ${1:-} == refresh ]] || exit 2; refresh+=(/DGW_FLIP_PROBE /DGW_FLIP_TRIAL);;
   flip-probe) [[ ${1:-} == refresh ]] || { echo "flip-probe needs refresh"; exit 2; }; refresh+=(/DGW_FLIP_PROBE);;
   # "flip-swap": the copy goes in turn to two buffers behind the UEFI picture and the pipe is flipped to the finished one (flip_swap.h).
   flip-swap) [[ ${1:-} == refresh ]] || { echo "flip-swap needs refresh"; exit 2; }; swap=(/DGW_FLIP_SWAP); refresh+=("${swap[@]}");;
   '') ;;
   *) exit 2;;
esac
# Sixth word: experimental completion one flip ahead of scanout.
case ${6:-} in
   flip-pipeline) [[ ${4:-} == flip-swap ]] || { echo "flip-pipeline needs flip-swap"; exit 2; }; refresh+=(/DGW_FLIP_PIPELINE);;
   '') ;;
   *) exit 2;;
esac
# Eighth word "vsync-irq": the VSync interrupt of the panel wakes the display thread (vsync_irq.h), off until its registry switch is set; counts like "why".
# Or "why": counts why refreshes were missed (refresh_thread.h).
case ${8:-} in vsync-irq) [[ ${7:-} == redirect ]] || { echo "vsync-irq needs redirect"; exit 2; }; refresh+=(/DGW_VSYNC_IRQ /DGW_WHY);; why) refresh+=(/DGW_WHY);; '') ;; *) exit 2;; esac
# Seventh word: experiment, the second flip-swap buffer in ordinary RAM.
case ${7:-} in
   ram-scan) [[ ${4:-} == flip-swap ]] || { echo "ram-scan needs flip-swap"; exit 2; }; swap+=(/DGW_RAM_SCAN); refresh+=(/DGW_RAM_SCAN);;
   # "redirect": the pixels of native primaries live in memory of the driver (vidpn.c, rd_*) and go to the pipe without a copy (flip_swap.h, fs_latch).
   redirect) [[ ${6:-} == flip-pipeline ]] || { echo "redirect needs flip-pipeline"; exit 2; }; refresh+=(/DGW_REDIRECT);;
   '') ;;
   *) exit 2;;
esac
# Ninth word "ddr-vote": a higher GPU bandwidth vote for some seconds, and the stop of the GPU without the GMU that bounds it (kmd.c, ddr_poll;
# hw_a710.c, hw_stop). Nothing until its registry switches are set. Needs the temperature.
vote=()
case ${9:-} in ddr-vote) [[ ${5:-} != ifpc-a && ${3:-} == temperature ]] || { echo "ddr-vote needs temperature and cannot be used with ifpc-a"; exit 2; }; vote=(/DGW_DDR_VOTE);; '') ;; *) exit 2;; esac
"${CC[@]}" /DGW_DISPLAY "${panel[@]}" "${refresh[@]}" "${vote[@]}" /Fo"$D/out/kmd_full.obj" "$D/kmd.c"
"${CC[@]}" /DGW_DISPLAY "${ifpc[@]}" "${vote[@]}" /Fo"$D/out/exec_full.obj" "$D/exec.c"
"${CC[@]}" /DGW_DISPLAY "${swap[@]}" "${vote[@]}" /Fo"$D/out/copy.obj" "$D/copy.c"
"${CC[@]}" /DGW_DISPLAY /DGG_RESET "${swap[@]}" "${ifpc[@]}" "${vote[@]}" /Fo"$D/out/hw_full.obj" "$G/hw_a710.c"
"${CC[@]}" "${refresh[@]}" /Fo"$D/out/display.obj" "$D/display.c"
for f in core hw_a710; do "${CC[@]}" /DGG_RESET /Fo"$D/out/$f.obj" "$G/$f.c"; done
link() { # variant, hw object, kmd object(s), extra libraries. libcntpr last: displib needs its cookie helpers.
   local v=$1 hw=$2 kmd=$3 ex=exec; shift 3
   if [ "$v" = full ]; then ex=exec_full; fi
   lld-link /nologo /dll /driver /machine:arm64 /subsystem:native /entry:GsDriverEntry /nodefaultlib /opt:ref /Brepro \
      /out:"$D/out/$v/garnetwddm.sys" "$D/out/$kmd.obj" "$D"/out/{"$ex",mmu,core,"$hw"}.obj "$W/Lib/$K/km/ARM64"/{displib,ntoskrnl,hal,bufferoverflowfastfailk}.lib "$@" "$W/Lib/$K/km/ARM64/libcntpr.lib"
}
link none hw_none kmd
link a710 hw_a710 kmd "$W/Lib/$K/km/ARM64/cng.lib"
link full hw_full kmd_full "$D/out/display.obj" "$D/out/copy.obj" "$W/Lib/$K/km/ARM64/cng.lib"
cp "$D/garnetwddm.inf" "$D/out/a710/"
cp "$D/garnetwddm_full.inf" "$D/out/full/garnetwddm.inf"
imports() { llvm-readobj --coff-imports "$1" | awk '/Symbol:/ {print $2}' | sort; }
if imports "$D/out/none/garnetwddm.sys" | grep -E '^(MmMapIoSpace|MmMapMemoryDumpMdl|MmGetVirtualForPhysical|HalGetBusData|HalTranslate|ZwMapViewOfSection)'; then echo "forbidden import"; exit 1; fi
if llvm-objdump -d "$D/out/none/garnetwddm.sys" | grep -wE 'smc|hvc|msr'; then echo "forbidden instruction"; exit 1; fi
for v in a710 full; do
   [ "$(llvm-objdump -d "$D/out/$v/garnetwddm.sys" | grep -cw smc)" = 1 ] || { echo "$v: expected exactly one smc"; exit 1; }
done
if imports "$D/out/a710/garnetwddm.sys" | grep -E '^MmMapLockedPagesSpecifyCache|^MmUnmapLockedPages'; then echo "display code in a710"; exit 1; fi
rm "$D"/out/*.obj
# Fault reproducer. Microsoft's D3DKMT headers, not the mingw copies.
mkdir "$D/out/inc"; cp "$S/Include/$K/shared/"{d3dkmthk,d3dukmdt,d3dkmdt}.h "$D/out/inc/"
"${MINGW:-$(ls -d "$HOME"/.local/opt/llvm-mingw-*-ucrt-*/bin | tail -1)}/aarch64-w64-mingw32-clang" -std=c11 -O1 -Wall -Wextra -Werror -static -I"$D" -isystem "$D/out/inc" \
   "$D/fault_client.c" -lgdi32 -o "$D/out/fault_client.exe"
rm -r "$D/out/inc"
echo "none imports:" $(imports "$D/out/none/garnetwddm.sys")
(cd "$D/out" && sha256sum */garnetwddm.sys)
if ((check)); then
    sha256sum "$D/out/a710/garnetgpu.fw"
    echo "Offline checks passed; no package created."
    exit 0
fi
python3 -I "$D/../../patches/catalog.py" capture "$K" "$@"
echo "BUILD PASS"
