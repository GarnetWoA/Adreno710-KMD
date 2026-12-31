# Direct3D 12 installed with the driver: programs with no DLL of ours beside them. gears.exe on the logged-on user's desktop, the other two here. Elevated, over SSH.
# Copy this file, gears.exe, d12cputex.exe and d12shared.exe into one folder first. Last line: D3D12 PASS or D3D12 FAIL ...
param([string]$Dir = $PSScriptRoot)
$ErrorActionPreference = 'Stop'
$task = 'garnet-d12-sys'
$dlls = 'garnet_d3d12umd.dll', 'amdgpu_wddm_vkd3d.dll', 'garnet_d3d12vk.dll'
try {
    $Dir = (Resolve-Path -LiteralPath $Dir).ProviderPath.TrimEnd('\')
    foreach ($f in $dlls) { if (Test-Path -LiteralPath (Join-Path $Dir $f)) { throw "$f must not be beside the programs" } }
    if ((Get-ItemProperty HKLM:\SOFTWARE\Garnet\D3D12 -EA 0).Off -eq 1) { throw 'switched off in the registry' }
    $store = Split-Path ((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").PathName -replace '^\\\?\?\\', '' -replace '^\\SystemRoot', $env:SystemRoot)
    Set-Location -LiteralPath $Dir
    foreach ($t in 'd12cputex', 'd12shared') {
        $text = & ".\$t.exe" 2>$null; $code = $LASTEXITCODE
        $text | Select-Object -Last 1
        if ($code) { throw "$t exit $code" }
    }
    $out = Join-Path $Dir 'gears.txt'
    Remove-Item -LiteralPath $out -EA 0
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -WorkingDirectory $Dir -Argument '/c .\gears.exe > gears.txt 2>&1 & call echo exit %^errorlevel% >> gears.txt'
    Register-ScheduledTask $task -Action $act -Principal $who -Settings $set -Force | Out-Null
    Start-ScheduledTask $task
    $seen = @{}; $clock = [Diagnostics.Stopwatch]::StartNew(); $done = $false
    while (-not $done -and $clock.Elapsed.TotalSeconds -lt 70) {
        foreach ($p in @(Get-Process gears -EA 0)) { try { foreach ($m in $p.Modules) { if ($dlls -contains $m.ModuleName) { $seen[$m.ModuleName] = Split-Path $m.FileName } } } catch { } } # fails while a process starts or ends
        Start-Sleep -Milliseconds 200
        $done = (Test-Path -LiteralPath $out) -and [bool](Select-String -LiteralPath $out -Pattern '^exit ' -Quiet -EA 0)
    }
    $text = @(Get-Content -LiteralPath $out -EA 0); $text | Select-Object -Last 6
    if (-not ($text -match '^exit 0')) { Get-Process gears -EA 0 | Stop-Process -Force; throw 'gears' }
    foreach ($d in $dlls) { "loaded $d from $($seen[$d])"; if ($seen[$d] -ne $store) { throw "$d is not the installed one" } }
    'D3D12 PASS'
} catch { "D3D12 FAIL $_"; exit 1 }
finally { Unregister-ScheduledTask $task -Confirm:$false -EA 0 }
