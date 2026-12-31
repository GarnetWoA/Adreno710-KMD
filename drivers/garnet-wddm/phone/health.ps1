param([datetime]$Since, [string]$Boot, [string]$Version)
$ErrorActionPreference = 'Stop'
$b = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
$id = 'ACPI\GRNT0710\0'
$v = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion).Data
$p = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data
function Events($filter) {
    try { Get-WinEvent -FilterHashtable $filter }
    catch { if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { throw } }
}
$w = @(Events @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=$b})
$c = @(Events @{LogName='Application';Id=1000;StartTime=$Since})
$r = @(Get-ScheduledTask | Where-Object TaskName -eq GarnetWddmRescue)
$start = (Get-ItemProperty HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm).Start
"boot $($b.ToString('s')) version $v problem $p whea $($w.Count) crashes $($c.Count) rescue $($r.Count) Start $start"
$w + $c | Format-List TimeCreated,Id,Message
if ($b.ToString('s') -ne $Boot -or $v -ne $Version -or $p -ne 0 -or $w.Count -or $c.Count -or $r.Count -or $start -ne 4) { throw 'health failed' }
foreach ($name in 'dwm','explorer') {
    if (-not ((Get-Process $name).Modules.ModuleName -contains 'garnet_d3d11umd.dll')) { throw "$name not accelerated" }
}
'HEALTH PASS'
