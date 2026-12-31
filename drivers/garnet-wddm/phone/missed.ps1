# Refreshes that went by without the display thread seeing them. Screen on, nobody touches the phone. One line per window; the counters are written about once a second.
param([int]$Windows = 5, [int]$Seconds = 92)
function Lost { $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm).Copies; 10..12 | ForEach-Object { [BitConverter]::ToUInt64($t, 8 * $_) } }
function Why { $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm).Copies; if ($t.Length -eq 248) { 15..30 | ForEach-Object { [BitConverter]::ToUInt64($t, 8 * $_) } } }
"boot $((Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('yyyy-MM-ddTHH:mm:ss')) version $((Get-PnpDeviceProperty -InstanceId 'ACPI\GRNT0710\0' -KeyName DEVPKEY_Device_DriverVersion).Data)"
1..$Windows | ForEach-Object {
    $w = Why; $a = Lost; $t = [Diagnostics.Stopwatch]::StartNew(); Start-Sleep $Seconds; $b = Lost
    "window $_ $([math]::Round($t.Elapsed.TotalSeconds, 1)) s: gate $($b[0]-$a[0]) copy $($b[1]-$a[1]) other $($b[2]-$a[2])"
    $x = Why; if ($x) { '  why ' + ((1..15 | ForEach-Object { "$_=$($x[$_]-$w[$_])" }) -join ' ') } # refresh_thread.h, GW_WHY
}
'MISSED DONE'
