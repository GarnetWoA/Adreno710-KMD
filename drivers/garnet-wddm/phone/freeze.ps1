# Fast size and rate changes on a still desktop until dwm stops composing (DwmFlush does not return in 6 s). -Native: rates only, any build. Over SSH it runs itself on the user's desktop.
param([int]$Rounds = 6, [double]$Hold = 6, [switch]$Native, [int]$Limit = 540, [switch]$Inner)
$ErrorActionPreference = 'Stop'; $o = "$PSScriptRoot\freeze.txt"
if (-not $Inner) {
    Remove-Item $o -EA 0
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner -Rounds $Rounds -Hold $Hold$(if ($Native) { ' -Native' })"
    Register-ScheduledTask garnet-freeze -Action $act -Principal $who -Settings $set -Force | Out-Null; Start-ScheduledTask garnet-freeze
    for ($i = 0; $i -lt $Limit -and -not ((Test-Path $o) -and (Select-String -Path $o -Pattern '^FREEZE ' -CaseSensitive -Quiet)); $i++) { Start-Sleep 1 }
    Get-Content $o; Unregister-ScheduledTask garnet-freeze -Confirm:$false; return
}
function Say($t) { Add-Content $o $t }
trap { Say "FREEZE ERROR $_"; break }
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class Md {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct DM {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string name; public ushort spec, driver, size, extra; public uint fields;
        public int x, y; public uint orientation, fixedOutput; public short color, duplex, yres, tt, collate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string form; public ushort logPixels;
        public uint bpp, width, height, flags, hz, a, b, c, d, e, f, g, h; }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern bool EnumDisplaySettingsExW(string dev, int mode, ref DM dm, uint f);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int ChangeDisplaySettingsExW(string dev, ref DM dm, IntPtr w, uint flags, IntPtr p);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("dwmapi.dll")] static extern int DwmFlush();
    public static bool Alive() { var t = new System.Threading.Thread(() => { DwmFlush(); DwmFlush(); }); t.IsBackground = true; t.Start(); return t.Join(6000); }
    static DM New() { DM d = new DM(); d.size = (ushort)Marshal.SizeOf(typeof(DM)); return d; }
    static string S(DM d) { return d.width + "x" + d.height + "@" + d.hz + " o" + d.orientation + " f" + d.fixedOutput; }
    public static string Now() { DM d = New(); EnumDisplaySettingsExW(null, -1, ref d, 0); return S(d); }
    public static string List(uint raw) { var s = new List<string>(); for (int i = 0; ; i++) { DM d = New(); if (!EnumDisplaySettingsExW(null, i, ref d, raw)) break; s.Add(S(d)); } return string.Join(", ", s); }
    public static int Set(uint w, uint h, uint hz) { DM d = New(); EnumDisplaySettingsExW(null, -1, ref d, 0); d.width = w; d.height = h; d.hz = hz; d.fields = 0x80000 | 0x100000 | 0x400000; return ChangeDisplaySettingsExW(null, ref d, IntPtr.Zero, 0, IntPtr.Zero); }
}
'@
$null = [Md]::SetProcessDPIAware(); $n = 0
$all = foreach ($hz in 60, 90, 120) { if ($Native) { , @(1220, 2712, $hz) } else { , @(1080, 2400, $hz); , @(720, 1600, $hz); , @(1220, 2712, $hz) } }
for ($r = 1; $r -le $Rounds; $r++) { foreach ($m in $all) {
    $n++; $c = [Md]::Set($m[0], $m[1], $m[2]); $at = (Get-Date).ToString('HH:mm:ss.fff'); Start-Sleep -Milliseconds ($Hold * 1000); $a = [Md]::Alive()
    Say "$at change $n round $r $($m -join ' ') result $c alive $a"
    if (-not $a) { Say "FREEZE YES at change $n"; exit } } }
Say "FREEZE NO in $n changes"
