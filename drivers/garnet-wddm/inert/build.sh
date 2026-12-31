#!/bin/bash
# Unsigned inert garnetwddm.sys. Offline.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
W=$D/../../../tools/kmdf_toolchain/wdk/c
S=$D/../../../tools/kmdf_toolchain/sdk/c
K=10.0.26100.0
rm -rf "$D/out"; mkdir "$D/out"
clang-cl --target=aarch64-pc-windows-msvc /kernel /nologo /c /O2 /W4 /WX /std:c11 -Wno-unused-command-line-argument \
   /D_ARM64_ /D_WIN64 /D_M_ARM64=1 /D_KERNEL_MODE_ /DNT_TARGET_VERSION=0x0A00 /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 \
   /imsvc "$W/Include/$K/km/crt" /imsvc "$W/Include/$K/km" /imsvc "$S/Include/$K/shared" /imsvc "$W/Include/$K/shared" \
   /imsvc "$W/Include/wdf/kmdf/1.15" /Fo"$D/out/inert.obj" "$D/inert.c"
lld-link /nologo /dll /driver /machine:arm64 /subsystem:native /entry:FxDriverEntry /nodefaultlib /Brepro \
   /out:"$D/out/garnetwddm.sys" "$D/out/inert.obj" \
   "$W/Lib/$K/km/ARM64"/{ntoskrnl,hal,bufferoverflowfastfailk}.lib "$W/Lib/wdf/kmdf/ARM64/1.15"/{wdfldr,wdfdriverentry}.lib
# Nothing that maps hardware, connects an interrupt or talks to dxgkrnl.
if llvm-readobj --coff-imports "$D/out/garnetwddm.sys" | grep -E 'Symbol: (Mm|Hal|Io|Dxgk|Zw)'; then echo "forbidden import"; exit 1; fi
if llvm-objdump -d "$D/out/garnetwddm.sys" | grep -wE 'smc|hvc|msr'; then echo "forbidden instruction"; exit 1; fi
sha256sum "$D/out/garnetwddm.sys"
echo "BUILD PASS"
