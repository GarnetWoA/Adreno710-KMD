# Old and new Turnip in turns, same kernel driver: exact results and wall time. -A and -B are folders that hold libvulkan_freedreno.dll.
param([string]$A, [string]$B, [int]$N = 12)
$src = 'C:\drivers\garnet-turnip-wddm'; $root = 'C:\drivers\ab'; $r = @{}; $bad = 0
foreach ($k in 'A', 'B') { New-Item -ItemType Directory -Force "$root\$k" | Out-Null; Copy-Item "$src\t3m5.exe", "$src\tri.exe", "$(if ($k -eq 'A') { $A } else { $B })\libvulkan_freedreno.dll" "$root\$k" -Force
    "$k $((Get-FileHash "$root\$k\libvulkan_freedreno.dll").Hash.ToLower())" }
$jobs = @(@('', 't3m5.exe', '100'), @('', 't3m5.exe', '100 spill'), @('sysmem,noubwc', 'tri.exe', '100'), @('gmem,noubwc', 'tri.exe', '100'), @('gmem', 'tri.exe', '100'))
for ($i = 0; $i -lt $N; $i++) { foreach ($j in $jobs) { foreach ($k in $(if ($i % 2) { 'B', 'A' } else { 'A', 'B' })) {
    $env:TU_DEBUG = $j[0]; $d = "$root\$k"; $t = [Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process "$d\$($j[1])" $j[2] -PassThru -NoNewWindow -WorkingDirectory $d -RedirectStandardOutput "$d\out.txt" -RedirectStandardError "$d\err.txt"; $null = $p.Handle
    if (-not $p.WaitForExit(60000)) { $p.Kill(); $bad++ } elseif ($p.ExitCode -or -not (Select-String "$d\out.txt" -Pattern '^PASS' -Quiet)) { $bad++; Get-Content "$d\out.txt", "$d\err.txt" -Tail 6 }
    $r["$($j -join ' ')|$k"] += , $t.ElapsedMilliseconds } } }
foreach ($j in $jobs) { $o = foreach ($k in 'A', 'B') { $s = $r["$($j -join ' ')|$k"] | sort; "$k median $($s[[int]($s.Count / 2)]) min $($s[0]) max $($s[-1])" }; "$($j -join ' '): $($o -join ' | ') ms" }
"AB $(if ($bad) { "FAIL $bad" } else { 'PASS' })"
