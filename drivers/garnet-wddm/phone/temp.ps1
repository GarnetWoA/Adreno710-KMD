# GPU temperature as Windows gets it from our driver (what Task Manager can ask for). Read only, works over SSH.
param([int]$N = 6)
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class Kmt {
 [StructLayout(LayoutKind.Sequential)] struct Info { public uint h; public uint lo; public int hi; public uint sources; public int precise; }
 [StructLayout(LayoutKind.Sequential)] struct Enum2 { public uint n; public IntPtr p; }
 [StructLayout(LayoutKind.Sequential)] struct Query { public uint h; public int type; public IntPtr data; public uint size; }
 [DllImport("gdi32.dll")] static extern int D3DKMTEnumAdapters2(ref Enum2 a);
 [DllImport("gdi32.dll")] static extern int D3DKMTQueryAdapterInfo(ref Query a);
 public static string Read() {
  string o = ""; IntPtr b = Marshal.AllocHGlobal(4096), d = Marshal.AllocHGlobal(64);
  Enum2 e = new Enum2 { n = 32, p = b }; int s = D3DKMTEnumAdapters2(ref e); if (s != 0) return "enum " + s.ToString("x");
  for (int i = 0; i < e.n; i++) { Info a = (Info)Marshal.PtrToStructure(new IntPtr(b.ToInt64() + 20 * i), typeof(Info));
   for (int k = 0; k < 64; k += 4) Marshal.WriteInt32(d, k, 0);
   Query q = new Query { h = a.h, type = 62, data = d, size = 64 }; s = D3DKMTQueryAdapterInfo(ref q);
   o += "adapter " + a.lo.ToString("x") + " status " + s.ToString("x") + " temperature " + Marshal.ReadInt32(d, 56) / 10.0 + "; "; }
  return o; } }
'@
for ($i = 0; $i -lt $N; $i++) { if ($i) { Start-Sleep 2 }; "$((Get-Date).ToString('HH:mm:ss')) $([Kmt]::Read())" }
