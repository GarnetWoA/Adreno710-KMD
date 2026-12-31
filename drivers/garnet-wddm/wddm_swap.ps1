# Removes the old package after a boot, when Start=4 kept the driver unloaded (device problem 32). Works on G109; on G108 the device is absent.
$ErrorActionPreference = 'Stop'
$i = 'ACPI\GRNT0710\0'
$p = @(Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -eq 'garnetwddm.inf' })
if ($p.Count -ne 1) { throw "packages $($p.Count)" }
if ((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State -eq 'Running') { throw 'driver loaded: reboot first' }
pnputil.exe /delete-driver $p[0].Driver /uninstall
$rc = $LASTEXITCODE
# No rescan unless it is gone: a rescan could load what is left. 3010 (reboot wanted) is a failure too: reboot, run this again.
if ($rc -ne 0) { throw "pnputil failed: $rc" }
$left = @(Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -eq 'garnetwddm.inf' })
if ($left) { throw "package still present: $($left.Driver -join ', ')" }
'removed'; pnputil.exe /scan-devices | Out-Null; Start-Sleep 6
"problem $((Get-PnpDeviceProperty -InstanceId $i -KeyName DEVPKEY_Device_ProblemCode -ErrorAction SilentlyContinue).Data) service [$((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State)]"
Get-CimInstance Win32_SystemDriver | Where-Object Name -in 'BasicDisplay', 'BasicRender' | ForEach-Object { "$($_.Name) $($_.State)" }
