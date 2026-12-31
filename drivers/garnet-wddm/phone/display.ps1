# Who shows the desktop, and does it move? Read only, but it disarms the restart: an answer over SSH means the phone can be reached.
Unregister-ScheduledTask GarnetWddmRescue -Confirm:$false -ErrorAction SilentlyContinue
$id = 'ACPI\GRNT0710\0'
"problem $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data) version $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion).Data)"
Get-CimInstance Win32_SystemDriver | ? Name -in 'BasicDisplay', 'BasicRender', 'garnetwddm' | % { "$($_.Name) $($_.State)" }
Get-CimInstance Win32_VideoController | % { "video $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) $($_.CurrentRefreshRate) Hz" }
Get-Process dwm, explorer, LogonUI -ErrorAction SilentlyContinue | % { "$($_.ProcessName) $($_.Id) since $($_.StartTime.ToString('T')) cpu $([math]::Round($_.TotalProcessorTime.TotalSeconds, 1)) ours $($_.Modules.ModuleName -contains 'garnet_d3d11umd.dll')" }
(Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 3 -MaxSamples 1 -ErrorAction SilentlyContinue).CounterSamples | ? CookedValue -gt 0.05 | % { "$($_.InstanceName) $([math]::Round($_.CookedValue, 1))" }
$b = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-DxgKrnl-Admin'; StartTime = $b } -MaxEvents 5 -ErrorAction SilentlyContinue | % { "dxgkrnl $($_.TimeCreated.ToString('T')) $($_.Id) $($_.Message -replace '\s+', ' ')" }
Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1002; StartTime = $b } -MaxEvents 5 -ErrorAction SilentlyContinue | % { "crash $($_.TimeCreated.ToString('T')) $(($_.Message -split "`n")[0])" }
"boot $($b.ToString('s')) whea $(@(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-WHEA-Logger'; StartTime = $b } -ErrorAction SilentlyContinue).Count)"
