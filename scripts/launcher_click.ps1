# Test helper: opens the launcher on monitor 2, clicks at client coordinates
# (PostMessage, so the player's real mouse is untouched), takes a shot after
# each click and closes it.
#   scripts\launcher_click.ps1 -Exe <launcher> -Clicks '366,271','448,464'
param([string]$Exe, [string[]]$Clicks = @(), [int]$StartDelay = 3, [string]$Monitor = '2',
      [string]$OutDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'logs\captures'))
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class LC { [StructLayout(LayoutKind.Sequential)] public struct R { public int L,T,Rt,B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags); }
"@
[LC]::SetProcessDPIAware() | Out-Null
$env:MARSROVER_MONITOR = $Monitor
New-Item -ItemType Directory -Force $OutDir | Out-Null
$prev = [LC]::GetForegroundWindow()
$p = Start-Process $Exe -PassThru
Start-Sleep -Seconds $StartDelay
$p.Refresh(); $h = $p.MainWindowHandle
# Give the focus back: a focused ImGui window follows the real mouse, not the
# posted messages (and the player keeps the window they were using).
[LC]::SetForegroundWindow($prev) | Out-Null
Start-Sleep -Milliseconds 300
"launcher focused after restore: $([LC]::GetForegroundWindow() -eq $h)"
function Shot([string]$tag) {
  $r = New-Object LC+R; [LC]::GetWindowRect($h, [ref]$r) | Out-Null
  $bmp = New-Object System.Drawing.Bitmap ($r.Rt - $r.L), ($r.B - $r.T)
  $g = [System.Drawing.Graphics]::FromImage($bmp); $hdc = $g.GetHdc()
  [LC]::PrintWindow($h, $hdc, 2) | Out-Null; $g.ReleaseHdc($hdc)
  $f = Join-Path $OutDir "$(Get-Date -Format yyyyMMdd-HHmmss)-click-$tag.png"; $bmp.Save($f); $bmp.Dispose(); "shot $f"
}
$i = 0
foreach ($c in $Clicks) {
  $x, $y = $c.Split(',') | ForEach-Object { [int]$_ }
  $lp = [IntPtr](($y -shl 16) -bor ($x -band 0xFFFF))
  [LC]::PostMessage($h, 0x0200, [IntPtr]0, $lp) | Out-Null   # WM_MOUSEMOVE
  Start-Sleep -Milliseconds 200
  [LC]::PostMessage($h, 0x0201, [IntPtr]1, $lp) | Out-Null   # WM_LBUTTONDOWN
  Start-Sleep -Milliseconds 150
  [LC]::PostMessage($h, 0x0202, [IntPtr]0, $lp) | Out-Null   # WM_LBUTTONUP
  Start-Sleep -Milliseconds 400
  Shot ("c" + (++$i))
}
$p.CloseMainWindow() | Out-Null; if (-not $p.WaitForExit(5000)) { Stop-Process -Id $p.Id -Force }
