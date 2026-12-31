# CPU time of the busiest System threads (the frame copy is one of them) and of dwm: desktop idle, then a window that presents at 60 Hz.
# Thread times of System are only readable through the performance counters.
$dwm = (Get-Process dwm).Id
function Snap { $r = @{}; Get-CimInstance Win32_PerfRawData_PerfProc_Thread -Filter "IDProcess=4 or IDProcess=$dwm" | % { $r["$($_.IDProcess)/$($_.IDThread)"] = @([double]$_.PercentProcessorTime, [double]$_.Timestamp_Sys100NS, $_.StartAddress, $_.PriorityCurrent) }; $r }
function Phase($name, $sec) {
    $a = Snap; Start-Sleep -Milliseconds ($sec * 1000); $b = Snap
    "== $name"
    $b.Keys | ? { $a[$_] } | % { $e = ($b[$_][1] - $a[$_][1]) / 1e7; [pscustomobject]@{ id = $_; ms = ($b[$_][0] - $a[$_][0]) / 1e4 / $e; e = $e; s = $b[$_][2]; p = $b[$_][3] } } | sort ms -Desc | select -First 6 |
        % { '  {0,-12} {1,8:n2} ms CPU/s over {2:n1} s  priority {3} start {4:x}' -f $_.id, $_.ms, $_.e, $_.p, $_.s }
}
"dwm $dwm"
Phase 'idle' 60
foreach ($r in 1..3) {
    $j = Start-Job { powershell -NoProfile -ExecutionPolicy Bypass -File C:\drivers\garnet-umd4\window.ps1 }
    $t0 = Get-Date; while (-not (Get-Process rt_test -EA 0) -and ((Get-Date) - $t0).TotalSeconds -lt 30) { Start-Sleep -Milliseconds 100 }
    Start-Sleep -Milliseconds 700
    Phase "window $r" 2.5
    $j | Wait-Job -Timeout 70 | Receive-Job | Select-String 'presents|exit'
}
