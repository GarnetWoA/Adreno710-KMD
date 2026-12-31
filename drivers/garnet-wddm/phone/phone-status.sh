#!/bin/bash
# One look at the phone, read only: phone-status.sh        Prints what it is doing and whether it may be touched.
SD=$(cd "$(dirname "$0")" && pwd); . "$SD/link.sh"
if dump_pending; then echo 'DO NOT TOUCH: crash dump pending (05c6:900e). No reset, no unplug.'; exit 3; fi
run=$(pgrep -Aaf '^(/bin/)?bash [^ ]*(phone/(go|gpustop|idle|after|after-boot|freezeloop)|opencode/chain[0-9]*)\.sh' | head -3)
if [ -z "$run" ]; then
    run=$(pgrep -Aaf '^([^ ]*/)?bash ([^ ]*/)?cadence\.sh( |$)' | head -1)
fi
# Both D3D12 runners cd to the probe directory and call us for their own preflight.
if [ -z "$run" ]; then
    while read -r pid cmd; do
        cwd=$(readlink "/proc/$pid/cwd")
        [[ $cwd == */collect/gpu/d3d12/* || $cwd == */Adreno710-D3D12 ]] || continue
        run="$pid $cmd"
        break
    done < <(pgrep -Aaf '^([^ ]*/)?bash ([^ ]*/)?run(-suite)?\.sh( |$)')
fi
if [ -n "$run" ]; then echo 'BUSY: test running, hands off'; echo "$run" | cut -c1-160; exit 4; fi # no SSH: it would add load to the test
if lsusb -d 18d1:d00d 2>/dev/null | grep -q .; then echo 'FASTBOOT: waiting for fastboot boot'; exit 0; fi
link 1 || { echo 'NO ANSWER: starting, off, or hung'; exit 1; }
s=$(phone_state)
grep -q '^STATE DONE' <<<"$s" || { echo 'NO STATE: Windows answers but the query failed'; exit 1; }
sed '/^STATE DONE/d' <<<"$s" | paste -sd' ' | fold -sw 110
[[ $(g rescue) = 0* ]] || echo "WARNING: rescue restart armed for $(g rescue | cut -d' ' -f2)"
[ "$(g start)" != 4 ] || echo 'NOTE: Start 4, the next boot will not load the GPU driver'
echo 'FREE: no test running from this PC'
