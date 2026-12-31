# Idle power of the whole phone on battery, from one step of the capacity counter to a later one: idle.ps1 -Label x [-Minutes 30], done at the fourth step. Read only, hands off.
# INVALID as a power figure (2026-12-31): RemainingCapacity lags the real charge and fell from 56 to 27 % at the next restart. DischargeRate read 0 on battery (2026-12-26).
param([string]$Label = 'x', [double]$Minutes = 30, [int]$Every = 5)
function Bat { Get-CimInstance -Namespace root\wmi BatteryStatus | Select-Object -First 1 }
function Screen { # awake.ps1 still holds it on; -File gives the caller the exit code
    if ((powercfg /requests | Out-String) -notmatch '(?s)DISPLAY:(?:(?!SYSTEM:).)*powershell') { "IDLE FAIL $Label nothing keeps the screen on"; exit 1 }
    $v = Get-CimInstance Win32_VideoController | Select-Object -First 1
    "screen $($v.Name) $($v.CurrentHorizontalResolution)x$($v.CurrentVerticalResolution)@$($v.CurrentRefreshRate) brightness $((Get-CimInstance -Namespace root\wmi WmiMonitorBrightness -EA SilentlyContinue).CurrentBrightness)"
}
Screen
$w = [Diagnostics.Stopwatch]::StartNew(); $last = (Bat).RemainingCapacity; $edges = @()
$cpu = New-Object Diagnostics.PerformanceCounter('Processor', '% Processor Time', '_Total'); $null = $cpu.NextValue(); $load = @(); $temp = @()
while ($w.Elapsed.TotalMinutes -lt $Minutes -and $edges.Count -lt 4) {
    Start-Sleep $Every; $b = Bat; $at = $w.Elapsed.TotalSeconds
    if ($b.PowerOnline) { "IDLE FAIL $Label charger connected"; exit 1 }
    $load += $cpu.NextValue()
    $c = (Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm -EA SilentlyContinue).Copies; if ($c) { $temp += [BitConverter]::ToInt32($c, 104) / 10 }
    if ($b.RemainingCapacity -ne $last) { $last = $b.RemainingCapacity; $edges += ,@($at, $last); "step at $([int]$at) s: $last mWh" }
}
Screen
if ($edges.Count -lt 3) { "IDLE FAIL $Label only $($edges.Count) steps"; exit 1 }
$a = $edges[0]; $z = $edges[-1]; $s = $z[0] - $a[0]; $mw = ($a[1] - $z[1]) * 3600 / $s
"IDLE $Label $([int]$mw) mW +- $([int]($mw * 60 / $s)), $($edges.Count) steps in $([int]$s) s; cpu $('{0:n1}' -f ($load | Measure-Object -Average).Average) %; GPU value first $($temp[0]) last $($temp[-1]) C (old if the driver is stopped)"
