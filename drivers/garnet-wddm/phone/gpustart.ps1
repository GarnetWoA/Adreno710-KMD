# After gpustop.ps1 and a restart: enables the device again and runs exact compute. Start goes back to 4, so the next boot does not load the driver.
$id = 'ACPI\GRNT0710\0'; $svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
function Problem { [int](Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data }
function State { (Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State }
function Mode { $v = Get-CimInstance Win32_VideoController | ? Name -match 'Garnet|Adreno' | select -First 1; if ($v.CurrentRefreshRate) { "$($v.CurrentHorizontalResolution)x$($v.CurrentVerticalResolution) $($v.CurrentRefreshRate)" } }
if (Test-Path HKLM:\SOFTWARE\GarnetWddm\Ddr) { 'GPUSTART FAIL no restart since gpustop: the GPU has no power'; exit 1 } # volatile key
if ((Problem) -ne 22 -or (State) -eq 'Running') { "GPUSTART FAIL problem $(Problem) driver $(State), want 22 and Stopped"; exit 1 }
Set-ItemProperty $svc Start 3
try {
    pnputil /enable-device $id | Out-Null; "enable rc $LASTEXITCODE"
    $w = [Diagnostics.Stopwatch]::StartNew()
    while (((State) -ne 'Running' -or (Problem) -ne 0) -and $w.Elapsed.TotalSeconds -lt 30) { Start-Sleep -Milliseconds 300 }
} finally { Set-ItemProperty $svc Start 4 }
"started after $($w.ElapsedMilliseconds) ms: problem $(Problem) driver $(State)"
if ((Problem) -ne 0 -or (State) -ne 'Running') { 'GPUSTART FAIL'; exit 1 }
# PnP is ready before Windows publishes the adapter: wait for its display mode, as cycle.ps1 does.
while (-not ($m = Mode) -and $w.Elapsed.TotalSeconds -lt 45) { Start-Sleep -Milliseconds 500 }
"display after $($w.ElapsedMilliseconds) ms: $m"
if (-not $m) { 'GPUSTART FAIL display'; exit 1 }
& C:\drivers\garnet-wddm-a710\wddm_client.exe 100 C:\drivers\garnet-gpu-m2 | Select-Object -Last 1
if ($LASTEXITCODE -eq 0) { 'GPUSTART PASS' } else { 'GPUSTART FAIL compute'; exit 1 }
