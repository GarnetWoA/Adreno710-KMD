# For the refresh-trial build: a band on the desktop that shows the running step (journal, DISPLAY 16) and a moving bar.
# Over SSH it starts itself as a one-off task on the logged-on user's desktop. Read only.
param([switch]$Inner)
$ErrorActionPreference = 'Stop'
if (-not $Inner) {
    $who = New-ScheduledTaskPrincipal -UserId (Get-CimInstance Win32_ComputerSystem).UserName -LogonType Interactive -RunLevel Highest
    $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    $act = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -STA -WindowStyle Hidden -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Inner"
    Register-ScheduledTask garnet-hz -Action $act -Principal $who -Settings $set -Force | Out-Null
    Start-ScheduledTask garnet-hz; Start-Sleep 2
    "band $((Get-ScheduledTask garnet-hz).State)"; Unregister-ScheduledTask garnet-hz -Confirm:$false
    return
}
Add-Type -AssemblyName PresentationFramework
function Step { # last started case, last result
    $t = (Get-ItemProperty HKLM:\SOFTWARE\GarnetWddm -EA 0).Log; $r = 0, -1, 0
    if ($t) { $n = [BitConverter]::ToUInt32($t, 0)
        for ($i = $n - 1; $i -ge 0 -and $i -ge $n - 400; $i--) { $o = 8 + 24 * $i
            if ([BitConverter]::ToUInt32($t, $o) -ne 29) { continue }
            $a = [BitConverter]::ToUInt32($t, $o + 4); $b = [BitConverter]::ToUInt64($t, $o + 8)
            if ($a -eq 15 -and $r[1] -lt 0 -and $b -in 3, 4, 590, 5120, 6) { $r[1] = [BitConverter]::ToUInt64($t, $o + 16); $r[2] = $b }
            if ($a -eq 16) { $r[0] = $b; break } } }
    return $r
}
$w = [Windows.Window]@{ WindowStyle = 'None'; ResizeMode = 'NoResize'; Topmost = $true; ShowActivated = $false; ShowInTaskbar = $false; Left = 0; Top = 0
    Width = [Windows.SystemParameters]::PrimaryScreenWidth; Height = 190; Background = 'Black' }
$c = [Windows.Controls.Canvas]::new(); $w.Content = $c
$l = [Windows.Controls.TextBlock]@{ Foreground = 'White'; FontSize = 40; Text = 'Espera...' }; [Windows.Controls.Canvas]::SetLeft($l, 20); [Windows.Controls.Canvas]::SetTop($l, 20); [void]$c.Children.Add($l)
$b = [Windows.Shapes.Rectangle]@{ Width = 60; Height = 70; Fill = 'Orange' }; [Windows.Controls.Canvas]::SetTop($b, 100); [void]$c.Children.Add($b)
$m = [Windows.Media.Animation.DoubleAnimation]::new(0, $w.Width - 60, [TimeSpan]::FromSeconds(1.5)); $m.AutoReverse = $true; $m.RepeatBehavior = 'Forever'
$b.BeginAnimation([Windows.Controls.Canvas]::LeftProperty, $m)
$script:end = (Get-Date).AddSeconds(240); $script:done = $false
$timer = [Windows.Threading.DispatcherTimer]::new(); $timer.Interval = [TimeSpan]::FromMilliseconds(700)
$timer.Add_Tick({
    if ((Get-Date) -gt $script:end) { $w.Close(); return }
    if ($script:done) { return }
    $s = Step
    if ($s[1] -eq 0) { $l.Text = "60 Hz - fallo en el paso $($s[2])"; $script:done = $true }
    elseif ($s[0] -eq 6 -and $s[1] -eq 1 -and $s[2] -eq 6) { $l.Text = '60 Hz - terminado'; $script:done = $true }
    elseif ($s[0]) { $l.Text = switch ($s[0]) { 590 { '90 Hz' } 5120 { '120 Hz' } default { '60 Hz - comprobando' } } }
    if ($script:done) { $script:end = (Get-Date).AddSeconds(10) }
})
$timer.Start(); [void]$w.ShowDialog()
