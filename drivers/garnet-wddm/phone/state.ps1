# Read only. One "key value" line per fact; the PC decides.
$ErrorActionPreference = 'Stop'
$id = 'ACPI\GRNT0710\0'; $svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
function Count($f) { try { @(Get-WinEvent -FilterHashtable $f).Count } catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { 0 } else { throw } } }
$b = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
"boot $($b.ToString('s'))"
"uptime $([int]([Environment]::TickCount / 1000))" # not from the clock: Windows corrects it after the first network sync
"device $([bool](Get-PnpDevice -InstanceId $id -PresentOnly -EA 0))"
"version $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion -EA 0).Data)"
"problem $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode -EA 0).Data)"
"driver $((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State)"
"start $((Get-ItemProperty $svc -EA 0).Start)"
"explorer $(@(Get-Process explorer -EA 0).Count)"
"dwmgpu $(@(Get-Process dwm -EA 0 | ? { $_.Modules.ModuleName -contains 'garnet_d3d11umd.dll' }).Count)"
$v = Get-CimInstance Win32_VideoController | select -First 1
"mode $($v.CurrentHorizontalResolution)x$($v.CurrentVerticalResolution)@$($v.CurrentRefreshRate)"
"whea $(Count @{LogName='System'; ProviderName='Microsoft-Windows-WHEA-Logger'; StartTime=$b})"
"crashes $(Count @{LogName='Application'; ProviderName='Application Error'; Id=1000; StartTime=$b})"
$r = @(Get-ScheduledTask | ? TaskName -eq GarnetWddmRescue)
try { Get-WinEvent -FilterHashtable @{LogName='Application'; ProviderName='Application Error'; Id=1000; StartTime=$b} | % { "crash $($_.Properties[0].Value)" } } catch { }
"rescue $($r.Count) $(if ($r) { ($r | Get-ScheduledTaskInfo).NextRunTime.ToString('s') })"
'STATE DONE'
