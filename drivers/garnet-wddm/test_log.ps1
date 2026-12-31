# Host test of wddm_log.ps1: a full log (4096 entries) through the real script, right result and fast. 0.0.84.0 shipped a reader that took minutes.
$ErrorActionPreference = 'Stop'
function Blob([int]$n, [uint32]$last) { $m = [IO.MemoryStream]::new(); $w = [IO.BinaryWriter]::new($m); $w.Write([uint32]$n); $w.Write([uint32]0)
    for ($i = 0; $i -lt $n; $i++) { $w.Write([uint32]$(if ($i -eq $n - 1) { $last } else { 18 })); $w.Write([uint32]$i); $w.Write([uint64]0x1234); $w.Write([uint64]$i) }; , $m.ToArray() }
$global:reg = [pscustomobject]@{ Log = (Blob 4096 22); LogPrev = (Blob 3 23) }
function Get-ItemProperty { $global:reg }
$t = [Diagnostics.Stopwatch]::StartNew(); $o = & "$PSScriptRoot/wddm_log.ps1" -First 4096
if ($t.Elapsed.TotalSeconds -gt 10) { throw "slow: $($t.Elapsed.TotalSeconds) s" }
if ($o[0] -notlike 'entries 4096 *' -or $o[-1] -ne 'ANALYZE: RESET' -or $o -notcontains 'SUBMIT 4095' -or $o[1] -notmatch 'SUBMIT +0 +1234 +0$') { throw "wrong: $($o[0]) $($o[1]) $($o[-1])" }
$p = & "$PSScriptRoot/wddm_log.ps1" -First 0 -Previous
if ($p[0] -notlike 'entries 3 *' -or $p[-1] -ne 'ANALYZE: LOST') { throw "wrong previous: $($p[0]) $($p[-1])" }
$global:reg = [pscustomobject]@{ Log = $null }; if ((& "$PSScriptRoot/wddm_log.ps1") -ne 'no log') { throw 'missing log' }
"log reader PASS, $([int]$t.ElapsedMilliseconds) ms"
