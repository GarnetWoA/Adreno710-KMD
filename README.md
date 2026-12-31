# Adreno 710 miniport for Garnet

[GarnetWoA](https://github.com/GarnetWoA/GarnetWoA) · [Installation guide](https://github.com/GarnetWoA/GarnetWoA/blob/main/docs/INSTALL.md)

This is the kernel driver for the [Adreno 710 graphics stack](https://github.com/GarnetWoA/GarnetWoA#graphics).
There is no installable GPU package in this repository.

Run the catalog tests from the repository root with
`python3 -I -B -m unittest discover -s patches`.
For miniport tests on Linux, prepare the WDK and SDK with `bash setup.sh`
in a sibling [GarnetKit](https://github.com/GarnetWoA/GarnetKit) checkout.
Set `TMPDIR` to an existing writable directory and run
`bash drivers/garnet-wddm/test.sh` here.

`drivers/garnet-wddm/surface.h` defines GGW2 validation for the miniport
and D3D11. Run the D3D11 host suite after changing this contract. The
miniport tests do not require a D3D11 checkout or a device.

Hardware builds need `gmufw.h` and `sqefw.h` under `drivers/garnet-gmuboot/`
and private `.deps/hfi` and `.deps/zap` inputs. These files are excluded.
Keep generated binaries and firmware local. Package management requires the
maintainer's private package records and device evidence.

## License

Original project code and documentation are available under the [MIT license](LICENSE).
Keep the copyright and permission notices when redistributing copies or substantial portions.
This grant excludes proprietary firmware, SDKs and third-party inputs.
