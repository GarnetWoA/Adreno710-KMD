# What happened in the Modern Standby periods since -Hours ago. Read only, except powercfg's own report in a new file under C:\Windows\Temp. Elevated, over SSH, screen on.
# One block per period: every named field of events 506 (enter) and 507 (exit), then what broke after it. Then driver, network, battery and sleep study.
# Run it BEFORE a new install or driver stop: both start the driver's log again.
param([double]$Hours = 3)
$ErrorActionPreference = 'Continue'
$since = (Get-Date).AddHours(-$Hours)
function Fields($e) { $x = [xml]$e.ToXml(); ($x.Event.EventData.Data | Where-Object { $_.Name } | ForEach-Object { "$($_.Name)=$($_.'#text')" }) -join ' ' }
function Events($log, $provider, $id) { $f = @{ LogName = $log; StartTime = $since }; if ($provider) { $f.ProviderName = $provider }; if ($id) { $f.Id = $id }; @(Get-WinEvent -FilterHashtable $f -ErrorAction SilentlyContinue | Sort-Object TimeCreated) }
$os = Get-CimInstance Win32_OperatingSystem
"now $(Get-Date -f 'yyyy-MM-ddTHH:mm:ss') boot $($os.LastBootUpTime.ToString('yyyy-MM-ddTHH:mm:ss'))"
$n = 0
foreach ($e in Events 'System' 'Microsoft-Windows-Kernel-Power' (506, 507)) {
    if ($e.Id -eq 506) { $n++; "== period $n" }
    "$($e.TimeCreated.ToString('HH:mm:ss.fff')) $(if ($e.Id -eq 506) { 'ENTER' } else { 'EXIT' }) $(Fields $e)"
}
"PERIODS $n"
'== errors and warnings'
foreach ($e in Events 'System' $null $null | Where-Object { $_.Level -in 1, 2, 3 } | Select-Object -Last 40) {
    "$($e.TimeCreated.ToString('HH:mm:ss')) $($e.ProviderName) $($e.Id) $((($e.Message -split "`n")[0]).Trim())"
}
'== driver'
Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.Problem -ne 'CM_PROB_NONE' } | ForEach-Object { "PROBLEM $($_.InstanceId) $($_.Problem)" }
$d = Get-PnpDevice -InstanceId 'ACPI\GRNT0710\0' -ErrorAction SilentlyContinue
"gpu $($d.Status) version $((Get-PnpDeviceProperty -InstanceId 'ACPI\GRNT0710\0' -KeyName DEVPKEY_Device_DriverVersion -ErrorAction SilentlyContinue).Data) power $((Get-PnpDeviceProperty -InstanceId 'ACPI\GRNT0710\0' -KeyName DEVPKEY_Device_PowerData -ErrorAction SilentlyContinue).Data[4])"
Get-Process dwm, explorer, LogonUI -ErrorAction SilentlyContinue | ForEach-Object { "$($_.Name) $($_.Id) since $($_.StartTime.ToString('HH:mm:ss'))" }
'== network'
foreach ($e in Events 'Microsoft-Windows-WLAN-AutoConfig/Operational' $null (8001, 8003, 11001, 11004)) { "$($e.TimeCreated.ToString('HH:mm:ss')) WLAN $($e.Id)" } # no names of networks
'== battery'
Get-CimInstance -Namespace root\wmi BatteryStatus -ErrorAction SilentlyContinue | ForEach-Object { "remaining $($_.RemainingCapacity) mWh discharge $($_.DischargeRate) charge $($_.ChargeRate) online $($_.PowerOnline)" }
'== requests'
powercfg /requests | Where-Object { $_ -match '\S' -and $_ -notmatch '^None' }
$r = "C:\Windows\Temp\garnet-sleep-$(Get-Date -f yyyyMMdd-HHmmss).xml"
powercfg /sleepstudy /duration 1 /xml /output $r | Out-Null
if (Test-Path $r) { "SLEEPSTUDY $r $((Get-Item $r).Length)" } else { 'SLEEPSTUDY none' }
'STANDBY REPORT DONE'
