# CPU use of every process for 15 s, and the busy threads of explorer. Read only.
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class Q { [DllImport("ntdll.dll")] public static extern int NtQueryInformationThread(IntPtr h, int c, out IntPtr v, int n, IntPtr r);
[DllImport("kernel32.dll")] public static extern IntPtr OpenThread(uint a, bool i, int id); [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr h); }
'@
$a = @{}; Get-Process | % { $a[$_.Id] = $_.TotalProcessorTime.TotalSeconds }
$p = Get-Process explorer; $t = @{}; $p.Threads | % { $t[$_.Id] = $_.TotalProcessorTime.TotalSeconds }
Start-Sleep 15
"busy processes in 15 s:"; Get-Process | % { $d = $_.TotalProcessorTime.TotalSeconds - $a[$_.Id]; if ($a[$_.Id] -ne $null -and $d -gt 0.7) { "  $($_.Id) $($_.ProcessName) $([math]::Round($d,1)) s" } }
$p = Get-Process explorer
"explorer ours $($p.Modules.ModuleName -contains 'garnet_d3d11umd.dll')"
$p.Threads | ? { $t[$_.Id] -ne $null -and $_.TotalProcessorTime.TotalSeconds - $t[$_.Id] -gt 0.3 } | % {
  $s = [IntPtr]::Zero; $h = [Q]::OpenThread(0x40, $false, $_.Id); [void][Q]::NtQueryInformationThread($h, 9, [ref]$s, 8, [IntPtr]::Zero); [void][Q]::CloseHandle($h)
  $v = $s.ToInt64(); $m = $p.Modules | ? { $v -ge $_.BaseAddress.ToInt64() -and $v -lt $_.BaseAddress.ToInt64() + $_.ModuleMemorySize } | select -First 1
  "  thread $($_.Id) +$([math]::Round($_.TotalProcessorTime.TotalSeconds - $t[$_.Id],1)) s user $([math]::Round($_.UserProcessorTime.TotalSeconds,1)) kernel $([math]::Round($_.PrivilegedProcessorTime.TotalSeconds,1)) start $($m.ModuleName)+0x$('{0:x}' -f ($v - $m.BaseAddress.ToInt64()))" }
'BUSY DONE'
