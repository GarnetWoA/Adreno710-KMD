# Build word ddr-vote, from 0.0.110.0, attended: does the GPU run at 500 MHz with exact results, and come back? About 2 min. Screen on.
# 10 s at 345 MHz with bus level 4 (proves the meter), 10 s at 500 MHz, 10 s at 345 again (the clock really fell). Each ends by the time limit of the driver, not by this script.
# -Slow (from 0.0.112.0): 345, 295, 345 MHz instead, all with the normal bus level 2: is 295 MHz exact, and does the clock come back? No battery is read: never above the normal clock.
# -Auto (from 0.0.113.0): the driver chooses 295 or 345 MHz by load for 55 s, under load, idle, load, idle, 10 s each. PASS: 345 under load and 295 when idle (90 % of each part
#   after its first 3 s), the same clock shown to Task Manager and HWiNFO at the end of each part (from 0.0.114.0), at most 12 votes, all acknowledged, the measured clock follows, exact compute also from 295, ended by the driver itself, no guard, no reset, WHEA 0. No battery is read.
# -Dir: package folder with wddm_log.ps1. -Judge: host only, judge a saved log.
param([string]$Dir, [string]$Judge, [switch]$Slow, [switch]$Auto)
if ($Auto) { $Slow = $true } # never above the normal clock
$want = if ($Slow) { 345, 295, 345 } else { 4, 5, 4 }
function Verdict([string[]]$lines) { # stages in the order of $want. Lines 'BATCH start end' (ms since boot) are exact compute runs.
    $why = @(); $hot = 0; $cur = $null; $stages = @(); $runs = @()
    foreach ($l in $lines) {
        if ($l -match '^BATCH (\d+) (\d+)$') { $runs += ,@([int64]$Matches[1], [int64]$Matches[2]); continue }
        if ($l -notmatch '^ *\d+ DISPLAY +(39|3a|3b|3e) +([0-9a-f]{1,16}) +([0-9a-f]{1,16}) *$') { continue }
        $k = $Matches[1]; $b = [Convert]::ToUInt64($Matches[2], 16); $c = [Convert]::ToUInt64($Matches[3], 16); $ms = [int64]($c -shr 32)
        if ($k -eq '3b') { $why += 'the driver cut the power of the GPU' }
        if ($k -eq '39' -and ($b -shr 32) -in 3,4,5,6,7) { $why += "ended by the guard ($($b -shr 32))" }
        if ($k -eq '3a') {
            $set = [int]($b -band 0xffffffffL)
            if ($c -band 15) { $why += "vote for $($b -shr 32) refused or failed" }
            if ($cur) { $cur.end = $ms; $cur.back = $set -eq 2 }
            $cur = $null
            if ($set -ne 2) { $cur = @{level = $set; start = $ms; end = 0; back = $false; meter = $null}; $stages += $cur }
        }
        if ($k -eq '3e') {
            $t = ($c -shr 16) -band 0xffff; $hot = [Math]::Max($hot, $t)
            $m = @(($b -shr 32), (($b -shr 16) -band 0xffff), ($b -band 0xffff)); if ($cur) { $cur.meter = $m }
            "level $($cur.level) at $($ms / 1000) s: $($m[0]) samples, min $($m[1]) max $($m[2]) last $($c -band 0xffff) MHz, $($t / 10) C"
        }
    }
    $got = ($stages | ForEach-Object { $_.level }) -join ' '
    if ($got -ne "$want") { $why += "stages '$got', want '$want'" }
    foreach ($s in $stages) {
        $lo, $hi = if ($s.level -eq 5) { 480, 510 } elseif ($s.level -eq 295) { 280, 310 } else { 330, 355 }; $m = $s.meter; $n = "level $($s.level)"
        if (-not $s.back) { $why += "${n}: no confirmed way back" }
        $long = ($s.end - $s.start) / 1000; if ($Slow -and $s.back -and ($long -lt 8 -or $long -gt 13)) { $why += "${n}: lasted $long s, want 10" }
        if (-not $m -or $m[0] -lt 20) { $why += "${n}: too few clock samples" }
        elseif ($m[1] -lt $lo -or $m[2] -gt $hi) { $why += "${n}: $($m[1]) to $($m[2]) MHz, want $lo to $hi" }
        $in = @($runs | Where-Object { $_[0] -ge $s.start -and $_[1] -le $s.end }).Count; "${n}: $in exact runs inside"
        if (-not $in) { $why += "${n}: no exact run inside" }
    }
    "hottest $($hot / 10) C"
    if ($why) { $why | Select-Object -Unique | ForEach-Object { "reason: $_" }; 'CLOCK FAIL' } else { 'CLOCK PASS' }
}
function VerdictAuto([string[]]$lines) { # also 'PHASE load|idle start end' (ms since boot)
    $why = @(); $hot = 0; $votes = @(); $runs = @(); $phases = @(); $most = @{295 = 0; 345 = 0}; $shown = @()
    foreach ($l in $lines) {
        if ($l -match '^BATCH (\d+) (\d+)$') { $runs += ,@([int64]$Matches[1], [int64]$Matches[2]); continue }
        if ($l -match '^SHOWN (\d+)$') { $shown += $Matches[1]; continue }
        if ($l -match '^PHASE (load|idle) (\d+) (\d+)$') { $phases += @{name = $Matches[1]; start = [int64]$Matches[2]; end = [int64]$Matches[3]}; continue }
        if ($l -notmatch '^ *\d+ DISPLAY +(39|3a|3b|3e) +([0-9a-f]{1,16}) +([0-9a-f]{1,16}) *$') { continue }
        $k = $Matches[1]; $b = [Convert]::ToUInt64($Matches[2], 16); $c = [Convert]::ToUInt64($Matches[3], 16); $ms = [int64]($c -shr 32)
        if ($k -eq '3b') { $why += 'the driver cut the power of the GPU' }
        if ($k -eq '39' -and ($b -shr 32) -in 3,4,5,6,7) { $why += "ended by the guard ($($b -shr 32))" }
        if ($k -eq '39' -and ($c -band 0xffffffffL) -eq 100 -and -not $votes) { $votes += @{ms = $ms; level = 345}; "level 345 at $($ms / 1000) s"; continue } # the driver starts there: no vote if it was there already
        if ($k -eq '3a') {
            if ($c -band 15) { $why += "vote for $($b -shr 32) refused or failed" }
            if ($votes.Count -eq 1 -and ($b -band 0xffffffffL) -eq 345) { continue }
            if ($votes -and $votes[-1].level -eq 2 -and ($b -band 0xffffffffL) -eq 2) { continue } # the trial is over: this script takes its request away
            $votes += @{ms = $ms; level = [int]($b -band 0xffffffffL)}; "level $($votes[-1].level) at $($ms / 1000) s"
        }
        if ($k -eq '3e') {
            $hot = [Math]::Max($hot, ($c -shr 16) -band 0xffff); $at = if ($votes) { $votes[-1].level } else { 2 }
            $low = ($b -shr 16) -band 0xffff; $high = $b -band 0xffff; $lo, $hi = if ($at -eq 295) { 280, 310 } else { 330, 355 }
            if ($most.ContainsKey($at)) { $most[$at] = [Math]::Max($most[$at], [int64]($b -shr 32)) }
            if ($low -lt $lo -or $high -gt $hi) { $why += "level ${at}: $low to $high MHz, want $lo to $hi" }
        }
    }
    $got = ($votes | ForEach-Object { $_.level }) -join ' '
    if ($got -notmatch '^345( 295 345)*( 295)? 2$') { $why += "levels '$got'" }
    if ($votes.Count -gt 12) { $why += "$($votes.Count) votes, want 12 or fewer" }
    if ($votes) { $long = ($votes[-1].ms - $votes[0].ms) / 1000; if ($long -lt 52 -or $long -gt 58) { $why += "lasted $long s, want 55" } }
    if ($most[345] -lt 20 -or $most[295] -lt 1) { $why += "too few clock samples: $($most[345]) at 345, $($most[295]) at 295" }
    $order = ($phases | ForEach-Object { $_.name }) -join ' '; if ($order -ne 'load idle load idle') { $why += "parts '$order'" }
    foreach ($p in $phases) {
        $want = if ($p.name -eq 'load') { 345 } else { 295 }; $from = $p.start + 3000; $right = 0
        for ($i = 0; $i -lt $votes.Count; $i++) {
            $end = if ($i + 1 -lt $votes.Count) { $votes[$i + 1].ms } else { [int64]::MaxValue }
            if ($votes[$i].level -eq $want) { $right += [Math]::Max(0, [Math]::Min($end, $p.end) - [Math]::Max($votes[$i].ms, $from)) }
        }
        $share = if ($p.end -gt $from) { [int][Math]::Floor(100 * $right / ($p.end - $from)) } else { 0 }
        "$($p.name) at $($p.start / 1000) s: $share % at $want MHz"; if ($share -lt 90) { $why += "$($p.name): $share % at $want MHz, want 90" }
        if ($want -eq 345 -and @($runs | Where-Object { $_[0] -ge $p.start -and $_[1] -le $p.end }).Count -lt 3) { $why += 'load: too few exact runs inside' }
    }
    if ("$shown" -ne '345 295 345 295') { $why += "Windows shows '$shown' MHz" } else { "Windows shows $shown MHz" }
    $slow = @($runs | Where-Object { $r = $_; $before = @($votes | Where-Object { $_.ms -le $r[0] }); $before -and $before[-1].level -eq 295 }).Count
    "$slow exact runs began at 295 MHz"; if (-not $slow) { $why += 'no exact run began at 295 MHz' }
    "$($votes.Count) votes, hottest $($hot / 10) C"
    if ($why) { $why | Select-Object -Unique | ForEach-Object { "reason: $_" }; 'CLOCK FAIL' } else { 'CLOCK PASS' }
}
if ($Judge) { if ($Auto) { VerdictAuto (Get-Content $Judge) } else { Verdict (Get-Content $Judge) }; return }
$client = 'C:\drivers\garnet-wddm-a710\wddm_client.exe'; $fixture = 'C:\drivers\garnet-gpu-m2'
function Temp { [BitConverter]::ToInt32((Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm).Copies, 104) / 10 }
function Resets { [BitConverter]::ToUInt32((Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu).Trace, 228) }
function Whea { try { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime} -EA Stop).Count } catch { if ($_.FullyQualifiedErrorId -like 'NoMatchingEventsFound*') { 0 } else { "query failed: $_" } } }
function Log { & "$Dir\wddm_log.ps1" -First 4096 | Out-String -Stream -Width 200 }
function Last($lines) { $n = -1; foreach ($l in $lines) { if ($l -match '^ *(\d+) [A-Z_]+ ') { $n = [int]$Matches[1] } }; $n }
Add-Type -Namespace Clk -Name N -MemberDefinition '[DllImport("kernel32.dll")] public static extern ulong GetTickCount64();' # same base as the log of the driver
function Exact { $o = & $client 100 $fixture; if ($LASTEXITCODE -or $o -notcontains 'CLIENT PASS') { throw "compute: exit $LASTEXITCODE $($o | Select-Object -Last 1)" } }
$batches = @()
function Batch { $from = [Clk.N]::GetTickCount64(); Exact; $script:batches += "BATCH $from $([Clk.N]::GetTickCount64() + 16)" } # one tick of error, to the strict side
function Load { $p = Start-Process 'C:\drivers\hang-repro\hang_repro.exe' 'simple indexed=0 blend=1 consts=1 devices=1 window=0 seconds=90 long=0 draws=32 inflight=2 width=1220 height=2712' -WindowStyle Hidden -PassThru; $null = $p.Handle; $p }
$k = $null; $gpu = $null; $fail = $null
try {
    if ((Get-CimInstance Win32_SystemDriver -Filter "Name='garnetwddm'").State -ne 'Running') { throw 'driver not running' }
    if (-not $Slow) {
        $b = Get-CimInstance Win32_Battery | Select-Object -First 1; "battery $($b.EstimatedChargeRemaining) % status $($b.BatteryStatus)"
        if (-not $b -or $b.EstimatedChargeRemaining -lt 60) { throw 'battery under 60 %: the current limiter of the vendor is off' }
    }
    $t = Temp; "GPU $t C"; if ($t -le 0 -or $t -gt 50) { throw 'start needs a temperature up to 50 C' }
    $resets = Resets; $whea = Whea; if ($Slow -and ($whea -isnot [int] -or $whea)) { throw "WHEA $whea before the start, want 0" }
    $first = Last (Log)
    if ($first -gt 3900) { throw "log nearly full ($first of 4096)" } # routine lines stop at 3840; a trial writes about 80 others
    Exact
    $k = [Microsoft.Win32.Registry]::LocalMachine.CreateSubKey('SOFTWARE\GarnetWddm\Ddr', $true, [Microsoft.Win32.RegistryOptions]::Volatile)
    $k.SetValue('DdrVote', 2, 'DWord'); Start-Sleep 2
    $gpu = Load
    Start-Sleep 3
    if ($Auto) {
        $k.SetValue('DdrVote', (55 -shl 16) -bor 100, 'DWord'); $w = [Diagnostics.Stopwatch]::StartNew()
        foreach ($name in 'load', 'idle', 'load', 'idle') {
            if ($name -eq 'idle') { $gpu.Kill(); $gpu.WaitForExit() } elseif ($gpu.HasExited) { Batch; $gpu = Load } # alone first: exact from 295 MHz
            $from = [Clk.N]::GetTickCount64(); $p = [Diagnostics.Stopwatch]::StartNew()
            while ($p.Elapsed.TotalSeconds -lt 10) {
                if ($name -eq 'load') { Batch } else { Start-Sleep 1 }
                if ((Temp) -ge 65) { throw 'over 65 C' }
            }
            $o = (& C:\drivers\garnet-wddm-a710\kmtq.exe) -join "`n"; $batches += if ($o -match ' MHz (\d+) max \d+') { "SHOWN $($Matches[1])" } else { 'SHOWN 0' }
            $batches += "PHASE $name $from $([Clk.N]::GetTickCount64())"
            if ($name -eq 'load' -and $gpu.HasExited) { throw 'GPU load ended early' }
            if ((Resets) -ne $resets) { throw 'GPU reset' }
        }
        if ($w.Elapsed.TotalSeconds -gt 53) { throw 'the parts took too long' }
        while ($w.Elapsed.TotalSeconds -lt 59) { Start-Sleep 1 } # the driver ends it, not this script
    } else { foreach ($level in $want) {
        $k.SetValue('DdrVote', 2, 'DWord'); Start-Sleep 2 # only a change counts
        $k.SetValue('DdrVote', (10 -shl 16) -bor $level, 'DWord'); $w = [Diagnostics.Stopwatch]::StartNew(); $jobs = 0
        while ($w.Elapsed.TotalSeconds -lt 14) { # over the limit of the driver on purpose
            Batch; $jobs += 100
            if ((Temp) -ge 65) { throw 'over 65 C' }
        }
        "level ${level}: $jobs exact jobs, GPU $(Temp) C"
        if ($gpu.HasExited) { throw 'GPU load ended early' }
        if ((Resets) -ne $resets) { throw 'GPU reset' }
    } }
} catch { $fail = "$_" } finally {
    if ($k) { $k.SetValue('DdrVote', 2, 'DWord'); $k.Close() }
    if ($gpu -and -not $gpu.HasExited) { $gpu.Kill() }
}
Start-Sleep 3
if (-not $fail) { try { Exact; 'exact jobs after the way back' } catch { $fail = "after the way back: $_" } }
$w2 = Whea; if (-not $fail -and ($w2 -isnot [int] -or $w2 -ne $whea)) { $fail = "WHEA $whea -> $w2" }
if (-not $fail -and (Resets) -ne $resets) { $fail = 'GPU reset' }
$new = @(Log | Where-Object { $_ -match '^ *(\d+) [A-Z_]+ ' -and [int]$Matches[1] -gt $first })
$new += $batches; $new # kept with the result
$v = @(if ($Auto) { VerdictAuto $new } else { Verdict $new }); $v | Select-Object -First ($v.Count - 1)
if ($fail) { "reason: $fail"; 'CLOCK FAIL'; exit 1 }
$v[-1]; if ($v[-1] -ne 'CLOCK PASS') { exit 1 }
