# rt_test with a window on the logged-on user's desktop, through a one-off task. -Mode blit: the old presentation model.
param([ValidateSet('window','blit')][string]$Mode = 'window')
$ErrorActionPreference = 'Stop'
$d = 'C:\drivers\garnet-umd4'; $o = "$d\window.txt"; Remove-Item $o -ErrorAction SilentlyContinue
$who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
$set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
$act = New-ScheduledTaskAction -Execute "$env:SystemRoot\System32\cmd.exe" -Argument "/c cd /d $d && rt_test.exe 100 $Mode > window.txt 2>&1 & call echo exit %^errorlevel% >> window.txt"
Register-ScheduledTask garnet-rt -Action $act -Principal $who -Settings $set -Force | Out-Null
Start-ScheduledTask garnet-rt
for ($i = 0; $i -lt 300 -and -not ((Test-Path $o) -and (Select-String -Path $o -Pattern '^exit ' -Quiet)); $i++) { Start-Sleep -Milliseconds 200 }
Get-Content $o
Unregister-ScheduledTask garnet-rt -Confirm:$false
