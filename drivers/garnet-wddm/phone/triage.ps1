# Evidence of a GPU failure as text files. Read only; run BEFORE any restart, driver stop or new install (the next start replaces the journal).
#   triage.ps1 -Out <new dir> [-Since <time>]   Called by triage.sh.
param([Parameter(Mandatory)][string]$Out, [datetime]$Since = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime)
$ErrorActionPreference = 'Continue'
New-Item -ItemType Directory $Out -ErrorAction Stop | Out-Null
function Save($name, [scriptblock]$what) { try { & $what 2>&1 | Out-File "$Out\$name" -Encoding utf8 -Width 4000 } catch { "ERROR $_" | Out-File "$Out\$name" -Encoding utf8 -Append } }
Save log.txt { & "$PSScriptRoot\wddm_log.ps1" -First 4096 }
Save trace.txt { & "$PSScriptRoot\gpu_reset_trace.ps1" }
# The Windows boot before this one: after a blue screen it is the one that failed. From 0.0.84.0.
Save log_prev.txt { & "$PSScriptRoot\wddm_log.ps1" -First 4096 -Previous }
Save trace_prev.txt { & "$PSScriptRoot\gpu_reset_trace.ps1" -Previous }
Save state.txt {
    $id = 'ACPI\GRNT0710\0'
    "time $((Get-Date).ToString('s')) boot $((Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('s')) since $($Since.ToString('s'))"
    "version $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion).Data) problem $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data) Start $((Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm).Start)"
    Get-CimInstance Win32_VideoController | ForEach-Object { "mode $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) $($_.CurrentRefreshRate)" }
    Get-Process dwm, explorer -ErrorAction SilentlyContinue | ForEach-Object { "process $($_.Name) $($_.Id) started $($_.StartTime.ToString('s')) modules $(($_.Modules | Where-Object ModuleName -match 'garnet|vulkan_free|warp').FileName -join ' ')" }
    Get-ScheduledTask -ErrorAction SilentlyContinue | Where-Object TaskName -like 'Garnet*' | ForEach-Object { "task $($_.TaskName) $($_.State)" }
}
# Only what has explained a failure so far. No Security log. No Windows Error Reporting: it logs old queued reports again with today's time.
Save events.txt {
    $q = @(
        @{ LogName = 'System'; StartTime = $Since; ProviderName = 'Microsoft-Windows-WHEA-Logger' }
        @{ LogName = 'System'; StartTime = $Since; Id = 41, 1001, 1074, 4101, 6008 }
        @{ LogName = 'Application'; StartTime = $Since; Id = 1000, 1002; ProviderName = 'Application Error', 'Application Hang' })
    $q | ForEach-Object { try { Get-WinEvent -FilterHashtable $_ -ErrorAction Stop } catch { if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { "ERROR $_" } } } |
        ForEach-Object { if ($_ -is [string]) { $_ } else { "$($_.TimeCreated.ToString('s')) $($_.ProviderName) $($_.Id) $(($_.Properties.Value | Where-Object { $_ -isnot [byte[]] }) -join '|' -replace '\s+', ' ')" } } | Sort-Object
}
Save dumps.txt { Get-ChildItem C:\drivers\dumps, C:\Windows\LiveKernelReports, C:\Windows\Minidump -Recurse -Filter *.dmp -ErrorAction SilentlyContinue | Where-Object LastWriteTime -ge $Since | Sort-Object LastWriteTime | ForEach-Object { "$($_.LastWriteTime.ToString('s')) $($_.Length) $($_.FullName)" } }
# Small dumps of GPU timeouts (0x117), also of the boot before: read by dbginfo.py. Windows moves them to its report queue.
Get-ChildItem C:\Windows\LiveKernelReports\WATCHDOG, C:\ProgramData\Microsoft\Windows\WER\ReportQueue -Recurse -Filter WATCHDOG-*.dmp -ErrorAction SilentlyContinue |
    Where-Object { $_.Length -lt 8MB -and $_.LastWriteTime -ge $Since.AddHours(-12) } | Sort-Object LastWriteTime | Select-Object -Last 3 | ForEach-Object { Copy-Item -LiteralPath $_.FullName "$Out\" }
$log = (Get-ItemProperty HKLM:\SOFTWARE\Garnet\Umd -ErrorAction SilentlyContinue).Log
if ($log -and (Test-Path -LiteralPath $log)) { Copy-Item -LiteralPath $log "$Out\umd.log" }
"TRIAGE READY $((Get-ChildItem $Out).Name -join ' ')"
