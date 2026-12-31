# DRAFT, never run. Installs a trial package made by package.sh on ACPI\GRNT0710. Elevated, over SSH, trial image G109 only.
# Reads the variant from the INF: "a710" leaves the screen to BasicDisplay, "full" takes it. Checks every file against SHA256SUMS.
# Arms a restart first and leaves it armed: the operator disarms it after checking remote access.
#   -CheckOnly    checks only     -RescueDrill  arm the restart only (no package, any image)
#   -DriverOnly   a710 without the user-mode driver, to test the kernel driver alone
[CmdletBinding()]
param(
    [string]$Dir = $PSScriptRoot,
    [string]$CertThumbprint,
    [ValidateRange(3, 60)][int]$RescueMinutes = 10,
    [switch]$CheckOnly,
    [switch]$DriverOnly,
    [switch]$RescueDrill
)
$ErrorActionPreference = 'Stop'
$id = 'ACPI\GRNT0710\0'
$task = 'GarnetWddmRescue'
$graphics = 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers'
$service = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'

if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run elevated.' }
function Set-Rescue {
    # If the new build takes the screen or SSH away: no load at the next boot, and a restart. sc fails quietly when there is no service.
    $action = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -Argument '/c sc.exe config garnetwddm start= disabled & shutdown.exe /r /f /t 0'
    $trigger = New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes($RescueMinutes)
    # Phone runs on battery: the default settings would skip the task.
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    Register-ScheduledTask -TaskName $task -Action $action -Trigger $trigger -Settings $settings -User 'SYSTEM' -RunLevel Highest -Force | Out-Null
    $next = (Get-ScheduledTaskInfo -TaskName $task).NextRunTime
    if (-not $next) { throw 'Restart task has no next run time.' }
    Write-Host "Restart armed for $($next.ToString('s')). Disarm: Unregister-ScheduledTask $task -Confirm:`$false"
}
if ($RescueDrill) { Set-Rescue; return }

# A hibernated or fast-startup kernel would resume with this driver loaded under the known-good image.
$power = 'HKLM:\SYSTEM\CurrentControlSet\Control\Power'
$p = Get-ItemProperty $power
$hibernate = if ($null -ne $p.HibernateEnabled) { $p.HibernateEnabled } else { $p.HibernateEnabledDefault }
$hiberboot = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Power').HiberbootEnabled
# Fast startup needs hibernation; HiberbootEnabled may stay 1 after /hibernate off.
if ($hibernate -ne 0) { throw "Hibernation=$hibernate fast startup=$hiberboot; run: powercfg /hibernate off, then restart." }
# Sleep loses the GPU and the next packet then stops Windows. The last two hex values are the AC and DC settings in any language.
$sleep = @([regex]::Matches((powercfg.exe /query SCHEME_CURRENT SUB_SLEEP STANDBYIDLE | Out-String), '0x[0-9a-fA-F]{8}').Value) | Select-Object -Last 2
if (@($sleep).Count -ne 2 -or @($sleep | Where-Object { $_ -ne '0x00000000' })) { throw "Sleep timeouts (AC, DC) = $sleep; run: powercfg /change standby-timeout-ac 0; powercfg /change standby-timeout-dc 0" }
if (-not ((bcdedit.exe /enum '{current}') -match '^testsigning\s+\S+' -notmatch '\sNo$')) { throw 'Test mode is off.' }
if (-not (Get-PnpDevice -InstanceId $id -PresentOnly -ErrorAction SilentlyContinue)) { throw "$id not present: not the trial image." }
$problem = (Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_ProblemCode').Data
# After a live removal Windows reports 0 with no driver until the next boot.
$bound = (Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_DriverInfPath').Data
if ($problem -ne 28 -and ($problem -ne 0 -or $bound)) { throw "$id problem code $problem, expected 28 (no driver). 12 = resource conflict." }
$old = @(Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -eq 'garnetwddm.inf' })
if ($old) { throw "Package already staged ($($old.Driver -join ', ')); remove it first." }
$running = @(Get-CimInstance Win32_SystemDriver | Where-Object State -eq 'Running')
if ($running.Name -notcontains 'BasicDisplay') { throw 'BasicDisplay is not running.' }
if ($running | Where-Object Name -match '^Garnet(Gpu|GmuBoot|Scm)$') { throw 'A Garnet GPU driver is loaded; two owners.' }
# Zap check 2 (DESIGN.md section 6.4), same as gpu_m2.ps1: no other client of the secure image loader.
$pil = @($running | Where-Object { "$($_.Name) $($_.PathName)" -match 'qcpil|qctree|qcscm|cdsp' })
if ($pil) { throw "Secure loader client present: $($pil.Name -join ', ')" }
if (-not $env:SSH_CONNECTION) { throw 'Run over SSH: the screen may go black.' }
$text = Get-Content -LiteralPath (Join-Path $Dir 'garnetwddm.inf')
$umd = @($text | ForEach-Object { if ($_ -match '^(\S+)=1 ; umd') { $Matches[1] } }) # as the INF lists them
if ($umd.Count -lt 2) { throw 'No user-mode files in the INF.' }
$files = @('garnetwddm.inf', 'garnetwddm.sys') + $(if (-not $DriverOnly) { $umd })
$sums = @{}
foreach ($l in Get-Content -LiteralPath (Join-Path $Dir 'SHA256SUMS')) { if ($l -match '^([0-9a-f]{64}) [ *](.+)$') { $sums[$Matches[2]] = $Matches[1] } }
foreach ($f in $files) {
    $p = Join-Path $Dir $f
    if (-not (Test-Path -LiteralPath $p)) { throw "Missing $f in $Dir (a710 can go without the user-mode driver: -DriverOnly)" }
    if (-not $sums[$f] -or (Get-FileHash -LiteralPath $p).Hash -ne $sums[$f]) { throw "$f is not the file in SHA256SUMS." }
}
$version = ([regex]::Match(($text -join "`n"), 'DriverVer=[\d/]+,([\d.]+)')).Groups[1].Value
$full = [bool]($text -match '^; A710 WDDM package with display')
if ($full -and $DriverOnly) { throw 'The full variant needs its user-mode driver.' }
$cert = if ($CertThumbprint) { Get-Item "Cert:\LocalMachine\My\$CertThumbprint" } else {
    Get-ChildItem Cert:\LocalMachine\My | Where-Object { $_.Subject -in 'CN=GARNET TEST SIGNING 2020', 'CN=Garnet Test Signing' } | Select-Object -First 1
}
if (-not $cert) { throw 'Garnet test signing certificate not found in LocalMachine\My.' }

$path = Join-Path $Dir ('wddm_{0:yyyyMMdd_HHmmss}.log' -f (Get-Date))
$file = [IO.FileStream]::new($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read, 4096, [IO.FileOptions]::WriteThrough)
function Log([string]$line) {
    $bytes = [Text.Encoding]::ASCII.GetBytes("$line`r`n")
    $file.Write($bytes, 0, $bytes.Length)
    $file.Flush($true)
    Write-Host $line
}
try {
    Log "package $version $(if ($full) { 'full' } else { 'a710' })$(if ($DriverOnly) { ' driver only' })"
    Log "build $([Environment]::OSVersion.Version) boot $((Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('s')) instance $id"
    Get-PnpDevice -Class Display -PresentOnly -ErrorAction SilentlyContinue | ForEach-Object { Log "display $($_.Status) $($_.InstanceId) $($_.FriendlyName)" }
    Get-CimInstance Win32_SystemDriver | Where-Object Name -in 'BasicDisplay', 'BasicRender' | ForEach-Object { Log "service $($_.Name) $($_.State)" }
    $crash = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
    Log "CrashDumpEnabled=$($crash.CrashDumpEnabled) AutoReboot=$($crash.AutoReboot)"
    bcdedit.exe /enum '{current}' | ForEach-Object { Log "bcd $_" }
    if ($CheckOnly) { Log 'CHECK PASS'; return }

    $stage = Join-Path $Dir ('stage_{0:yyyyMMdd_HHmmss}' -f (Get-Date))
    New-Item -ItemType Directory -Path $stage | Out-Null
    foreach ($f in $files) { Copy-Item -LiteralPath (Join-Path $Dir $f) $stage }
    if ($DriverOnly) { $text | Where-Object { $_ -notmatch ';\s*umd$' } | Set-Content -LiteralPath (Join-Path $stage 'garnetwddm.inf') -Encoding ascii }
    $sys = Join-Path $stage 'garnetwddm.sys'
    $sig = Set-AuthenticodeSignature -FilePath $sys -Certificate $cert -HashAlgorithm SHA256
    if ($sig.Status -ne 'Valid') { throw "Signing SYS failed: $($sig.Status)" }
    $cat = "$stage.cat" # outside $stage: the catalog must not describe itself
    New-FileCatalog -Path $stage -CatalogFilePath $cat -CatalogVersion 2.0 | Out-Null
    Move-Item -LiteralPath $cat -Destination (Join-Path $stage 'garnetwddm.cat')
    $sig = Set-AuthenticodeSignature -FilePath (Join-Path $stage 'garnetwddm.cat') -Certificate $cert -HashAlgorithm SHA256
    if ($sig.Status -ne 'Valid') { throw "Signing catalog failed: $($sig.Status)" }
    $hash = (Get-FileHash -LiteralPath $sys).Hash
    Log "signed sys sha256 $hash"

    Set-Rescue
    # sic. full: dxgkrnl must take us for the boot display, or it hands over an empty framebuffer.
    # a710: it must not, or it stops BasicDisplay (black screen) and refuses us (event 549).
    if ($full) { Remove-ItemProperty $graphics DisableAutoAcpiPostDeivce -ErrorAction SilentlyContinue }
    else { New-ItemProperty $graphics DisableAutoAcpiPostDeivce -PropertyType DWord -Value 1 -Force | Out-Null }
    $now = (Get-ItemProperty $graphics).DisableAutoAcpiPostDeivce
    if ($now -ne $(if ($full) { $null } else { 1 })) { throw "DisableAutoAcpiPostDeivce is $now." }
    Log "rescue armed $RescueMinutes min; installing"
    & pnputil.exe /add-driver (Join-Path $stage 'garnetwddm.inf') /install | ForEach-Object { Log $_ }
    $rc = $LASTEXITCODE
    # A build under test does not load at the next boot: 4 as soon as it runs (before that it could not load). go.sh sets 3 when everything passed.
    for ($i = 0; $i -lt 20 -and (Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State -ne 'Running'; $i++) { Start-Sleep -Milliseconds 500 }
    if (Test-Path $service) { Set-ItemProperty $service Start 4 }
    if ($rc -ne 0) { throw "pnputil failed or wants a reboot: $rc" }
    Start-Sleep 10
    $inf = (Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_DriverInfPath').Data
    $problem = (Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_ProblemCode').Data
    $drv = Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'"
    Log "inf $inf problem $problem service $($drv.State) path $($drv.PathName)"
    if ($inf -notmatch '^oem\d+\.inf$' -or $problem -ne 0 -or $drv.State -ne 'Running') { throw 'Device did not start.' }
    if ((Get-FileHash -LiteralPath ($drv.PathName -replace '^\\\?\?\\', '' -replace '^\\SystemRoot', $env:SystemRoot)).Hash -ne $hash) { throw 'Loaded path holds another binary.' }
    $store = Split-Path ($drv.PathName -replace '^\\\?\?\\', '' -replace '^\\SystemRoot', $env:SystemRoot)
    if (-not $DriverOnly) { foreach ($f in $umd) { if ((Get-FileHash -LiteralPath (Join-Path $store $f)).Hash -ne $sums[$f]) { throw "$f in $store is another file." } } }
    $basic = (Get-CimInstance Win32_SystemDriver -Filter "Name='BasicDisplay'").State
    Log "BasicDisplay $basic"
    if (-not $full -and $basic -ne 'Running') { throw 'BasicDisplay stopped.' }
    Get-CimInstance Win32_VideoController | ForEach-Object { Log "video $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) $($_.CurrentRefreshRate) Hz" }
    Log "dwm $(@(Get-Process dwm -ErrorAction SilentlyContinue).Count) since $((Get-Process dwm -ErrorAction SilentlyContinue).StartTime)"
    if ((Get-ItemProperty $service).Start -ne 4) { throw 'Start is not 4.' }
    Log 'RESULT PASS (restart still armed)'
} catch {
    Log "RESULT FAIL: $_ (restart still armed)"
    throw
} finally {
    if (-not $CheckOnly -and (Test-Path $service) -and (Get-ItemProperty $service).Start -ne 4) { Set-ItemProperty $service Start 4 }
    $file.Dispose()
    Write-Host "Log: $path"
}
