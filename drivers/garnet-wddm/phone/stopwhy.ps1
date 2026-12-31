# Why is the screen black after a live stop? One use per boot; restart afterwards.
# ETW + stacks of every DWM thread before and after the stop. -EndDwm: then DWM is ended: does the new one draw?
param([string]$Out = 'C:\drivers\stopwhy', [switch]$EndDwm)
$id = 'ACPI\GRNT0710\0'; $svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
New-Item -ItemType Directory -Force $Out | Out-Null
Remove-Item "$Out\*" -Force -ErrorAction SilentlyContinue
function Say($t) { $l = "$((Get-Date).ToString('HH:mm:ss.fff')) $t"; $l; Add-Content "$Out\out.txt" $l }
if ((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State -ne 'Running') { Say 'driver not running'; exit 1 }
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class S {
 [DllImport("kernel32.dll")] static extern IntPtr OpenThread(uint a, bool i, int id);
 [DllImport("kernel32.dll")] static extern uint SuspendThread(IntPtr h);
 [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr h);
 [DllImport("kernel32.dll")] static extern bool GetThreadContext(IntPtr h, IntPtr c);
 [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
 [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr p, IntPtr a, byte[] b, IntPtr n, out IntPtr r);
 public static long[] Stack(IntPtr proc, int tid) {
  var l = new List<long>(); IntPtr raw = Marshal.AllocHGlobal(1200); IntPtr c = new IntPtr((raw.ToInt64() + 15) & ~15L);
  IntPtr h = OpenThread(0x4A, false, tid); if (h == IntPtr.Zero) { Marshal.FreeHGlobal(raw); return l.ToArray(); }
  Marshal.WriteInt32(c, 0x400003);
  if (SuspendThread(h) != 0xffffffff) {
   try { if (GetThreadContext(h, c)) {
     long fp = Marshal.ReadInt64(c, 240); l.Add(Marshal.ReadInt64(c, 264)); l.Add(Marshal.ReadInt64(c, 248)); var b = new byte[16]; IntPtr r;
     for (int i = 0; i < 40 && fp != 0; i++) { if (!ReadProcessMemory(proc, new IntPtr(fp), b, new IntPtr(16), out r)) break; long n = BitConverter.ToInt64(b, 0), lr = BitConverter.ToInt64(b, 8); if (lr == 0) break; l.Add(lr & 0x7fffffffffffL); if (n <= fp) break; fp = n; } } }
   finally { ResumeThread(h); } }
  CloseHandle(h); Marshal.FreeHGlobal(raw); return l.ToArray(); } }
'@
try { [Diagnostics.Process]::EnterDebugMode() } catch { }
function Stacks($tag) {
    foreach ($p in Get-Process dwm -ErrorAction SilentlyContinue) {
        $mods = $p.Modules | % { [pscustomobject]@{ b = $_.BaseAddress.ToInt64(); e = $_.BaseAddress.ToInt64() + $_.ModuleMemorySize; n = $_.ModuleName } }
        Say "== $tag dwm $($p.Id) cpu $($p.TotalProcessorTime.TotalMilliseconds) ms modules $(($mods | ? n -match 'garnet|vulkan_free|warp' | % n) -join ' ')"
        foreach ($t in $p.Threads) {
            $x = [S]::Stack($p.Handle, $t.Id) | % { $v = $_; $m = $mods | ? { $v -ge $_.b -and $v -lt $_.e } | select -First 1; if ($m) { '{0}+{1:x}' -f $m.n, ($v - $m.b) } else { '?' } }
            Say "$tag thread $($t.Id) $($t.ThreadState)/$($t.WaitReason) cpu $($t.TotalProcessorTime.TotalMilliseconds) | $($x -join ' < ')" } } }
function State($tag) {
    Say "-- $tag problem $((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data) driver $((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State) basic $((Get-CimInstance Win32_SystemDriver -Filter "Name='BasicDisplay'").State) dwm $((Get-Process dwm -ErrorAction SilentlyContinue | % Id) -join ',')"
    Get-CimInstance Win32_VideoController | % { Say "   $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution) $($_.CurrentRefreshRate) Hz" } }
State before; Stacks before
# Start=4 first: a fresh image must not bring the GPU up a second time in this boot.
Set-ItemProperty $svc Start 4
logman create trace stopwhy -ets -o "$Out\stop.etl" -p Microsoft-Windows-DxgKrnl 0x09018301 5 -bs 1024 -nb 64 256 -mode Circular -max 512 | Out-Null
Say "trace rc $LASTEXITCODE"
logman update trace stopwhy -ets -p Microsoft-Windows-Dwm-Core 0xffffffffffffffff 5 | Out-Null
Say "trace dwm rc $LASTEXITCODE"
Start-Sleep 3
Say 'DISABLE'
pnputil /disable-device $id | % { if ($_) { Say "   $_" } }
Say "disabled rc $LASTEXITCODE"
Start-Sleep 2; Stacks after2; Start-Sleep 8; Stacks after10; State after
Start-Sleep 10
logman stop stopwhy -ets | Out-Null; Say "trace stop rc $LASTEXITCODE"
if ($EndDwm) {
Say 'END DWM'
$old = @(Get-Process dwm -ErrorAction SilentlyContinue | % Id)
Stop-Process -Name dwm -Force
Start-Sleep 5; State newdwm; Stacks newdwm
Say "dwm changed: $(-not (Compare-Object $old @(Get-Process dwm -ErrorAction SilentlyContinue | % Id) -IncludeEqual -ExcludeDifferent))"
}
Stacks last; State last
Start-Sleep 30
pnputil /enable-device $id | Out-Null; State enabled   # problem 32 expected: Start is 4
Set-ItemProperty $svc Start 3
Say "Start $((Get-ItemProperty $svc).Start) WHEA $(@(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime} -ErrorAction SilentlyContinue).Count)"
Say DONE
