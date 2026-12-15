# A picture of a running window by its process (PrintWindow with the full content flag: the GPU's picture too), no
# keystrokes and no need for it to be in front: for pictures of the menu and the seat list to check (docs/voice.md).
#
#   tools/window-shot.ps1 -Id PROCESS_ID -Out FILE.png
param([Parameter(Mandatory)][int]$Id, [Parameter(Mandatory)][string]$Out)
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class WindowShot {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
}
'@
[WindowShot]::SetProcessDPIAware() | Out-Null
$p = Get-Process -Id $Id
$h = $p.MainWindowHandle
if ($h -eq [IntPtr]::Zero) { throw "process $Id has no window" }
$r = New-Object WindowShot+RECT
[WindowShot]::GetClientRect($h, [ref]$r) | Out-Null
$bmp = New-Object System.Drawing.Bitmap ($r.Right - $r.Left), ($r.Bottom - $r.Top)
$g = [System.Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
[WindowShot]::PrintWindow($h, $dc, 3) | Out-Null # (PW_CLIENTONLY | PW_RENDERFULLCONTENT)
$g.ReleaseHdc($dc)
$g.Dispose()
$bmp.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
