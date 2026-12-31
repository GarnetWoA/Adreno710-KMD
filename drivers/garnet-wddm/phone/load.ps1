# One background load for loads.sh, until C:\drivers\loads\stop appears or -Seconds are over. Normal priority, no window.
# cpu: one busy thread per core but one (with all busy the meter itself did not start in 40 s). mem: four threads copy 64 MB blocks. disk: reads a 1 GB file past the cache, so the USB disk interrupts all the time. gpu: 32 blended strips at full screen size, the slow case of 2026-12-28. mix: cpu, disk and gpu.
param([ValidateSet('cpu','mem','disk','gpu','mix')][string]$Kind, [int]$Seconds = 240)
$ErrorActionPreference = 'Stop'; $d = 'C:\drivers\loads'; New-Item -ItemType Directory -Force $d | Out-Null; Remove-Item "$d\stop" -EA 0
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Threading;
public static class Load {
    static volatile bool stop; static long n; static string error;
    static void Cpu() { double x = 1; while (!stop) { for (int i = 0; i < 100000; i++) x = Math.Sqrt(x + i); Interlocked.Increment(ref n); } }
    static void Mem() { byte[] a = new byte[1 << 26], b = new byte[1 << 26]; while (!stop) { Buffer.BlockCopy(a, 0, b, 0, a.Length); Interlocked.Add(ref n, 64); } }
    static void Disk(object path) { try { byte[] b = new byte[(1 << 20) + 4096];
        using (FileStream f = new FileStream((string)path, FileMode.Open, FileAccess.Read, FileShare.Read, 4096, (FileOptions)0x20000000))
            while (!stop) { int r = f.Read(b, 0, 1 << 20); if (r == 0) f.Position = 0; Interlocked.Increment(ref n); } } catch (Exception e) { error = e.Message; } }
    static void Start(int count, ThreadStart t) { for (int i = 0; i < count; i++) { Thread h = new Thread(t); h.IsBackground = true; h.Start(); } }
    public static void Go(string kind, string path) {
        if (kind == "cpu" || kind == "mix") Start(Environment.ProcessorCount - 1, Cpu);
        if (kind == "mem") Start(4, Mem);
        if (kind == "disk" || kind == "mix") { Thread h = new Thread(Disk); h.IsBackground = true; h.Start(path); }
    }
    public static string End() { stop = true; Thread.Sleep(300); return "work " + n + (error == null ? "" : " ERROR " + error); }
}
'@
$file = "$d\read.bin"
if ($Kind -in 'disk','mix' -and -not ((Test-Path $file) -and (Get-Item $file).Length -eq 1GB)) { # random data once: an empty file would not be read from the disk
    $b = New-Object byte[] 1MB; (New-Object Random 1).NextBytes($b); $f = [IO.File]::Create($file); try { 1..1024 | ForEach-Object { $f.Write($b, 0, 1MB) } } finally { $f.Close() } }
$gpu = $null
if ($Kind -in 'gpu','mix') { $gpu = Start-Process 'C:\drivers\hang-repro\hang_repro.exe' "simple indexed=0 blend=1 consts=1 devices=1 window=0 seconds=$Seconds long=0 draws=32 inflight=2 width=1220 height=2712" -NoNewWindow -PassThru -RedirectStandardOutput "$d\gpu.txt"; $null = $gpu.Handle }
[Load]::Go($Kind, $file); Start-Sleep 2; 'LOADED'
for ($t = [Diagnostics.Stopwatch]::StartNew(); $t.Elapsed.TotalSeconds -lt $Seconds -and -not (Test-Path "$d\stop"); ) { Start-Sleep -Milliseconds 300 }
$early = Test-Path "$d\stop"; $r = [Load]::End()
if ($gpu) { if ($gpu.HasExited -and $early) { $r += ' ERROR gpu load ended early' } elseif (-not $gpu.HasExited) { $gpu.Kill() }; $r += " gpu $((Get-Content "$d\gpu.txt" | Select-String 'frames \d+' | Select-Object -Last 1).Line.Trim())" }
"END $Kind $([int]$t.Elapsed.TotalSeconds) s $r$(if (-not $early) { ' ERROR not stopped by the test' })"
