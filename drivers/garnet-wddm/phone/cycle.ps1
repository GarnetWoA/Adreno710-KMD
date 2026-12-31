# Stop and start the driver -N times in one boot (0.0.51.0 and later). Stops at the first failure and leaves things as they are.
# Each start must take the parked GPU over, give the picture back at the same rate and run an exact compute job.
param([int]$N = 10, [string]$Out = 'C:\drivers\cycle', [string]$ReturnMode)
$id = 'ACPI\GRNT0710\0'; $svc = 'HKLM:\SYSTEM\CurrentControlSet\Services\garnetwddm'
$client = 'C:\drivers\garnet-wddm-a710\wddm_client.exe'; $fix = 'C:\drivers\garnet-gpu-m2'
New-Item -ItemType Directory -Force $Out | Out-Null
Remove-Item "$Out\*" -Force -ErrorAction SilentlyContinue
function Say($t) { $l = "$((Get-Date).ToString('HH:mm:ss.fff')) $t"; $l; Add-Content "$Out\out.txt" $l }
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class Pool {
 [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int c, IntPtr p, int n, out int r);
 public static string Of(string tag) {
  int n = 1 << 20, r, s; IntPtr p = Marshal.AllocHGlobal(n);
  while ((s = NtQuerySystemInformation(22, p, n, out r)) == unchecked((int)0xC0000004)) { Marshal.FreeHGlobal(p); n *= 2; p = Marshal.AllocHGlobal(n); }
  string o = "0/0";
  if (s == 0) { int c = Marshal.ReadInt32(p); for (int i = 0; i < c; i++) { IntPtr e = new IntPtr(p.ToInt64() + 8 + 40L * i);
   byte[] t = new byte[4]; Marshal.Copy(e, t, 0, 4);
   if (System.Text.Encoding.ASCII.GetString(t) == tag)
    o = ((uint)Marshal.ReadInt32(e, 4) - (uint)Marshal.ReadInt32(e, 8) + (uint)Marshal.ReadInt32(e, 24) - (uint)Marshal.ReadInt32(e, 28)) + "/" + (Marshal.ReadInt64(e, 16) + Marshal.ReadInt64(e, 32)); } }
  else o = "error " + s.ToString("x");
  Marshal.FreeHGlobal(p); return o; } }
'@
function Problem { [int](Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data }
function Sys($n) { (Get-CimInstance Win32_SystemDriver -Filter "Name='$n'").State }
function Whea { @(Get-WinEvent -FilterHashtable @{LogName='System';ProviderName='Microsoft-Windows-WHEA-Logger';StartTime=(Get-CimInstance Win32_OperatingSystem).LastBootUpTime} -ErrorAction SilentlyContinue).Count }
function Mode { $v = Get-CimInstance Win32_VideoController | ? Name -match 'Garnet|Adreno' | select -First 1; "$($v.CurrentHorizontalResolution)x$($v.CurrentVerticalResolution) $($v.CurrentRefreshRate)" }
function Pools { "wddm $([Pool]::Of('GWwd')) hw $([Pool]::Of('GGpu'))" }
function Wait($ok, $s) { $t = Get-Date; while (-not (& $ok) -and ((Get-Date) - $t).TotalSeconds -lt $s) { Start-Sleep -Milliseconds 500 }; [int]((Get-Date) - $t).TotalMilliseconds }
function Fail($t) { Say "CYCLE FAIL $t"; Set-ItemProperty $svc Start $start; exit 1 }
$start = (Get-ItemProperty $svc).Start
if ((Problem) -ne 0 -or (Sys garnetwddm) -ne 'Running') { Say 'CYCLE FAIL driver not running'; exit 1 }
$mode = Mode; $first = $null
Say "start: $mode Start $start pools $(Pools) whea $(Whea) dwm $((Get-Process dwm).Id -join ',')"
if ($ReturnMode) {
    if ($mode -ne '1080x2400 120') { Fail 'wrong temporary mode' }
    $mode = $ReturnMode # PnP restores the saved mode, not the temporary one.
}
Set-ItemProperty $svc Start 3   # a build under test is installed with 4: PnP would not load it
for ($i = 1; $i -le $N; $i++) {
    pnputil /disable-device $id | Out-Null
    if ($LASTEXITCODE) { Fail "$i disable rc $LASTEXITCODE" }
    $ms = Wait { (Sys garnetwddm) -eq 'Stopped' -and (Problem) -eq 22 -and (Pools) -eq 'wddm 0/0 hw 0/0' } 15
    if ((Problem) -ne 22 -or (Sys garnetwddm) -ne 'Stopped') { Fail "$i stop: problem $(Problem) driver $(Sys garnetwddm)" }
    $pool = Pools
    $stopError = $null
    if ($ReturnMode) {
        # retire_gpu saves the journal; the next start replaces it.
        try {
            $log = & "$PSScriptRoot\wddm_log.ps1" -First 4096
            $log | Set-Content "$Out\stopped.txt" -EA Stop
            $log
            if (!($log -cmatch '^STOP 1$') -or !($log -match '^== counts') -or ($log -cmatch '^(FAULT|LOST|RESET) |^entries 4096 ')) { $stopError = 'stop log' }
        } catch { $stopError = "$_" }
        if ($pool -ne 'wddm 0/0 hw 0/0') { $stopError = "pools $pool" }
    }
    if (-not $first) { $first = $pool }
    pnputil /enable-device $id | Out-Null
    if ($LASTEXITCODE) { Fail "$i enable rc $LASTEXITCODE" }
    if ($stopError) { Fail "$i $stopError" }
    $up = Wait { (Problem) -eq 0 -and (Mode) -eq $mode } 15
    $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetGpu).Trace
    [IO.File]::WriteAllBytes("$Out\trace-$i.bin", $t)
    $line = [BitConverter]::ToUInt32($t, 4); $step = [BitConverter]::ToUInt32($t, 224); $second = [BitConverter]::ToUInt32($t, 628)
    Say "$i stopped $ms ms pools $pool | started $up ms problem $(Problem) mode $(Mode) second $second step $step line $line whea $(Whea) dwm $((Get-Process dwm).Id -join ',')"
    if ((Problem) -ne 0 -or $second -ne 1 -or $step -ne 11 -or $line -ne 0) { Fail "$i start" }
    if ((Mode) -ne $mode) { Fail "$i mode" }
    & $client 1 $fix | Set-Content "$Out\client-$i.txt"
    if ($LASTEXITCODE) { Fail "$i compute rc $LASTEXITCODE" }
    if (Whea) { Fail "$i whea" }
    if ($i -lt $N) { Start-Sleep 2 }
}
Set-ItemProperty $svc Start $start
Say "pools stopped: first $first last $pool"
Say $(if ($first -eq $pool) { 'CYCLE PASS' } else { 'CYCLE PASS, POOL CHANGED' })
