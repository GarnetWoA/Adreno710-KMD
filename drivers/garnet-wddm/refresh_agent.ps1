# Opt-in refresh build only. Waits for the miniport's "fallen back to 60 Hz" event, then asks Windows to commit 60 Hz again.
# Run in the logged-on session (not SSH: session 0 has no display), before the mode under test. One shot.
[CmdletBinding()]
param([string]$Log = 'C:\drivers\garnet-refresh-agent.log')
$ErrorActionPreference = 'Stop'
if ((Get-Process -Id $PID).SessionId -eq 0) { throw 'Run in the logged-on session, not in session 0.' }
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class GarnetRefresh {
    [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)]
    public struct DEVMODE {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string dmDeviceName;
        public ushort dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
        public uint dmFields;
        public int x, y; public uint orientation, fixedOutput;
        public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst=32)] public string dmFormName;
        public ushort dmLogPixels;
        public uint dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
        public uint icmMethod, icmIntent, mediaType, ditherType, reserved1, reserved2, panningWidth, panningHeight;
    }
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string device, int mode, ref DEVMODE dm);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int ChangeDisplaySettingsExW(string device, ref DEVMODE dm, IntPtr hwnd, uint flags, IntPtr param);
    static DEVMODE Empty() { DEVMODE d = new DEVMODE(); d.dmSize = (ushort)Marshal.SizeOf(typeof(DEVMODE)); return d; }
    // Dynamic change (nothing saved), applied even if Windows thinks it is already set. 0 = done, -100 = no 60 Hz mode.
    public static int Apply60() {
        DEVMODE now = Empty();
        if (!EnumDisplaySettingsW(null, -1, ref now)) return -101;
        for (int i = 0; ; i++) {
            DEVMODE m = Empty();
            if (!EnumDisplaySettingsW(null, i, ref m)) return -100;
            // 59.9999 Hz is listed as 59 or 60.
            if (m.dmPelsWidth == now.dmPelsWidth && m.dmPelsHeight == now.dmPelsHeight && m.dmBitsPerPel == now.dmBitsPerPel &&
                (m.dmDisplayFrequency == 59 || m.dmDisplayFrequency == 60))
                return ChangeDisplaySettingsExW(null, ref m, IntPtr.Zero, 0x40000000, IntPtr.Zero);
        }
    }
}
'@
function Write-Log([string]$line) { Add-Content -Path $Log -Value ('{0:s} {1}' -f (Get-Date), $line); Write-Host $line }
$created = $false
$event = New-Object Threading.EventWaitHandle($false, [Threading.EventResetMode]::AutoReset, 'Global\GarnetRefresh60', [ref]$created)
try {
    if (-not $created) { throw 'Another agent already owns the event.' }
    Write-Log 'waiting'
    [void]$event.WaitOne()
    Write-Log 'fallback signalled, applying 60 Hz'
    Write-Log ('result {0}' -f [GarnetRefresh]::Apply60())
} finally { $event.Dispose() }
