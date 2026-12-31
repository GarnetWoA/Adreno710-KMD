# Turns the screen of the logged-on user again and again (portrait, landscape), stops at the first GPU reset or dwm crash. Always ends as it began.
# The outer part runs over SSH and starts the inner part as a one-off task on the desktop.
param([int]$Turns = 40, [int]$PauseMs = 1500, [switch]$Busy, [switch]$Inner) # Busy: Settings and Task Manager open, a D3D11 window drawing
$ErrorActionPreference = 'Stop'
$o = 'C:\drivers\garnet-umd4\rotate.txt'
function Resets { $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu -ErrorAction SilentlyContinue).Trace; if ($t -and $t.Length -ge 232) { [BitConverter]::ToUInt32($t, 228) } else { 0 } }
if (-not $Inner) {
    Remove-Item $o -ErrorAction SilentlyContinue
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner -Turns $Turns -PauseMs $PauseMs$(if ($Busy) { ' -Busy' })"
    Register-ScheduledTask garnet-rotate -Action $act -Principal $who -Settings $set -Force | Out-Null
    Start-ScheduledTask garnet-rotate
    $end = (Get-Date).AddMilliseconds($Turns * ($PauseMs + 1500) + 30000)
    while ((Get-Date) -lt $end -and -not ((Test-Path $o) -and (Select-String -Path $o -Pattern '^ROTATE ' -Quiet))) { Start-Sleep 1 }
    Get-Content $o
    Unregister-ScheduledTask garnet-rotate -Confirm:$false
    return
}
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class R {
 [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct M {
  [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string name; public ushort spec, drv, size, extra; public uint fields; public int x, y; public uint orient, fixedOut;
  public short color, duplex, yres, tt, collate; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string form; public ushort logpix; public uint bpp, w, h, flags, freq, a, b, c, d, e, f, g, i; }
 [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string d, int n, ref M m);
 [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int ChangeDisplaySettingsW(ref M m, uint flags);
 static M Now() { M m = new M(); m.size = (ushort)Marshal.SizeOf(typeof(M)); EnumDisplaySettingsW(null, -1, ref m); return m; }
 public static uint Orient() { return Now().orient; }
 public static int Set(uint o) { M m = Now(); if (((m.orient ^ o) & 1) != 0) { uint t = m.w; m.w = m.h; m.h = t; } m.orient = o; m.fields = 0x80 | 0x80000 | 0x100000; return ChangeDisplaySettingsW(ref m, 0); } }
'@
function Say($t) { "$((Get-Date).ToString('HH:mm:ss.fff')) $t" | Add-Content $o }
if ($Busy) { Start-Process ms-settings:display; Start-Process taskmgr; Start-Sleep 4 }
$was = [R]::Orient(); $r0 = Resets; $dwm = (Get-Process dwm | Sort-Object StartTime | Select-Object -Last 1).Id; $bad = $null
Say "start orientation $was resets $r0 dwm $dwm"
for ($i = 1; $i -le $Turns -and -not $bad; $i++) {
    $to = if ($i % 2) { ($was + 1) % 4 } else { $was }
    if ($Busy -and -not (Get-Process rt_test -ErrorAction SilentlyContinue)) { Start-Process C:\drivers\garnet-umd4\rt_test.exe '100 window' -WorkingDirectory C:\drivers\garnet-umd4 -WindowStyle Hidden }
    $rc = [R]::Set($to); Start-Sleep -Milliseconds $PauseMs
    $d = @(Get-Process dwm -ErrorAction SilentlyContinue).Id
    if ($rc) { $bad = "mode change refused $rc" } elseif ((Resets) -ne $r0) { $bad = 'GPU reset' } elseif ($d -notcontains $dwm) { $bad = 'dwm replaced' }
    if ($bad -or $i -le 2 -or $i % 10 -eq 0) { Say "turn $i to $to rc $rc resets $(Resets) dwm $d" }
}
if ([R]::Orient() -ne $was) { [void][R]::Set($was) }
"ROTATE $(if ($bad) { "FAIL $bad" } else { 'PASS' })" | Add-Content $o
