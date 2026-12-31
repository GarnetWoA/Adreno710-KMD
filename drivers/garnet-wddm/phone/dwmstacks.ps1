# One stack per dwm thread, twice, 3 s apart. Changes nothing.
function Say($t) { $t }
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
Stacks first; Start-Sleep 3; Stacks second
