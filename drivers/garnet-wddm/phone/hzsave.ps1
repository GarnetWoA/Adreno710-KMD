# Sets the refresh rate and saves it, as Settings does (CDS_UPDATEREGISTRY). Over SSH it runs itself on the logged-on user's desktop.
param([uint32]$Hz = 120, [switch]$Inner)
$ErrorActionPreference = 'Stop'; $o = "$PSScriptRoot\hzsave.txt"
if (-not $Inner) {
    Remove-Item $o -EA 0
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner -Hz $Hz"
    Register-ScheduledTask garnet-hzsave -Action $act -Principal $who -Settings $set -Force | Out-Null; Start-ScheduledTask garnet-hzsave
    for ($i = 0; $i -lt 30 -and -not (Test-Path $o); $i++) { Start-Sleep 1 }
    Start-Sleep 2; Get-Content $o; Unregister-ScheduledTask garnet-hzsave -Confirm:$false; return
}
trap { Set-Content $o "HZSAVE FAIL $_"; break }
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
    public static uint Get(int mode) { DM d = new DM(); d.size = (ushort)Marshal.SizeOf(typeof(DM)); EnumDisplaySettingsW(null, mode, ref d); return d.hz; }
    public static int Save(uint hz) { DM d = new DM(); d.size = (ushort)Marshal.SizeOf(typeof(DM)); EnumDisplaySettingsW(null, -1, ref d); d.hz = hz; d.fields = 0x400000; return ChangeDisplaySettingsExW(null, ref d, IntPtr.Zero, 1, IntPtr.Zero); }
}
'@
$was = [Hz]::Get(-2); $r = [Hz]::Save($Hz); Start-Sleep 2; $now = [Hz]::Get(-1); $saved = [Hz]::Get(-2)
Set-Content $o "HZSAVE $(if ($r -eq 0 -and $now -eq $Hz -and $saved -eq $Hz) { 'PASS' } else { 'FAIL' }) result $r now $now saved $saved (before $was)"
