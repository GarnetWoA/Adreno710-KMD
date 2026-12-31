# One mode change at a time, a big step number on the screen, -Hold seconds each: the user tells the last number seen. Over SSH it runs itself on the user's desktop.
param([int]$Hz = 60, [int]$Hold = 15, [switch]$Inner)
$ErrorActionPreference = 'Stop'; $o = "$PSScriptRoot\steps.txt"
if (-not $Inner) {
    Remove-Item $o -EA 0
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner -Hz $Hz -Hold $Hold"
    Register-ScheduledTask garnet-steps -Action $act -Principal $who -Settings $set -Force | Out-Null; Start-ScheduledTask garnet-steps
    for ($i = 0; $i -lt 260 -and -not ((Test-Path $o) -and (Select-String -Path $o -Pattern '^STEPS ' -CaseSensitive -Quiet)); $i++) { Start-Sleep 1 }
    Get-Content $o; Unregister-ScheduledTask garnet-steps -Confirm:$false; return
}
function Say($t) { Add-Content $o $t }
trap { Say "STEPS FAIL $_"; break }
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
    static DM New() { DM d = new DM(); d.size = (ushort)Marshal.SizeOf(typeof(DM)); return d; }
    static string S(DM d) { return d.width + "x" + d.height + "@" + d.hz + " o" + d.orientation + " f" + d.fixedOutput; }
    public static string Now() { DM d = New(); EnumDisplaySettingsExW(null, -1, ref d, 0); return S(d); }
    public static string List(uint raw) { var s = new List<string>(); for (int i = 0; ; i++) { DM d = New(); if (!EnumDisplaySettingsExW(null, i, ref d, raw)) break; s.Add(S(d)); } return string.Join(", ", s); }
    public static int Set(uint w, uint h, uint hz) { DM d = New(); EnumDisplaySettingsExW(null, -1, ref d, 0); d.width = w; d.height = h; d.hz = hz; d.fields = 0x80000 | 0x100000 | 0x400000; return ChangeDisplaySettingsExW(null, ref d, IntPtr.Zero, 0, IntPtr.Zero); }
}
'@
$null = [Md]::SetProcessDPIAware(); Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$f = New-Object Windows.Forms.Form; $f.FormBorderStyle = 'None'; $f.TopMost = $true; $f.BackColor = 'White'; $f.ShowInTaskbar = $false; $f.StartPosition = 'Manual'
$l = New-Object Windows.Forms.Label; $l.Dock = 'Fill'; $l.TextAlign = 'MiddleCenter'; $l.ForeColor = 'Black'; $l.Font = New-Object Drawing.Font 'Segoe UI', 200, 'Bold', 'Pixel'; $f.Controls.Add($l); $f.Show()
function Stat { $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm).Copies; "timeouts $([BitConverter]::ToUInt64($t,16)) failures $([BitConverter]::ToUInt64($t,24)) gpu $([BitConverter]::ToUInt64($t,32)) raw " + ((0..25 | % { [BitConverter]::ToUInt32($t,4*$_) }) -join ' ') }
function Pump([double]$s) { $w = [Diagnostics.Stopwatch]::StartNew(); $k = 0; while ($w.Elapsed.TotalSeconds -lt $s) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 50; if (++$k % 10 -eq 0) { $l.Text = "$script:step`n$([int]($s - $w.Elapsed.TotalSeconds))" } } }
$step = 0
foreach ($m in @(0, 0, 0), @(1080, 2400, 120), @(1220, 2712, 120), @(720, 1600, 120), @(1220, 2712, 120), @(1220, 2712, 60), @(1080, 2400, 60), @(1220, 2712, 60), @(1220, 2712, 120)) {
    $step++; $r = if ($m[0]) { [Md]::Set($m[0], $m[1], $m[2]) } else { 0 }
    $z = [Windows.Forms.SystemInformation]::PrimaryMonitorSize; $f.Bounds = New-Object Drawing.Rectangle ([int]($z.Width * 0.1)), ([int]($z.Height * 0.3)), ([int]($z.Width * 0.8)), ([int]($z.Height * 0.4))
    Say "$((Get-Date).ToString('HH:mm:ss')) step $step want $($m -join ' ') result $r now $([Md]::Now()) | $(Stat)"; Pump $Hold
}
$f.Close(); Say "$((Get-Date).ToString('HH:mm:ss')) end | $(Stat)"; Say 'STEPS DONE'
