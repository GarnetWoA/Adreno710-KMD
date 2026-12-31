# Lower desktop sizes: lists the modes, sets each size for -Hold seconds (not saved), then native again. Over SSH it runs itself on the user's desktop.
param([int]$Hz = 60, [int]$Hold = 8, [switch]$Inner, [int]$Cycle = 0)
$ErrorActionPreference = 'Stop'; $o = "$PSScriptRoot\modes.txt"
function Say($t) { Add-Content $o $t }
if (-not $Inner) {
    if (Test-Path $o) { Remove-Item $o }
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner -Hz $Hz -Hold $Hold -Cycle $Cycle"
    Register-ScheduledTask garnet-modes -Action $act -Principal $who -Settings $set -Force | Out-Null
    try {
        Start-ScheduledTask garnet-modes
        # Waits on the task, not on the file: reading it here makes the task's own writes fail. 267011 not started, 267045 queued, 267009 running.
        for ($i = 0; $i -lt 300 -and (Get-ScheduledTaskInfo garnet-modes).LastTaskResult -in 267011,267045,267009; $i++) { Start-Sleep -Milliseconds 300 }
        Get-Content $o
        if (!(Select-String -Path $o -Pattern '^MODES PASS$' -CaseSensitive -Quiet)) { throw 'mode failure or timeout' }
    } finally { Unregister-ScheduledTask garnet-modes -Confirm:$false }
    return
}
trap { if ($Inner) { Say "MODES FAIL $_" }; break }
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
    public static string Saved() { DM d = New(); if (!EnumDisplaySettingsExW(null, -2, ref d, 0)) throw new Exception("saved mode"); return d.width+"x"+d.height+" "+d.hz; }
    [DllImport("dwmapi.dll")] static extern int DwmFlush();
    public static bool Alive() { bool ok=false; var t=new System.Threading.Thread(()=>{ok=DwmFlush()==0 && DwmFlush()==0;}); t.IsBackground=true; t.Start(); return t.Join(6000) && ok; }
    public static string List(uint raw) { var s = new List<string>(); for (int i = 0; ; i++) { DM d = New(); if (!EnumDisplaySettingsExW(null, i, ref d, raw)) break; s.Add(S(d)); } return string.Join(", ", s); }
    public static int Set(uint w, uint h, uint hz) { DM d = New(); EnumDisplaySettingsExW(null, -1, ref d, 0); d.width = w; d.height = h; d.hz = hz; d.fields = 0x80000 | 0x100000 | 0x400000; return ChangeDisplaySettingsExW(null, ref d, IntPtr.Zero, 0, IntPtr.Zero); }
}
'@
$null = [Md]::SetProcessDPIAware(); $ok = $true
Say "modes $([Md]::List(0))"; Say "raw $([Md]::List(2))"; Say "start $([Md]::Now())"
if ([Md]::Now() -notlike '* o0 *') { throw 'the desktop is not in portrait: Settings, Display, orientation' }
if ($Cycle) {
    $saved = [Md]::Saved()
    $d = "$PSScriptRoot\round$Cycle"
    New-Item -ItemType Directory -Path $d | Out-Null
    if ([Md]::Now() -like '1080x2400@120 *' -and [Md]::Set(1220,2712,120)) { throw 'initial mode' }
    $p = Start-Process "$PSScriptRoot\rt_test.exe" '100 window' -PassThru -NoNewWindow -RedirectStandardOutput "$d\window.txt" -RedirectStandardError "$d\err.txt"
    $null = $p.Handle
    for ($i=0; $i -lt 200 -and !$p.HasExited -and !$p.MainWindowHandle; $i++) { Start-Sleep -Milliseconds 50; $p.Refresh() }
    if (!$p.MainWindowHandle -or ![Md]::Alive() -or $p.HasExited) { throw 'no live window' }
    $rc = [Md]::Set(1080,2400,120)
    if (!$p.WaitForExit(15000)) { $p.Kill(); throw 'window timeout' }
    $lines = Get-Content "$d\window.txt"
    $lines | Add-Content $o
    if ($rc -or [Md]::Now() -notlike '1080x2400@120 *' -or $p.ExitCode -ne 0 -or !($lines -match '^window PASS')) { throw 'moving mode' }
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\cycle.ps1" -N 1 -Out "$d\stop" -ReturnMode $saved | Add-Content $o
    if ($LASTEXITCODE -or !(Select-String -Path $o -Pattern ' CYCLE PASS$' -Quiet)) { throw 'stop/start' }
}
$rates = if ($Cycle -and !$Hz) { 60,90,120 } else { $Hz }
foreach ($Hz in $rates) { foreach ($m in @(1080, 2400), @(720, 1600), @(1220, 2712)) {
    $r = [Md]::Set($m[0], $m[1], $Hz); Start-Sleep $Hold; $n = [Md]::Now()
    if ($Cycle -and ($r -or $n -notlike "$($m[0])x$($m[1])@$Hz *" -or ![Md]::Alive())) { throw "set $m result $r now $n or DWM stalled" }
    if ($r -ne 0 -or $n -notlike "$($m[0])x$($m[1])@$Hz *") { $ok = $false }
    Say "set $($m[0])x$($m[1]) result $r now $n"
} }
Say "MODES $(if ($ok) { 'PASS' } else { 'FAIL' })"
