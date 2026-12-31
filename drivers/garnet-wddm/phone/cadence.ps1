# Frame cadence of rt_test.exe (300 windowed presents) in PresentMon's frames.csv, optionally at another refresh rate. No scene, no USB, no performance threshold.
# Elevated, from a fresh folder that also holds rt_test.exe and PresentMon.exe. The mode change is not saved; the original Hz is always restored and checked.
param([ValidateSet(0, 60, 90, 120)][int]$Hz = 0, [switch]$Inner, [int]$Restore = 0)
$ErrorActionPreference = 'Stop'; $d = $PSScriptRoot
function Mark($f, $t = '') { Set-Content "$d\$f" $t }
function WaitFor([string[]]$f, $sec) { $w = [Diagnostics.Stopwatch]::StartNew(); while ($w.Elapsed.TotalSeconds -lt $sec) { foreach ($x in $f) { if (Test-Path "$d\$x") { return $true } }; Start-Sleep -Milliseconds 200 }; $false }
function KillTest { Get-Process rt_test -EA 0 | Where-Object { $_.Path -eq "$d\rt_test.exe" } | Stop-Process -Force -EA 0 }

if ($Inner) { # not elevated, on the user's desktop; the parent reads inner.txt only after the done marker
    function Say($t) { Add-Content "$d\inner.txt" $t }
    function SetHz($want) {
        $r = 0; if ([Hz]::Now().hz -ne $want) { $r = [Hz]::Set($want) }
        for ($i = 0; $i -lt 25 -and [Hz]::Now().hz -ne $want; $i++) { Start-Sleep -Milliseconds 200 }
        Start-Sleep 1; Say "set $want Hz result $r, now $([Hz]::Text())"
        if ($r -ne 0 -or [Hz]::Now().hz -ne $want) { throw "refresh rate $want not set" }
    }
    $orig = $Restore
    try {
        Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class Hz {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct DM {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string name; public ushort spec, driver, size, extra; public uint fields;
        public int x, y; public uint orientation, fixedOutput; public short color, duplex, yres, tt, collate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string form; public ushort logPixels;
        public uint bpp, width, height, flags, hz, a, b, c, d, e, f, g, h; }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string dev, int mode, ref DM dm);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int ChangeDisplaySettingsExW(string dev, ref DM dm, IntPtr w, uint flags, IntPtr p);
    static DM New() { DM d = new DM(); d.size = (ushort)Marshal.SizeOf(typeof(DM)); return d; }
    public static DM Now() { DM d = New(); if (!EnumDisplaySettingsW(null, -1, ref d)) throw new Exception("no current display mode"); return d; }
    public static string Text() { DM d = Now(); return d.width + "x" + d.height + "x" + d.bpp + "@" + d.hz; }
    public static int Set(uint hz) { DM now = Now();
        for (int i = 0; ; i++) { DM d = New(); if (!EnumDisplaySettingsW(null, i, ref d)) return -100;
            if (d.hz == hz && d.width == now.width && d.height == now.height && d.bpp == now.bpp) return ChangeDisplaySettingsExW(null, ref d, IntPtr.Zero, 0, IntPtr.Zero); } }
}
'@
        if (-not $Restore) {
            $orig = [int][Hz]::Now().hz; Mark 'orig.txt' $orig; Say "original $([Hz]::Text())"
            if ($Hz) { SetHz $Hz }
            $mode = [Hz]::Text(); Mark 'ready.txt'
            if (-not (WaitFor 'go.txt' 20)) { throw 'no go from the parent' }
            $i = New-Object Diagnostics.ProcessStartInfo "$env:SystemRoot\System32\cmd.exe", '/d /c rt_test.exe 10 window > rt.txt 2>&1'
            $i.UseShellExecute = $false; $i.WorkingDirectory = $d
            $p = [Diagnostics.Process]::Start($i)
            if (-not $p.WaitForExit(25000)) { KillTest; throw 'rt_test timeout' }
            Say "mode before test $mode, after $([Hz]::Text())"; Say "rt_test exit $($p.ExitCode)"
            if ([Hz]::Text() -ne $mode) { throw 'mode changed during the test' }
            if ($p.ExitCode -ne 0 -or -not (Select-String -Path "$d\rt.txt" -Pattern '^rt_test PASS' -Quiet)) { throw 'rt_test failed' }
            Mark 'testok.txt'
        }
    } catch { Say "ERROR $_" }
    finally {
        try { if ($orig) { SetHz $orig; Mark 'restored.txt' $orig } } catch { Say "ERROR restore: $_" }
        Mark $(if ($Restore) { 'done2.txt' } else { 'done.txt' })
    }
    return
}

$s = "garnet-cadence-$PID"; $bad = @(); $pm = $null; $t0 = Get-Date
if (-not ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run elevated' }
foreach ($f in 'rt_test.exe', 'PresentMon.exe') { if (-not (Test-Path "$d\$f")) { throw "missing $f" } }
foreach ($f in 'frames.csv', 'inner.txt', 'rt.txt', 'pm.txt', 'pmout.txt', 'orig.txt', 'ready.txt', 'go.txt', 'testok.txt', 'restored.txt', 'done.txt', 'done2.txt') { if (Test-Path "$d\$f") { throw "folder not fresh: $f" } }
$user = (Get-CimInstance Win32_ComputerSystem).UserName; if (-not $user) { throw 'nobody logged on' }
function StartInner($more) {
    $who = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 2)
    $act = New-ScheduledTaskAction -Execute powershell.exe -WorkingDirectory $d -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner $more"
    Register-ScheduledTask $s -Action $act -Principal $who -Settings $set -Force | Out-Null; Start-ScheduledTask $s
}
function Events($filter) { # 0 only when the log was really read
    try { @(Get-WinEvent -FilterHashtable ($filter + @{ StartTime = $t0 })).Count } catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { 0 } else { 'UNKNOWN' } }
}
try {
    StartInner "-Hz $Hz"
    if (-not (WaitFor 'ready.txt', 'done.txt' 40) -or -not (Test-Path "$d\ready.txt")) { throw 'desktop task not ready' }
    # started first: its CSV must hold every frame of the program
    $pm = Start-Process "$d\PresentMon.exe" -ArgumentList "--session_name $s --output_file `"$d\frames.csv`" --timed 13 --terminate_after_timed --no_console_stats" -PassThru -NoNewWindow -RedirectStandardError "$d\pm.txt" -RedirectStandardOutput "$d\pmout.txt"
    $null = $pm.Handle; Start-Sleep 3; Mark 'go.txt'
    if (-not $pm.WaitForExit(30000)) { throw 'PresentMon timeout' }
    "presentmon exit $($pm.ExitCode)"; if ($pm.ExitCode -ne 0) { $bad += 'presentmon' }
} catch { $bad += "$_" }
finally {
    try { # the task restores by itself; if it hung or failed, a second one does only that
        if (-not (WaitFor 'done.txt' 60)) { $bad += 'desktop task hung' }
        if (-not (Test-Path "$d\restored.txt")) {
            Stop-ScheduledTask $s -EA 0; KillTest
            if (Test-Path "$d\orig.txt") { StartInner "-Restore $([int](Get-Content "$d\orig.txt"))"; $null = WaitFor 'done2.txt' 40 }
        }
    } catch { $bad += "restore: $_" }
    if (-not (Test-Path "$d\restored.txt")) { $bad += 'ORIGINAL HZ NOT VERIFIED' }
    if ($pm -and -not $pm.HasExited) { try { $pm.Kill() } catch { $bad += "$_" } }
    cmd /d /c "logman stop $s -ets >nul 2>&1"
    KillTest; Stop-ScheduledTask $s -EA 0; Unregister-ScheduledTask $s -Confirm:$false -EA 0
}
Get-Content "$d\inner.txt", "$d\pm.txt", "$d\rt.txt" -EA 0
if (-not (Test-Path "$d\testok.txt")) { $bad += 'test' }
$n = 0; try { $n = @(Import-Csv "$d\frames.csv" | Where-Object Application -eq 'rt_test.exe').Count } catch { $bad += "csv: $_" }
"rt_test frames in csv $n of 300"; if (-not $n) { $bad += 'no frames' }
$whea = Events @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-WHEA-Logger' }; $crash = Events @{ LogName = 'Application'; ProviderName = 'Application Error'; Id = 1000 }
"whea $whea"; "crashes $crash"
if ("$whea" -ne '0') { $bad += 'whea' }; if ("$crash" -ne '0') { $bad += 'crashes' }
if ($bad) { "CADENCE FAIL $($bad -join '; ')"; exit 1 }
'CADENCE PASS'
