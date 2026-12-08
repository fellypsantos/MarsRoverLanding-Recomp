# Opens the launcher on monitor 2 (MARSROVER_MONITOR), takes window shots
# (PrintWindow) at the given seconds and closes it, or waits for it to quit.
#   tools\launcher_capture.ps1 -ShotsAt 3,8 -Seconds 10
#   tools\launcher_capture.ps1 -LauncherArgs '--build','--quit-when-done' -ShotsAt 20,60 -Seconds 900
param([string]$Exe = (Join-Path (Split-Path -Parent $PSScriptRoot) 'Mars Rover Launcher.exe'),
      [string[]]$LauncherArgs = @(), [int[]]$ShotsAt = @(3), [int]$Seconds = 6, [string]$Monitor = '2',
      [string]$OutDir = (Join-Path (Split-Path -Parent $PSScriptRoot) 'logs\captures'))
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class LW { [StructLayout(LayoutKind.Sequential)] public struct R { public int L,T,Rt,B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags); }
"@
[LW]::SetProcessDPIAware() | Out-Null
$env:MARSROVER_MONITOR = $Monitor
New-Item -ItemType Directory -Force $OutDir | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$p = if ($LauncherArgs.Count) { Start-Process $Exe -ArgumentList $LauncherArgs -PassThru } else { Start-Process $Exe -PassThru }
$t0 = Get-Date
foreach ($s in $ShotsAt) {
  while (((Get-Date) - $t0).TotalSeconds -lt $s) { if ($p.HasExited) { break }; Start-Sleep -Milliseconds 250 }
  if ($p.HasExited) { break }
  $p.Refresh(); $h = $p.MainWindowHandle
  if ($h -eq [IntPtr]::Zero) { "t=$s no window"; continue }
  $r = New-Object LW+R; [LW]::GetWindowRect($h, [ref]$r) | Out-Null
  $mon = [System.Windows.Forms.Screen]::FromHandle($h).DeviceName
  "t=$s window ($($r.L),$($r.T))-($($r.Rt),$($r.B)) on $mon"
  $bmp = New-Object System.Drawing.Bitmap ($r.Rt - $r.L), ($r.B - $r.T)
  $g = [System.Drawing.Graphics]::FromImage($bmp); $hdc = $g.GetHdc()
  [LW]::PrintWindow($h, $hdc, 2) | Out-Null; $g.ReleaseHdc($hdc)
  $f = Join-Path $OutDir "$stamp-launcher-t$s.png"; $bmp.Save($f); $g.Dispose(); $bmp.Dispose(); "shot $f"
}
while (((Get-Date) - $t0).TotalSeconds -lt $Seconds -and -not $p.HasExited) { Start-Sleep -Milliseconds 250 }
if ($p.HasExited) { "launcher exited, code $($p.ExitCode), after $([int]((Get-Date) - $t0).TotalSeconds) s" }
else { $p.CloseMainWindow() | Out-Null; if (-not $p.WaitForExit(5000)) { Stop-Process -Id $p.Id -Force; 'killed' } else { 'closed' } }
