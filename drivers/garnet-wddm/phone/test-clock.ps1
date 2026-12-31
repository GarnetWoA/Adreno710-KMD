# Host only: what clock.ps1 makes of a log, in the format of wddm_log.ps1.
$ErrorActionPreference = 'Stop'
$tmp = [IO.Path]::GetTempFileName()
function Line($a, [uint64]$b, [uint64]$c) { $script:n++; '{0,4} {1,-12} {2,8:x} {3,16:x} {4,16:x}' -f $script:n, 'DISPLAY', $a, $b, $c }
function Vote($ms, $asked, $set, $result = 0) { Line 58 (([uint64]$asked -shl 32) -bor $set) (([uint64]$ms -shl 32) -bor $result) }
function Meter($ms, $samples, $low, $high) { Line 62 (([uint64]$samples -shl 32) -bor ($low -shl 16) -bor $high) (([uint64]$ms -shl 32) -bor (456 -shl 16) -bor $low) }
function Stage($ms, $level, $low, $high, $samples = 70, [switch]$NoRun, [switch]$Stay) {
    Vote $ms $level $level; Meter ($ms + 9000) $samples $low $high
    if (-not $Stay) { Vote ($ms + 10000) 2 2 }
    if ($NoRun) { "BATCH $($ms + 9500) $($ms + 10100)" } else { "BATCH $($ms + 100) $($ms + 900)" }
}
$a = { Stage 1000 4 344 346 }; $b = { Stage 21000 5 498 501 }; $c = { Stage 41000 4 344 346 }
$cases = @(
    @('CLOCK PASS', { & $a; & $b; & $c }), @("want '4 5 4'", { & $a; & $b }), @("want '4 5 4'", { & $a; & $c; & $c }), @("want '4 5 4'", {}),
    @('confirmed way back', { & $a; & $b; Stage 41000 4 344 346 -Stay }), @('confirmed way back', { & $a; Stage 21000 5 498 501 -Stay; & $c }),
    @("want '4 5 4'", { & $a; & $b; & $c; Stage 61000 5 498 501 -Stay }),
    @('345 to 346 MHz', { & $a; Stage 21000 5 345 346; & $c }), @('400 to 501 MHz', { & $a; Stage 21000 5 400 501; & $c }),
    @('498 to 501 MHz, want 330', { & $a; & $b; Stage 41000 4 498 501 }), @('too few', { & $a; Stage 21000 5 498 501 3; & $c }),
    @('no exact run', { & $a; Stage 21000 5 498 501 -NoRun; & $c }), @('refused or failed', { & $a; Vote 21000 5 0 2; & $c }),
    @('cut the power', { & $a; & $b; & $c; Line 59 1 1 }), @('guard \(7\)', { & $a; & $b; Line 57 ([uint64]7 -shl 32) 0; & $c }))
$d = { Stage 1000 345 344 346 }; $e = { Stage 21000 295 294 296 }; $f = { Stage 41000 345 344 346 }
$slow = @(
    @('CLOCK PASS', { & $d; & $e; & $f }), @("want '345 295 345'", { & $d; & $e }), @("want '345 295 345'", { & $a; & $b; & $c }), @("want '345 295 345'", { & $a; & $e; & $c }),
    @("want '345 295 345'", {}), @("want '345 295 345'", { & $d; & $e; & $f; Stage 61000 295 294 296 }),
    @('345 to 346 MHz, want 280', { & $d; Stage 21000 295 345 346; & $f }), @('295 to 346 MHz', { & $d; Stage 21000 295 295 346; & $f }),
    @('294 to 296 MHz, want 330', { & $d; & $e; Stage 41000 345 294 296 }), @('too few', { & $d; Stage 21000 295 294 296 3; & $f }),
    @('no exact run', { & $d; Stage 21000 295 294 296 -NoRun; & $f }), @('confirmed way back', { & $d; & $e; Stage 41000 345 344 346 -Stay }),
    @('confirmed way back', { & $d; Vote 21000 295 295; Meter 30000 70 294 296; 'BATCH 21100 21900'; Vote 31000 2 0 2; & $f }),
    @('lasted 5 s', { & $d; Vote 21000 295 295; Meter 25000 70 294 296; 'BATCH 21100 21900'; Vote 26000 2 2; & $f }),
    @('lasted 15 s', { & $d; Vote 21000 295 295; Meter 25000 70 294 296; 'BATCH 21100 21900'; Vote 36000 2 2; & $f }),
    @('refused or failed', { & $d; Vote 21000 295 2 1; & $f }), @('cut the power', { & $d; & $e; & $f; Line 59 1 1 }),
    @('guard \(3\)', { & $d; & $e; Line 57 ([uint64]3 -shl 32) 0; & $f }))
$cases = @($cases | ForEach-Object { ,@($_[0], $_[1], $false) }) + @($slow | ForEach-Object { ,@($_[0], $_[1], $true) }) + @(,@("want '4 5 4'", { & $d; & $e; & $f }, $false))
foreach ($x in $cases) {
    $script:n = 0; & $x[1] | Set-Content $tmp; $out = @(& "$PSScriptRoot/clock.ps1" -Judge $tmp -Slow:$x[2])
    if (($x[0] -eq 'CLOCK PASS') -ne ($out[-1] -eq 'CLOCK PASS') -or -not ($out -match $x[0])) { throw "want $($x[0]): $($out -join ' | ')" }
}
# The dynamic clock: votes at these seconds, the parts at 2, 12, 23 and 33 s.
function Auto($votes, $drop = '', $shown = (345, 295, 345, 295)) {
    $shown | ForEach-Object { "SHOWN $_" }
    foreach ($v in $votes) { Vote ($v[0] * 1000) $v[1] $v[1]; if ($v[1] -ne 2 -and $v[1] -ne $drop) { Meter ($v[0] * 1000 + 100) 25 ($v[1] - 1) $v[1] } }
    'PHASE load 2000 12000'; 'PHASE idle 12000 22000'; 'PHASE load 23000 33000'; 'PHASE idle 33000 43000'
    foreach ($s in 3, 5, 7, 22, 24, 26, 28) { if ($s -ne $drop) { "BATCH $($s * 1000 + 100) $($s * 1000 + 900)" } }
}
$ok = @(1, 345), @(13.1, 295), @(22.4, 345), @(34.1, 295), @(56, 2)
$auto = @(
    @('CLOCK PASS', { Auto $ok }), @('CLOCK PASS', { Auto (@(1, 345), @(13.1, 295), @(18, 345), @(18.3, 295), @(22.4, 345), @(34.1, 295), @(56, 2)) }),
    @('idle: 0 % at 295', { Auto (@(1, 345), @(56, 2)) }), @('load: 0 % at 345', { Auto (@(1, 345), @(13.1, 295), @(56, 2)) }),
    @('idle: \d+ % at 295', { Auto (@(1, 345), @(13.1, 295), @(18, 345), @(19.4, 295), @(22.4, 345), @(34.1, 295), @(56, 2)) }),
    @("levels '345 295 345 295'", { Auto $ok[0..3] }), @("levels ''", { Auto @() }), @("levels '345 295 5 2'", { Auto (@(1, 345), @(13.1, 295), @(22.4, 5), @(56, 2)) }),
    @('lasted 50 s', { Auto (@(1, 345), @(13.1, 295), @(22.4, 345), @(34.1, 295), @(51, 2)) }),
    @('13 votes', { Auto (@(1, 345), @(13.1, 295), @(22.4, 345), @(34.1, 295), @(44, 345), @(45.2, 295), @(46, 345), @(47.2, 295), @(48, 345), @(49.2, 295), @(50, 345), @(51.2, 295), @(56, 2)) }),
    @('too few clock samples: 25 at 345, 0 at 295', { Auto $ok 295 }), @('too few clock samples: 0 at 345', { Auto $ok 345 }), @('no exact run began at 295', { Auto $ok 22 }),
    @('too few exact runs', { Auto $ok 5 }), @("parts 'load idle load idle idle'", { Auto $ok; 'PHASE idle 44000 48000' }),
    @('345 to 346 MHz, want 280', { Auto $ok[0..3]; Meter 40000 25 345 346; Vote 56000 2 2 }), @('refused or failed', { Auto $ok[0..3]; Vote 56000 2 2 1 }),
    @("Windows shows '345 345 345 345'", { Auto $ok '' (345, 345, 345, 345) }), @("Windows shows ''", { Auto $ok '' @() }),
    @('CLOCK PASS', { Line 57 ([uint64]1 -shl 32) (([uint64]995 -shl 32) -bor 100); Auto $ok }), @('CLOCK PASS', { Line 57 ([uint64]1 -shl 32) (([uint64]995 -shl 32) -bor 100); Meter 1100 25 344 345; Auto $ok[1..4] }),
    @('CLOCK PASS', { Auto $ok; Vote 60000 2 2 }), @('refused or failed', { Auto $ok; Vote 60000 2 2 1 }), @("levels '345 295 345 295 2 5'", { Auto $ok; Vote 60000 5 5 }),
    @('cut the power', { Auto $ok; Line 59 1 1 }), @('guard \(4\)', { Auto $ok; Line 57 ([uint64]4 -shl 32) 0 }))
foreach ($x in $auto) {
    $script:n = 0; & $x[1] | Set-Content $tmp; $out = @(& "$PSScriptRoot/clock.ps1" -Judge $tmp -Auto)
    if (($x[0] -eq 'CLOCK PASS') -ne ($out[-1] -eq 'CLOCK PASS') -or -not ($out -match $x[0])) { throw "auto, want $($x[0]): $($out -join ' | ')" }
}
Remove-Item $tmp; "CLOCK verdict PASS, $($cases.Count + $auto.Count) logs"
