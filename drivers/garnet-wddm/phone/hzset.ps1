# For the refresh build: Windows itself changes the rate (60, 90, 120), the rate dwm sees is measured, and the brightness moves at each one. Ends at 120 Hz.
# Over SSH it starts itself as a one-off task on the logged-on user's desktop. Nothing is saved: 60 Hz after a restart.
param([switch]$Inner)
$ErrorActionPreference = 'Stop'; $o = "$PSScriptRoot\hzset.txt"
if (-not $Inner) {
    Remove-Item $o -EA 0
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner"
    Register-ScheduledTask garnet-hzset -Action $act -Principal $who -Settings $set -Force | Out-Null; Start-ScheduledTask garnet-hzset
    for ($i = 0; $i -lt 120 -and -not ((Test-Path $o) -and (Select-String -Path $o -Pattern '^HZSET ' -Quiet)); $i++) { Start-Sleep 1 }
    Get-Content $o; Unregister-ScheduledTask garnet-hzset -Confirm:$false; return
}
function Say($t) { Add-Content $o $t }
trap { Say "HZSET FAIL $_"; break }
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices;
public static class Hz {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct DM {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string name; public ushort spec, driver, size, extra; public uint fields;
        public int x, y; public uint orientation, fixedOutput; public short color, duplex, yres, tt, collate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string form; public ushort logPixels;
        public uint bpp, width, height, flags, hz, a, b, c, d, e, f, g, h; }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string dev, int mode, ref DM dm);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int ChangeDisplaySettingsExW(string dev, ref DM dm, IntPtr w, uint flags, IntPtr p);
    [DllImport("dwmapi.dll")] static extern int DwmFlush();
    static DM New() { DM d = new DM(); d.size = (ushort)Marshal.SizeOf(typeof(DM)); return d; }
    public static uint Now() { DM d = New(); EnumDisplaySettingsW(null, -1, ref d); return d.hz; }
    public static string List() { var s = new List<string>(); for (int i = 0; ; i++) { DM d = New(); if (!EnumDisplaySettingsW(null, i, ref d)) break; s.Add(d.width + "x" + d.height + "@" + d.hz); } return string.Join(" ", s); }
    public static int Set(uint hz) { DM now = New(); EnumDisplaySettingsW(null, -1, ref now);
        for (int i = 0; ; i++) { DM d = New(); if (!EnumDisplaySettingsW(null, i, ref d)) return -100;
            if (d.hz == hz && d.width == now.width && d.height == now.height && d.bpp == now.bpp) return ChangeDisplaySettingsExW(null, ref d, IntPtr.Zero, 0, IntPtr.Zero); } }
    public static double Frame(int n) { /* median: single late frames after the change are not a wrong rate */ var l = new double[n]; DwmFlush(); for (int i = 0; i < n; i++) { var w = Stopwatch.StartNew(); DwmFlush(); l[i] = w.Elapsed.TotalMilliseconds; } Array.Sort(l); return l[n / 2]; }
}
'@
$n = 'root\wmi'; $m = Get-CimInstance -Namespace $n WmiMonitorBrightnessMethods; function Level { (Get-CimInstance -Namespace $n WmiMonitorBrightness).CurrentBrightness }
$first = Level; $ok = $true; Say "modes $([Hz]::List())"; Say "start $([Hz]::Now()) Hz, brightness $first"
foreach ($hz in 90, 60, 120, 90, 120, 60, 120) {
    $r = [Hz]::Set($hz); Start-Sleep 1; $ms = [Hz]::Frame(2 * $hz); $now = [Hz]::Now(); $bad = 0 # one second between levels: back to back, an older level returns for a moment in about 4 % (0 of 120 with the pause, 0.0.47.0)
    foreach ($p in 100, 0, 60, 20, $first) { try { $null = Invoke-CimMethod -InputObject $m -MethodName WmiSetBrightness -Arguments @{Timeout = [uint32]0; Brightness = [byte]$p} } catch { $bad++ }; Start-Sleep 1; if ((Level) -ne $p) { $bad++ } }
    $good = $r -eq 0 -and $now -eq $hz -and [math]::Abs($ms - 1000 / $hz) -lt 0.6 -and -not $bad
    if (-not $good) { $ok = $false }
    Say "set $hz result $r now $now frame $([math]::Round($ms, 2)) ms brightness errors $bad $(if ($good) { 'ok' } else { 'BAD' })"
}
Say "HZSET $(if ($ok) { 'PASS' } else { 'FAIL' })"
