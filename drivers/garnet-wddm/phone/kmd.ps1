# Installs $Dir, bring-up trace, then kernel driver jobs. Stops at the first failure.
param([Parameter(Mandatory=$true)][string]$Dir, [switch]$DriverOnly) # DriverOnly: no D3D11 driver, so no normal program uses the GPU
$ErrorActionPreference = 'Stop'
$c = 'C:\drivers\garnet-wddm-a710\wddm_client.exe'; $f = 'C:\drivers\garnet-gpu-m2'
# The first save after a reboot needs the old values. Never delete ThisBoot or the saved copies.
$versionLine = Select-String -Path "$Dir\garnetwddm.inf" -Pattern '^DriverVer=.*?,0\.0\.(\d+)\.0\s*$'
if (!$versionLine) { throw 'missing DriverVer' }
$keeps = [int]$versionLine.Matches[0].Groups[1].Value -ge 84
foreach ($key in 'GarnetGpu','GarnetWddm') {
    $k = "HKLM:\SOFTWARE\$key"
    if (!(Test-Path $k)) { continue }
    $clear = @('Copies')
    if ($key -eq 'GarnetGpu') { $clear = @('HangFirst','HangLast') }
    if (!$keeps -or (Test-Path "$k\ThisBoot")) {
        $clear += $(if ($key -eq 'GarnetGpu') { 'Trace' } else { 'Log' })
    }
    foreach ($value in $clear) {
        if ($value -in (Get-Item $k).Property) { Remove-ItemProperty $k $value }
    }
}
$bad = $null
try { & "$Dir\wddm_install.ps1" -Dir $Dir -DriverOnly:$DriverOnly 6>&1 } catch { $bad = $_ }
$t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu -ErrorAction SilentlyContinue).Trace
if (-not $t -or ($keeps -and !(Test-Path 'HKLM:\SOFTWARE\GarnetGpu\ThisBoot'))) { throw "no new trace; $bad" }
$w = 0..49 | ForEach-Object { [BitConverter]::ToUInt32($t, 4 * $_) }
'trace entered {0} line {1} got {2:x} want {3:x}; gate {4}' -f $w[0], $w[1], $w[2], $w[3], (($w[4..21] | ForEach-Object { '{0:x}' -f $_ }) -join ' ')
& "$Dir\wddm_log.ps1" -First 3
if ($bad) { throw $bad }
$warm = $t.Length -ge 632 -and [BitConverter]::ToUInt32($t, 628) -eq 1 -and [BitConverter]::ToUInt32($t, 224) -eq 11 # took over the GPU of an earlier image
"warm $warm"
if (($w[0] -ne 15 -and -not $warm) -or $w[1]) { throw 'bring-up not clean' }
'CB4 SCTLR {0:x}' -f $w[49]
if ($w[49] -ne 0x127) { throw 'HUPCF not set' }
& $c 1; if ($LASTEXITCODE) { throw 'NOP job failed' }
& $c 1 $f; if ($LASTEXITCODE) { throw 'compute failed' }
& $c 1 $f cached; if ($LASTEXITCODE) { throw 'cached compute failed' }
# Disarm locally even if the SSH reply is lost. Keep rescue on bring-up failure.
Get-ScheduledTask | Where-Object TaskName -eq GarnetWddmRescue | Unregister-ScheduledTask -Confirm:$false
if (Get-ScheduledTask | Where-Object TaskName -eq GarnetWddmRescue) { throw 'rescue still armed' }
'rescue tasks 0'
'KMD PASS'
