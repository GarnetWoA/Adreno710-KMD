# Build word ddr-vote: does the GPU lose its power without the GMU? Stops the driver with StopTest = 1 (hw_a710.c, hw_stop), idle or with a job that never ends (-Hung).
# Afterwards there is no GPU until a restart: Start stays 4, the device stays disabled. -Dir: package folder with fault_client.exe and wddm_log.ps1.
param([Parameter(Mandatory)][string]$Dir, [switch]$Hung)
$id = 'ACPI\GRNT0710\0'; $svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
function Problem { [int](Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data }
function State { (Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State }
function Whea { try { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime} -EA Stop).Count } catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { 0 } else { "query failed: $_" } } }
function Resets { [BitConverter]::ToUInt32((Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu).Trace, 228) }
if ((Problem) -ne 0 -or (State) -ne 'Running') { 'GPUSTOP FAIL driver not running'; exit 1 }
Set-ItemProperty $svc Start 4
$k = [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SOFTWARE\GarnetWddm\Ddr', $true, [Microsoft.Win32.RegistryOptions]::Volatile) # gone after a restart
$k.SetValue('StopTest', 1, 'DWord'); $k.Close()
$alive = $true; $hang = $true; $resets = Resets
if ($Hung) { $p = Start-Process "$Dir\fault_client.exe" hang -PassThru -NoNewWindow -RedirectStandardOutput "$Dir\gpustop.out"; Start-Sleep -Milliseconds 500; $alive = !$p.HasExited; "job alive $alive" }
$w = [Diagnostics.Stopwatch]::StartNew()
pnputil /disable-device $id | Out-Null; "disable rc $LASTEXITCODE in $($w.ElapsedMilliseconds) ms"
while ((State) -ne 'Stopped' -and $w.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 300 }
$pr = Problem; $st = State; "stopped after $($w.ElapsedMilliseconds) ms: problem $pr driver $st"
"last step $([BitConverter]::ToUInt32((Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu).Trace, 224)) (108 = all)"
$log = & "$Dir\wddm_log.ps1" -First 4096 | Out-String -Stream
$a = $log | Select-String '^ *\d+ DISPLAY +3b +([0-9a-f]+) +([0-9a-f]+)' | Select-Object -Last 1; $b = $log | Select-String '^ *\d+ DISPLAY +3c +([0-9a-f]+)' | Select-Object -Last 1
"$a"; "$b"
Start-Sleep 20 # Windows goes on without the GPU
if ($Hung) { if (-not $p.WaitForExit(20000)) { $p.Kill() }; $o = Get-Content "$Dir\gpustop.out"; $o | Select-Object -Last 3; $hang = [bool]($o -match 'job entered 1, passed the wait 0') } # our job was on the GPU and never ended
$wh = Whea; "whea $wh"; $same = (Resets) -eq $resets; "GPU resets meanwhile: $(-not $same)" # a timeout of Windows before the stop would have ended the job
if (-not $a -or -not $b) { 'GPUSTOP FAIL no result in the log'; exit 1 }
$r = [Convert]::ToUInt64($a.Matches[0].Groups[1].Value, 16); $g = [Convert]::ToUInt64($a.Matches[0].Groups[2].Value, 16); $busy = [Convert]::ToUInt64($b.Matches[0].Groups[1].Value, 16)
"result $($r -shr 32) step $(($r -shr 8) -band 0xff) proof $('{0:x}' -f ($r -band 0xff)) GDSCR $('{0:x8} -> {1:x8}' -f ($g -shr 32), ($g -band 0xffffffffL)) busy $('{0:x}' -f $busy)"
if (($r -shr 32) -eq 1 -and ($r -band 0xff) -eq 0x7f -and -not ($g -band 0x80000000L) -and $alive -and $hang -and $same -and ($busy -ne 1) -eq [bool]$Hung -and $pr -eq 22 -and $st -eq 'Stopped' -and $wh -is [int] -and $wh -eq 0) { 'GPUSTOP PASS' } else { 'GPUSTOP FAIL'; exit 1 }
