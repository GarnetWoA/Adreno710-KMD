#!/bin/bash
# Three unsigned drivers from the same shell and core, and their clients. Offline.
#   out/fake/garnetgpu.sys  M1, simulated GPU (hw_fake.c); must not be able to reach hardware
#   out/a710/garnetgpu.sys  real GPU (hw_a710.c); needs garnetgpu.fw (PRIVATE, Qualcomm firmware)
#   out/e3/garnetgpu.sys    tests E3a and E3b: the same with the driver window at 0xc0000000 and the client heap from VA 0
#   out/reset/garnetgpu.sys a710 plus GG_IOC_RESET, the GPU reset trial; client gpu_reset.exe
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=$D/../../tools/kmdf_toolchain/wdk/c
S=$D/../../tools/kmdf_toolchain/sdk/c
K=10.0.26100.0
MINGW=${MINGW:-$(ls -d "$HOME"/.local/opt/llvm-mingw-*-ucrt-*/bin | tail -1)}
rm -rf "$D/out"
mkdir -p "$D/out/fake" "$D/out/a710" "$D/out/e3" "$D/out/reset"

# Warnings count only in our files: the WDK headers are system headers.
driver() { # output, hardware layer, defines, extra libraries
   local O=$D/out/$1 hw=$2 defs=$3 f; shift 3
   for f in core shell "hw_$hw"; do
      clang-cl --target=aarch64-pc-windows-msvc /kernel /nologo /c /O2 /W4 /WX /std:c11 -Wno-unused-command-line-argument \
         /D_ARM64_ /D_WIN64 /D_M_ARM64=1 /D_KERNEL_MODE_ /DNT_TARGET_VERSION=0x0A00 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 $defs ${GG_PRIV:+/DGG_PRIV=$GG_PRIV} /I"$D/out/a710" \
         /imsvc "$W/Include/$K/km/crt" /imsvc "$W/Include/$K/km" /imsvc "$S/Include/$K/shared" /imsvc "$W/Include/$K/shared" \
         /imsvc "$W/Include/wdf/kmdf/1.15" /Fo"$O/$f.obj" "$D/$f.c"
   done
   lld-link /nologo /dll /driver /machine:arm64 /subsystem:native /entry:FxDriverEntry /nodefaultlib /Brepro \
      /out:"$O/garnetgpu.sys" "$O"/{core,shell,"hw_$hw"}.obj \
      "$W/Lib/$K/km/ARM64"/{ntoskrnl,hal,bufferoverflowfastfailk}.lib "$W/Lib/wdf/kmdf/ARM64/1.15"/{wdfldr,wdfdriverentry}.lib "$@"
}
imports() { llvm-readobj --coff-imports "$1" | awk '/Symbol:/ {print $2}' | sort; }

driver fake fake ""
if imports "$D/out/fake/garnetgpu.sys" | grep -E '^(MmMapIoSpace|MmMapMemoryDumpMdl|MmGetVirtualForPhysical|HalGetBusData|HalTranslate|ZwMapViewOfSection|IoGetDeviceObjectPointer)'; then
   echo "forbidden import"; exit 1
fi
if llvm-objdump -d "$D/out/fake/garnetgpu.sys" | grep -wE 'smc|hvc|msr'; then echo "forbidden instruction"; exit 1; fi

python3 -I "$D/gen.py" "$D/out/a710"
driver a710 a710 "" "$W/Lib/$K/km/ARM64/cng.lib"
driver e3 a710 "/DGG_E3 /DGG_VA_START=0ull" "$W/Lib/$K/km/ARM64/cng.lib"
driver reset a710 "/DGG_RESET" "$W/Lib/$K/km/ARM64/cng.lib"
echo "a710 imports:" $(imports "$D/out/a710/garnetgpu.sys")
# One SMC site, in pas(); its function IDs and PAS 13 are constants.
for v in a710 e3 reset; do [ "$(llvm-objdump -d "$D/out/$v/garnetgpu.sys" | grep -cw smc)" = 1 ] || { echo "expected exactly one smc"; exit 1; }; done

for t in fake/gpu_m1 a710/gpu_m2 a710/gpu_m3 reset/gpu_reset; do
   "$MINGW/aarch64-w64-mingw32-clang" $([ $t = reset/gpu_reset ] && echo "-DGG_RESET -Wno-unused-function") -std=c11 -O1 -Wall -Wextra -Werror -static -I"$D" "$D/${t#*/}.c" -lntdll -o "$D/out/$t.exe"
done
(cd "$D/out" && sha256sum fake/garnetgpu.sys fake/gpu_m1.exe a710/garnetgpu.sys a710/garnetgpu.fw a710/gpu_m{2,3}.exe e3/garnetgpu.sys reset/garnetgpu.sys reset/gpu_reset.exe)
echo "BUILD PASS"
