# Adreno 710 miniport for Garnet

Run `bash drivers/garnet-wddm/test.sh` from this repository on Linux.
`tools/kmdf_toolchain` points to the sibling `GarnetKit` checkout. Prepare
its WDK and SDK with `GarnetKit/setup.sh` if they are missing.

`drivers/garnet-wddm/surface.h` defines GGW2 validation for the miniport
and D3D11. Run the D3D11 host suite after changing this contract. The
miniport tests do not require a D3D11 checkout or a device.

This source snapshot omits proprietary firmware, private package records and device evidence. Hardware builds and GMU tests require locally supplied gmufw.h and sqefw.h under drivers/garnet-gmuboot/, plus private .deps/hfi and .deps/zap inputs. Keep generated binaries and firmware local. Package management requires the maintainer workspace.
