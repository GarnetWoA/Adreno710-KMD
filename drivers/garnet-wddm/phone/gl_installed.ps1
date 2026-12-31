# OpenGL installed with the driver: smoke.exe, then scene.exe with no DLL beside them, on the logged-on user's desktop through a one-off task. Elevated, over SSH.
# Copy this file, smoke.exe and scene.exe into one new folder first. Last line: GL PASS or GL FAIL ...
param([string]$Dir = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
$task = 'garnet-gl-sys'
$dlls = 'opengl32.dll', 'libgallium_wgl.dll', 'libvulkan_freedreno.dll'

function Invoke-Test([string]$name, [int]$limit) {
    $out = Join-Path $Dir "$name.txt"
    Remove-Item -LiteralPath $out -ErrorAction SilentlyContinue
    $act = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -WorkingDirectory $Dir `
        -Argument "/c .\$name.exe > $name.txt 2>&1 & call echo exit %^errorlevel% >> $name.txt"
    Register-ScheduledTask $task -Action $act -Principal $who -Settings $set -Force | Out-Null
    Start-ScheduledTask $task
    $seen = @{}
    $done = $false
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while (-not $done -and $clock.Elapsed.TotalSeconds -lt $limit) {
        foreach ($p in @(Get-Process -Name $name -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq (Join-Path $Dir "$name.exe") })) {
            # The module list fails while a process starts or ends.
            try { foreach ($m in $p.Modules) { if ($dlls -contains $m.ModuleName -or $m.ModuleName -eq 'vulkan-1.dll') { $seen[$m.FileName.ToLower()] = 1 } } } catch { }
        }
        Start-Sleep -Milliseconds 200
        $done = (Test-Path -LiteralPath $out) -and [bool](Select-String -LiteralPath $out -Pattern '^exit ' -Quiet -ErrorAction SilentlyContinue)
    }
    if (-not $done) { Get-Process -Name $name -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq (Join-Path $Dir "$name.exe") } | Stop-Process -Force -ErrorAction SilentlyContinue }
    $text = @(if (Test-Path -LiteralPath $out) { Get-Content -LiteralPath $out })
    Write-Host "== $name ($([int]$clock.Elapsed.TotalSeconds) s)"
    $text | ForEach-Object { Write-Host $_ }
    $seen.Keys | Sort-Object | ForEach-Object { Write-Host "loaded $_" }

    if (-not $done) { return "$name no exit within $limit s" }
    $code = ([regex]::Match(($text -join "`n"), '(?m)^exit (-?\d+)')).Groups[1].Value
    if ($code -ne '0') { return "$name exit $code" }
    if (-not ($text -match '^PASS\s*$')) { return "$name printed no PASS" }
    if (-not ($text -match '^renderer=.*zink.*Turnip')) { return "$name renderer is not zink on Turnip" }
    foreach ($d in $dlls) { if (-not $seen.ContainsKey($where[$d])) { return "$name did not show $d from $($where[$d])" } }
    if ($seen.Count -ne $dlls.Count) { return "$name loaded an extra GL or Vulkan DLL" }
}

$fail = $null
try {
    $Dir = (Resolve-Path -LiteralPath $Dir).ProviderPath.TrimEnd('\')
    foreach ($f in $dlls) { if (Test-Path -LiteralPath (Join-Path $Dir $f)) { throw "$f must not be beside the programs" } }
    foreach ($f in 'smoke.exe', 'scene.exe') { if (-not (Test-Path -LiteralPath (Join-Path $Dir $f))) { throw "missing $f in $Dir" } }
    if ((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State -ne 'Running') { throw 'garnetwddm is not running' }
    $user = (Get-CimInstance Win32_ComputerSystem).UserName
    if (-not $user) { throw 'nobody is logged on' }
    $store = Split-Path ((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").PathName -replace '^\\\?\?\\', '' -replace '^\\SystemRoot', $env:SystemRoot)
    $where = @{ 'opengl32.dll' = "$env:SystemRoot\System32\opengl32.dll".ToLower() }
    foreach ($f in $dlls -ne 'opengl32.dll') { $where[$f] = (Join-Path $store $f).ToLower() }
    foreach ($f in $dlls) { Write-Host "file $($where[$f]) $((Get-FileHash -LiteralPath $where[$f]).Hash.ToLower())" }
    $who = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $fail = Invoke-Test 'smoke' 12
    if (-not $fail) { $fail = Invoke-Test 'scene' 35 }
} catch {
    $fail = "$_"
} finally {
    Unregister-ScheduledTask $task -Confirm:$false -ErrorAction SilentlyContinue
}
if ($fail) { Write-Host "GL FAIL $fail"; exit 1 }
Write-Host 'GL PASS'
exit 0
