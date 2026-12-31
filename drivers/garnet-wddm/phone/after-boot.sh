#!/bin/bash
# After a restart: waits for the new Windows boot, checks it, saves the evidence.   after-boot.sh <package dir>
# Start it before the restart or up to 5 min after. Read only on the phone.
umask 077; SD=$(cd "$(dirname "$0")" && pwd); . "$SD/link.sh"
PKG=${1:-}; PKG=${PKG%/}; WAIT=${WAIT:-1800}
N=$(sed -nE 's/^DriverVer.*0\.0\.([0-9]+)\.0.*/\1/Ip' "$PKG/garnetwddm.inf" 2>/dev/null | head -1)
[ -n "$N" ] || { echo 'usage: after-boot.sh <package dir>'; exit 2; }
echo "waiting for a new Windows boot (at most $((WAIT/60)) min)"
end=$((SECONDS+WAIT)); s=
while ((SECONDS<end)); do
  if dump_pending; then echo 'DO NOT TOUCH: crash dump pending (05c6:900e)'; exit 3; fi
  if link 1; then
    s=$(phone_state); up=$(g uptime)
    if grep -q '^STATE DONE' <<<"$s"; then ((up < SECONDS+300)) && break # started after this script, or shortly before
    else unlink_ssh; fi
  fi
  s=; sleep 5
done
[ -n "$s" ] || { echo 'FAIL: no new boot'; exit 1; }
b=$(g boot); echo "new boot $b. Hands off for about 2 min."
# Judge from 90 s on, when the desktop had time to come up
[ "${up:-0}" -ge 90 ] || sleep $((90-up))
link; s=$(phone_state)
L=$PKG.tests/boot-$(tr -d ':-' <<<"$b"); mkdir -p "$PKG.tests" && mkdir -m700 "$L" || { echo "STOP: $L exists: this boot was already checked"; exit 1; }
printf '%s\n' "$s" > "$L/state.txt"
timeout 90 ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\drivers\\garnet-wddm-v$N\\wddm_log.ps1 -First 4096" > "$L/log.txt" 2>&1
bad=()
want() { [[ $(g "$1") = "$2" ]] || bad+=("$1 $(g "$1") (want $2)"); }
grep -q '^STATE DONE' <<<"$s" || bad+=('state incomplete')
want device True; want version "0.0.$N.0"; want problem 0; want driver Running; want start 3; want whea 0; want crashes 0
[[ $(g explorer) = [1-9]* ]] || bad+=('no desktop'); [[ $(g dwmgpu) = [1-9]* ]] || bad+=('desktop not on the GPU'); [[ $(g rescue) = 0* ]] || bad+=("rescue $(g rescue)")
grep -q '^== counts' "$L/log.txt" || bad+=('driver log incomplete')
x=$(grep -oE '^(FAULT|LOST|RESET|STOP) [0-9]+' "$L/log.txt" | paste -sd' '); [ -z "$x" ] || bad+=("log: $x")
echo "version $(g version) mode $(g mode) whea $(g whea) crashes $(g crashes) $(g crash | sort -u | paste -sd,)"
if ((${#bad[@]})); then printf 'FAIL: %s\n' "${bad[@]}" | tee "$L/result.txt"; echo "$L"; exit 1; fi
echo 'BOOT PASS' | tee "$L/result.txt"; echo "$L"; echo 'Phone free.'
