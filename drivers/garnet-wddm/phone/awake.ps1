# Keeps the screen on for -Seconds or until C:\drivers\loads\sleep appears. Over SSH it starts itself on the user's desktop: from session 0 Windows ignores a display request.
# A power request of this process only: no setting changes, and it ends with it.
param([int]$Seconds = 1800, [switch]$Inner)
$ErrorActionPreference = 'Stop'
if (-not $Inner) {
    New-Item -ItemType Directory -Force C:\drivers\loads | Out-Null; Remove-Item C:\drivers\loads\sleep -EA 0
    $me = 'C:\drivers\loads\awake.ps1'; if ($PSCommandPath -ne $me) { Copy-Item $PSCommandPath $me -Force } # the user's desktop cannot read C:\Windows\Temp
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Limited
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Seconds ($Seconds + 60))
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$me`" -Inner -Seconds $Seconds"
    Register-ScheduledTask garnet-awake -Action $act -Principal $who -Settings $set -Force | Out-Null; Start-ScheduledTask garnet-awake
    for ($i = 0; $i -lt 15 -and -not ($on = (powercfg /requests | Out-String) -match '(?s)DISPLAY:(?:(?!SYSTEM:).)*powershell'); $i++) { Start-Sleep 1 }
    Unregister-ScheduledTask garnet-awake -Confirm:$false # the running program goes on
    if ($on) { 'AWAKE'; return }; 'AWAKE FAIL no display request'; exit 1
}
Add-Type 'using System.Runtime.InteropServices; public static class Aw { [DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f); }'
for ($t = [Diagnostics.Stopwatch]::StartNew(); $t.Elapsed.TotalSeconds -lt $Seconds -and -not (Test-Path C:\drivers\loads\sleep); ) { [void][Aw]::SetThreadExecutionState(2147483651); Start-Sleep 1 }
