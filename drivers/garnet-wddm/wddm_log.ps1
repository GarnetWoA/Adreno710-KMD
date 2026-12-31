# DISPLAY a: 1 start, 2 IsSupportedVidPn, 3 recommend, 4 cofunctional modes, 5 their error, 6 commit, 7 path, 8 monitor mode, 9 visibility, 10 standard surface, 11 link info, 12/14 ramp, 13 EDID, 15 MPO.
# Refresh (decimal): 15 result, 16 start, 17/18 hold start/end (mean us), 19 deferred commit, 20 init, 21 fallback, 22 recommit event.
# DISPLAY 23 (hex): flip asked for what the copy does not do, first of each kind: kind<<32|input flags (kind: 1 more planes, 2 part of the screen, 4 immediate), rectangle left|top|right|bottom.
# Flip (decimal), build word flip-swap: 35 0 state (1 = armed), 35 1 mode = about to read the pipe, 35 2 result (0 = go), 35 3 mode = first flip on the pipe,
#   36 = flip lost (address written<<32|address wanted, FLUSH<<32|address in use), copies until the next start; 37 flips, late ones = back on the UEFI picture.
# Build word ddr-vote (hex): 39 = asked: why<<32|registry value (why: 1 new value, 2 time over, 3 70 C, 4 no temperature; then hw_stop: 5 80 C, 6 no temperature for 5 s, 7 not back at 2 for 5 s), ms since boot<<32|index. 3a = vote: index asked<<32|index set (0 unknown),
#   ms since boot<<32|failed check<<4|result (0 ACK, 1 refused, nothing sent, 2 no good ACK, GPU LOST).
# 3b = hw_stop: result<<32|step<<8|proof (result 1 = GPU without power, 2 = not proven; proof bits HW_STOP_* in hw.h, 7f = all), GPUCC 05c before<<32|after. 3c = RBBM_STATUS before, ms since boot<<32. 3d = StopTest 2: 1 = the endless job of the driver was running just before.
# 3e = measured clock above level 2, once per second: samples<<32|lowest<<16|highest MHz, ms since boot<<32|temperature in 0.1 C<<16|last MHz. Level 5 of 39 and 3a = 500 MHz with bus level 4; 127 = 295 MHz, 159 = 345 MHz, both with bus level 2. 64 in 39 = 295 or 345 MHz by load.
# POST: status, width<<32|height, address; then target, pitch, format. FLIP: flags, address, segment<<32|stamp (0: no handle of ours).
# SHOW_FAILED: stamp, address, bytes; one line per address, the copy goes on being tried. SYNC_FAILED: status, count, 1 at start.
# FAULT: address, FSYNR0<<32|FSR, FSYNR1<<32|UCHE_CLIENT_PF (FSYNR1 low byte 0 CP, 3 UCHE, 4 CCU, 6 flag cache): a client touched an unmapped page; tolerated, first 64 logged.
# TEMP: 0 map failed, 1 first pair (0.1 C), 2 first bad read, 3 stop (last, max).
# Decodes HKLM\SOFTWARE\GarnetWddm\Log (kmd.c journal: n, reserved, then {what, a : u32; b, c : u64}). Read only.
# -Previous: the log of the Windows boot before this one (LogPrev, from 0.0.84.0).
param([int]$First = 400, [switch]$Previous)
$ErrorActionPreference = 'Stop'
$names = '?', 'START', 'STOP', 'POWER', 'QUERY', 'PROCESS', 'PROCESS_END', 'DEVICE', 'CONTEXT', 'ALLOC', 'ROOT', 'PT', 'PT_REFUSED', 'FLUSH', 'FILL', 'COPY',
    'APERTURE', 'OTHER_PAGING', 'SUBMIT', 'REJECT', 'PREEMPT', 'CANCEL', 'RESET', 'LOST', 'UNEXPECTED', 'WAIT_EXPIRED', 'CALL', 'PTE_ODD',
    'POST', 'DISPLAY', 'FLIP', 'SHOW_FAILED', 'SYNC_FAILED', 'FAULT', 'TEMP'
$key = Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm -ErrorAction SilentlyContinue
[byte[]]$t = if ($Previous) { $key.LogPrev } else { $key.Log } # typed: an Object[] is converted again at every read, minutes per log
if (-not $Previous -and $key.Copies.Length -in 80,104,120,248) {
    $v = 0..($key.Copies.Length / 8 - 1) | ForEach-Object { [BitConverter]::ToUInt64($key.Copies, 8 * $_) }
    "copies: QPC Hz $($v[0]), forced CPU $($v[1]), queue timeouts $($v[2]), failed GPU attempts $($v[3])"
    if ($v.Count -gt 10) { "lost ticks: panel gate busy $($v[10]), after a copy over 6 ms $($v[11]), other $($v[12])" }
    if ($v.Count -ge 15) { $c = $key.Copies; "temperature: last $([BitConverter]::ToInt32($c, 104) / 10) C, max $([BitConverter]::ToInt32($c, 108) / 10) C, samples $([BitConverter]::ToUInt32($c, 112)), errors $([BitConverter]::ToUInt32($c, 116))" }
    foreach ($i in 4,7) {
        $kind = if ($i -eq 4) { 'GPU' } else { 'CPU' }
        $mean = if ($v[$i]) { $v[$i+1] / $v[$i] } else { 0 }
        '{0} copies {1}, mean {2:F3} ms, longest {3:F3} ms' -f $kind, $v[$i], ($mean * 1000 / $v[0]), ($v[$i+2] * 1000.0 / $v[0])
    }
}
if (-not $t) { 'no log'; return }
$n = [BitConverter]::ToUInt32($t, 0)
"entries $n of 4096, $($t.Length) bytes"
$count = @{}
for ($i = 0; $i -lt $n; $i++) {
    $o = 8 + 24 * $i
    $w = $names[[BitConverter]::ToUInt32($t, $o)]
    $count[$w]++
    if ($w -eq 'DISPLAY') {
        $a = [BitConverter]::ToUInt32($t, $o + 4)
        $b = [BitConverter]::ToUInt64($t, $o + 8)
        if ($a -eq 23) { 'L_DISPLAY 23 {0:x} {1:x}' -f $b, [BitConverter]::ToUInt64($t, $o + 16); continue }
        if (($a -eq 15 -and $b -in 2,3,4,590,5120,6,790,7120) -or ($a -ge 16 -and $a -le 22) -or ($a -ge 35 -and $a -le 37)) {
            "L_DISPLAY $a $b $([BitConverter]::ToUInt64($t, $o + 16))"
            continue
        }
    }
    if ($i -lt $First) { '{0,4} {1,-12} {2,8:x} {3,16:x} {4,16:x}' -f $i, $w, [BitConverter]::ToUInt32($t, $o + 4), [BitConverter]::ToUInt64($t, $o + 8), [BitConverter]::ToUInt64($t, $o + 16) }
}
'== counts'; $count.GetEnumerator() | Sort-Object Name | ForEach-Object { "$($_.Name) $($_.Value)" }
$stop = 'PT_REFUSED', 'REJECT', 'LOST', 'UNEXPECTED', 'WAIT_EXPIRED', 'RESET', 'OTHER_PAGING', 'PTE_ODD', 'SHOW_FAILED', 'SYNC_FAILED' | Where-Object { $count[$_] }
if ($stop) { "ANALYZE: $($stop -join ', ')" } else { 'no stop condition logged' }
