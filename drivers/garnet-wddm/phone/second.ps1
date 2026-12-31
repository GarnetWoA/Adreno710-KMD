# 0.0.50.0: disable and enable the driver in one boot. Is the parked GPU found intact, and does the basic display keep the screen?
# -Again: the driver is already stopped in this boot; only the second start.
param([string]$Out = 'C:\drivers\second', [switch]$Again)
$id = 'ACPI\GRNT0710\0'
New-Item -ItemType Directory -Force $Out | Out-Null
Remove-Item "$Out\*" -Force -ErrorAction SilentlyContinue
function Say($t) { $l = "$((Get-Date).ToString('HH:mm:ss.fff')) $t"; $l; Add-Content "$Out\out.txt" $l }
function Problem { [int](Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data }
function Sys($n) { (Get-CimInstance Win32_SystemDriver -Filter "Name='$n'").State }
function Whea { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime} -ErrorAction SilentlyContinue).Count }
function Trace($tag) {
    $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu -ErrorAction SilentlyContinue).Trace
    [IO.File]::WriteAllBytes("$Out\trace-$tag.bin", $t)
    $u = { param($i) [BitConverter]::ToUInt32($t, $i * 4) }
    $script:line = & $u 1; $script:second = [BitConverter]::ToUInt32($t, $script:at)
    Say ('{0}: entered {1} line {2} got {3:x} want {4:x} second {5} size {6}' -f $tag, (& $u 0), $script:line, (& $u 2), (& $u 3), $script:second, $t.Length)
}
$at = 628
function State($tag) { Say "$tag`: problem $(Problem) garnetwddm $(Sys garnetwddm) BasicDisplay $(Sys BasicDisplay) whea $(Whea)"
    Get-CimInstance Win32_VideoController | % { Say "   $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" } }
$svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
if (-not $Again -and (Problem) -ne 0 -or -not $Again -and (Sys garnetwddm) -ne 'Running') { Say 'SECOND FAIL: driver not running'; exit 1 }
State before; Trace before
Say 'DISABLE'; pnputil /disable-device $id | Out-Null; Say "rc $LASTEXITCODE"
Start-Sleep 5; State disabled; Trace disabled
$parked = $line -eq 0
$basic = (Sys BasicDisplay) -eq 'Running'
$start = (Get-ItemProperty $svc).Start
Set-ItemProperty $svc Start 3   # a build under test is installed with 4: PnP would not load it (problem 32)
Say 'ENABLE'; pnputil /enable-device $id | Out-Null; Say "rc $LASTEXITCODE"
Start-Sleep 8; State enabled; Trace enabled
$p = Problem
Set-ItemProperty $svc Start $start
if ($parked -and $basic -and $p -in 10, 43 -and $second -eq 1 -and $line -eq 0 -and (Sys BasicDisplay) -eq 'Running' -and (Whea) -eq 0) { Say 'SECOND PASS' }
else { Say "SECOND FAIL parked $parked basic $basic problem $p second $second line $line" }
