#!/bin/bash
# loads.sh <fresh evidence dir> [rounds] [arms]: smoothness of a D3D11 window at 120 Hz (cadence.sh) beside each background load, and what the display thread missed meanwhile.
# An arm that ends in 4 (mem4, idle4; build word ddr-vote) runs the same with bus level 4 of the GPU, for 180 s at most.
# Rounds interleave the arms, every second one backwards. Compare builds or settings only inside one boot, best with the same driver. About 40 s per arm. Screen on, no touch.
set -euo pipefail
umask 077
sd=$(cd "$(dirname "$0")" && pwd); root=$sd/../../..
out=${1:?fresh evidence directory}; rounds=${2:-3}; read -ra arms <<<"${3:-idle cpu mem disk gpu mix}"
bash "$sd/phone-status.sh" | tee /dev/stderr | grep -q '^FREE'
. "$sd/link.sh"; link 2
export RT_TEST=$root/collect/2026-12-28-umd-v87/rt_test.exe
mkdir -m700 "$out"
ps() { ssh "${O[@]}" "$T" "$1" | tr -d '\r'; } # the remote shell is PowerShell
# lost 3, why 15 (0 without GW_WHY), temperature
count='$t=(Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm).Copies; ((10..12 | %{[BitConverter]::ToUInt64($t,8*$_)}) + (16..30 | %{if($t.Length -eq 248){[BitConverter]::ToUInt64($t,8*$_)}else{0}}) + [BitConverter]::ToInt32($t,104)) -join " "'
scp -q "${O[@]}" "$sd/load.ps1" "$sd/awake.ps1" "$T:C:/Windows/Temp/"
ps "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\Windows\\Temp\\awake.ps1 -Seconds $((rounds*${#arms[@]}*90+120))" # else the screen goes off after 10 min without touch
vote() { ps "\$k=[Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SOFTWARE\GarnetWddm\Ddr',\$true,[Microsoft.Win32.RegistryOptions]::Volatile); \$k.SetValue('DdrVote',$1,'DWord')"; } # the driver looks once per second
trap 'vote 2 >/dev/null 2>&1; ps "New-Item -Force C:\drivers\loads\stop, C:\drivers\loads\sleep" >/dev/null 2>&1 || true' EXIT
ps '$o=Get-CimInstance Win32_OperatingSystem; "$($o.LastBootUpTime.ToString("s")) $((Get-PnpDeviceProperty -InstanceId ACPI\GRNT0710\0 -KeyName DEVPKEY_Device_DriverVersion).Data)"' | tee "$out/build.txt"
for ((r=1; r<=rounds; r++)); do
  order=("${arms[@]}"); if (( r%2==0 )); then order=(); for a in "${arms[@]}"; do order=("$a" "${order[@]}"); done; fi
  for a in "${order[@]}"; do
    d=$out/$a-$r; pid=; kind=${a%4}
    if [ "$kind" != "$a" ]; then vote $((180<<16|4)); sleep 3; fi
    if [ "$kind" != idle ]; then
      ssh "${O[@]}" "$T" "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\Windows\\Temp\\load.ps1 -Kind $kind" >"$d.load" 2>&1 & pid=$!
      for ((i=0; i<60; i++)); do grep -q '^LOADED' "$d.load" && break; kill -0 $pid 2>/dev/null || break; sleep 1; done
      grep -q '^LOADED' "$d.load" || { echo "STOP: load $a"; cat "$d.load"; exit 1; }
    fi
    before=$(ps "$count")
    bash "$sd/cadence.sh" "$d" >"$d.log" 2>&1 || { echo "STOP: cadence $a"; tail -5 "$d.log"; exit 1; }
    sleep 1; after=$(ps "$count")
    if [ -n "$pid" ]; then ps 'New-Item -Force C:\drivers\loads\stop | Out-Null'; wait $pid; grep -q '^END' "$d.load" && ! grep -q ERROR "$d.load" || { echo "STOP: load $a"; cat "$d.load"; exit 1; }; fi
    if [ "$kind" != "$a" ]; then vote 2; sleep 3; fi
    printf '%s\n%s\n' "$before" "$after" >"$d/counters.txt"
    echo "$a-$r $(cat "$d/summary.txt")"
  done
done
python3 -I "$sd/loads.py" "$out" | tee "$out/summary.txt"
