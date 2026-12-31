param([string]$Name = 'Taskmgr', [int]$Samples = 40)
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
     for (int i = 0; i < 24 && fp != 0; i++) { if (!ReadProcessMemory(proc, new IntPtr(fp), b, new IntPtr(16), out r)) break; long n = BitConverter.ToInt64(b, 0), lr = BitConverter.ToInt64(b, 8); if (lr == 0) break; l.Add(lr & 0x7fffffffffff); if (n <= fp) break; fp = n; } } }
   finally { ResumeThread(h); } }
  CloseHandle(h); Marshal.FreeHGlobal(raw); return l.ToArray(); } }
'@
"arch $env:PROCESSOR_ARCHITECTURE"
foreach ($p in Get-Process $Name) {
 "== $($p.Name) $($p.Id) responding $($p.Responding) cpu $([int]$p.CPU)"
 $mods = $p.Modules | % { [pscustomobject]@{ b = $_.BaseAddress.ToInt64(); e = $_.BaseAddress.ToInt64() + $_.ModuleMemorySize; n = $_.ModuleName } }
 $mods | ? n -match 'garnet|vulkan_free|xaml|dcomp|d3d11|dxgi' | % { "module $($_.n)" }
 $t = @{}; $p.Threads | % { $t[$_.Id] = $_.TotalProcessorTime.TotalSeconds }; Start-Sleep 5; $p.Refresh()
 $hot = $p.Threads | ? { $t[$_.Id] -ne $null } | sort { $t[$_.Id] - $_.TotalProcessorTime.TotalSeconds } | select -First 3
 foreach ($h in $hot) { "-- thread $($h.Id) +$([math]::Round($h.TotalProcessorTime.TotalSeconds - $t[$h.Id], 1)) s of 5"
  $seen = @{}; $top = @{}
  for ($i = 0; $i -lt $Samples; $i++) { $s = [S]::Stack($p.Handle, $h.Id)
   $x = $s | % { $v = $_; $m = $mods | ? { $v -ge $_.b -and $v -lt $_.e } | select -First 1; if ($m) { '{0}+{1:x}' -f $m.n, ($v - $m.b) } else { '?' } }
   if ($x) { $top[($x | select -First 1)]++; $seen[(($x | select -First 16) -join ' < ')]++ }; Start-Sleep -Milliseconds 40 }
  $top.GetEnumerator() | sort Value -Descending | select -First 6 | % { "  top $($_.Value) $($_.Key)" }
  $seen.GetEnumerator() | sort Value -Descending | select -First 5 | % { "  stack $($_.Value) $($_.Key)" } } }
