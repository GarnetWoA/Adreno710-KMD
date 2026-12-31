param([switch]$Resets) # the caller hung the GPU on purpose before: RESET in the log is expected
$ErrorActionPreference = 'Stop'
$d = 'C:\drivers\garnet-wddm-a710'; $c = "$d\wddm_client.exe"; $f = 'C:\drivers\garnet-gpu-m2'
function Test-Log { Start-Sleep 2; $l = & "$d\wddm_log.ps1" -First 0; "  $($l[0]); $($l[-1])"; if ($l[-1] -match 'ANALYZE' -and $l[-1] -notmatch '^ANALYZE: UNEXPECTED\s*$' <# f and 10: the hang guard worked #> -and -not ($Resets -and $l[-1] -match '^ANALYZE: RESET\s*$')) { $l; throw 'stop' } }
foreach ($n in 100, 1000) {
    $t = Get-Date; $o = & $c $n $f; "$n compute: exit $LASTEXITCODE, $([int]((Get-Date) - $t).TotalMilliseconds) ms, $($o[-2]), $($o[-1])"
    if ($LASTEXITCODE) { throw 'stop' }; Test-Log
}
$o = & $c 1000 $f cached; "1000 compute, cached memory: exit $LASTEXITCODE, $($o[-2]), $($o[-1])"; if ($LASTEXITCODE) { throw 'stop' }; Test-Log
$t = Get-Date; $o = & $c 1000; "1000 NOP: exit $LASTEXITCODE, $([int]((Get-Date) - $t).TotalMilliseconds) ms, $($o[-1])"; if ($LASTEXITCODE) { throw 'stop' }
$p = 1..2 | ForEach-Object { $q = Start-Process $c "300 $f" -PassThru -WindowStyle Hidden -RedirectStandardOutput "$d\par$_.txt"; $null = $q.Handle; $q }
$p | ForEach-Object { $null = $_.WaitForExit(60000) }
1..2 | ForEach-Object { "parallel $_`: exit $($p[$_ - 1].ExitCode), $((Get-Content "$d\par$_.txt" -Tail 2) -join ', ')" }
if ($p.ExitCode -ne 0) { throw 'stop' }; Test-Log
$k = Start-Process $c "100000 $f" -PassThru -WindowStyle Hidden -RedirectStandardOutput "$d\kill.txt"; $null = $k.Handle
Start-Sleep 2; "kill: was running $(-not $k.HasExited), $(Get-Content "$d\kill.txt" -Tail 1)"; Stop-Process $k -Force; Start-Sleep 1
$o = & $c 20 $f; "after the kill: exit $LASTEXITCODE, $($o[-1])"; if ($LASTEXITCODE) { throw 'after kill' }; Test-Log
$b = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
"boot $($b.ToString('s')) whea $(@(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-WHEA-Logger'; StartTime = $b } -ErrorAction SilentlyContinue).Count) problem $((Get-PnpDeviceProperty -InstanceId 'ACPI\GRNT0710\0' -KeyName DEVPKEY_Device_ProblemCode).Data) start $((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm).Start)"
'STRESS PASS'
