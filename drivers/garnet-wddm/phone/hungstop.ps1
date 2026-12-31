# Stops the driver while a job that never ends is on the GPU, then starts it again and runs exact compute. -Dir: package folder with fault_client.exe.
param([string]$Dir, [int]$DelayMs = 500)
$id = 'ACPI\GRNT0710\0'; $svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
function Problem { [int](Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data }
function State { (Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State }
function Trace($tag) { $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu).Trace; $u = { param($a) [BitConverter]::ToUInt32($t, $a) }
    $script:op = & $u 220; $script:step = & $u 224; $script:line = & $u 4; $script:second = & $u 628; "$tag reset op $op step $step resets $(& $u 228) line $line second $second" }
function Whea { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime} -EA 0).Count }
if ((Problem) -ne 0 -or (State) -ne 'Running') { 'HUNGSTOP FAIL driver not running'; exit 1 }
$start = (Get-ItemProperty $svc).Start; Trace 'before'
$p = Start-Process "$Dir\fault_client.exe" hang -PassThru -NoNewWindow -RedirectStandardOutput "$Dir\hungstop.out"; Start-Sleep -Milliseconds $DelayMs
$alive = !$p.HasExited; "job alive $alive"; $w = [Diagnostics.Stopwatch]::StartNew()
pnputil /disable-device $id | Out-Null; "disable rc $LASTEXITCODE in $($w.ElapsedMilliseconds) ms"
while ((State) -ne 'Stopped' -and $w.Elapsed.TotalSeconds -lt 20) { Start-Sleep -Milliseconds 300 }
"stopped after $($w.ElapsedMilliseconds) ms: problem $(Problem) driver $(State) whea $(Whea)"; Trace 'stopped'; $sop = $op; $sline = $line
if (-not $p.WaitForExit(20000)) { $p.Kill(); 'client killed' }; Get-Content "$Dir\hungstop.out" -Tail 3
$stopped = (Problem) -eq 22 -and (State) -eq 'Stopped'
Set-ItemProperty $svc Start 3; pnputil /enable-device $id | Out-Null; "enable rc $LASTEXITCODE"
$w.Restart()
while (((State) -ne 'Running' -or (Problem) -ne 0) -and $w.Elapsed.TotalSeconds -lt 15) { Start-Sleep -Milliseconds 300 }
Set-ItemProperty $svc Start $start
"started: problem $(Problem) driver $(State) whea $(Whea)"; Trace 'started'
& C:\drivers\garnet-wddm-a710\wddm_client.exe 100 C:\drivers\garnet-gpu-m2 | select -Last 1; $c = $LASTEXITCODE
"stop took the hung path: $($sop -eq 4)"
if ($alive -and $stopped -and $sop -eq 4 -and $sline -eq 0 -and (Problem) -eq 0 -and (State) -eq 'Running' -and $second -eq 1 -and $step -eq 11 -and $line -eq 0 -and $c -eq 0 -and (Whea) -eq 0) { 'HUNGSTOP PASS' } else { 'HUNGSTOP FAIL'; exit 1 }
