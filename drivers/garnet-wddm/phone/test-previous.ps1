# Host only. Stop at trace validation with a simulated installer that wrote nothing.
$ErrorActionPreference = 'Stop'
function Test-Path($Path) { if ($Path -like '*\ThisBoot') { return $live }; return $true }
function Get-Item($Path) { [pscustomobject]@{Property=@('Log','Trace','Copies','HangFirst','HangLast','LogPrev','TracePrev')} }
function Remove-Item($Path,[switch]$Recurse) { $removed.Add('whole key') }
function Remove-ItemProperty($Path,$Name) { $removed.Add($Name) }
function Get-ItemProperty($Path) { [pscustomobject]@{Trace=[byte[]]::new(672)} }
$dir = [IO.Directory]::CreateTempSubdirectory()
try {
    Set-Content "$dir/wddm_install.ps1" '# no new trace'
    foreach ($v in 87,83) {
        Set-Content "$dir/garnetwddm.inf" "DriverVer=12/28/2026,0.0.$v.0"
        foreach ($live in $false,$true) {
            $removed = [Collections.Generic.List[string]]::new()
            $err = ''
            try { & "$PSScriptRoot/kmd.ps1" -Dir $dir.FullName | Out-Null } catch { $err = $_.Exception.Message }
            $want = if ($live -or $v -lt 84) { 'Copies,HangFirst,HangLast,Log,Trace' } else { 'Copies,HangFirst,HangLast' }
            if (($removed | Sort-Object) -join ',' -ne $want) { throw "v$v live=$live removed $removed" }
            if (!$live -and $v -ge 84 -and $err -notlike '*no new trace*') { throw "stale trace: $err" }
        }
    }
} finally { $dir.Delete($true) }
'Previous boot preservation PASS'
