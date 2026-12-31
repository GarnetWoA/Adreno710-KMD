# Host only: PnP is ready before the desktop. gpustart.ps1 must wait for the display mode, and fail without it (45 s).
$ErrorActionPreference = 'Stop'
$s = @{} # shared: $script: in these functions would mean gpustart.ps1
function Test-Path { $false }
function Set-ItemProperty($path,$name,$value) { $s.start = $value }
function pnputil { $s.enabled = $true; $global:LASTEXITCODE = 0 }
function Get-PnpDeviceProperty { @{Data=if ($s.enabled) { 0 } else { 22 }} }
function Get-CimInstance($class) {
    if ($class -eq 'Win32_SystemDriver') { return @{State=if ($s.enabled) { 'Running' } else { 'Stopped' }} }
    if ($class -ne 'Win32_VideoController') { throw $class }
    [pscustomobject]@{Name='Basic';CurrentHorizontalResolution=1080;CurrentVerticalResolution=2400;CurrentRefreshRate=60}
    $s.polls++
    [pscustomobject]@{Name='Garnet';CurrentHorizontalResolution=1080;CurrentVerticalResolution=2400;CurrentRefreshRate=if ($s.polls -ge $s.ready) { 120 }}
}
function Compute { $s.ran = $s.polls; $global:LASTEXITCODE = 0 }
Set-Alias 'C:\drivers\garnet-wddm-a710\wddm_client.exe' Compute
foreach ($c in @(3, 3, 'GPUSTART PASS'), @([int]::MaxValue, 0, 'GPUSTART FAIL display')) {
    $s.enabled = $false; $s.polls = $s.start = $s.ran = 0; $s.ready = $c[0]
    $out = & "$PSScriptRoot/gpustart.ps1"
    if ($s.start -ne 4 -or $s.ran -ne $c[1] -or $out[-1] -ne $c[2]) { throw "want $($c[2]), ran $($s.ran) start $($s.start): $out" }
}
'GPUSTART wait PASS'
