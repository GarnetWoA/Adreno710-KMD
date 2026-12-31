# garnet-gmuboot (DIAG, PRIVATE — embeds Qualcomm GMU firmware via gmufw.h; never publish)

Minimal Adreno 710 GMU cold boot from Windows: clocks (GCC `0x162000` b16, GMU CFG `602`, hub CFG `603`) → W4 SID5→CB3 (see `../garnet-smmuw4`) with CACHE payload at IOVA `0x4000`, HFI queue table `0x60006000`, log `0x60002000` → ITCM/DTCM load + version check → prestart regs (KGSL gen7 `register_config` minus GBIF_HALT/VRB; GMU IRQs masked) → `SYSRESET=0`, poll `FW_INIT_RESULT&0x1ff==0x100` ≤100 ms. No PDC/RSCC/HFI.

IOCTLs (`\\.\GarnetGmuBoot`): STATUS `0x226080`, BOOT `0x226084`, HALT `0x226088` (SYSRESET=1 only), DUMP `0x22608c` (40 KiB of IOVA `0x60000000..0x60009fff`). Runner `tools/win/gmuboot.ps1 -Action Install|Status|Boot|Dump|Halt|Remove` (Dump → `gmudump.bin` next to driver).

Rules: precheck needs cold pristine GMU (SYSRESET 1, result 0, TCM_RET 0) → one BOOT per Windows boot. After release memory/mappings are never freed (GMU may DMA); unload leaks on purpose; reboot to clear. Pre-release failure rolls back everything. First run 2026-12-14 (`501cd2cb…`): result `0x100` in 2.5 ms, WHEA 0 (`docs/informes/GPU.md` §10).

Build: `gmufw.h` generated from `collect/gmu_gen70000.bin` (SHA256 `b2d3f0e2…042a`); `sh build.sh`.
