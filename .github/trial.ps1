param($Exe, [switch]$Stall, [switch]$Look)
Add-Type -AssemblyName System.Drawing, System.Windows.Forms
Add-Type @'
using System; using System.Text; using System.Runtime.InteropServices;
public class W {
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, string t);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern bool IsHungAppWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out R r);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint x, uint y, uint d, UIntPtr e);
  public struct R { public int L, T, Rr, B; }
}
'@
function Shot($name) {
  $b = [Windows.Forms.Screen]::PrimaryScreen.Bounds
  $i = New-Object Drawing.Bitmap $b.Width, $b.Height; $g = [Drawing.Graphics]::FromImage($i)
  try { $g.CopyFromScreen(0,0,0,0,$i.Size) } catch { "SHOT failed $_"; return }
  $s = New-Object Drawing.Bitmap $i, 800, ([int](800*$b.Height/$b.Width)); $m = New-Object IO.MemoryStream
  $s.Save($m, [Drawing.Imaging.ImageFormat]::Jpeg); "SHOT $name " + [Convert]::ToBase64String($m.ToArray())
}
$t = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process $Exe -PassThru
if ($Stall) {
  Add-Type 'using System; using System.Runtime.InteropServices; public class S { [DllImport("ntdll.dll")] public static extern int NtSuspendProcess(IntPtr h); }'
  foreach ($i in 1..100) { Get-Process msedgewebview2 -ErrorAction SilentlyContinue | ForEach-Object { [void][S]::NtSuspendProcess($_.Handle) }; Start-Sleep -Milliseconds 30 }
  Shot stall_early; Start-Sleep 32; Shot stall_late; return
}
$h = [IntPtr]::Zero
while ($t.Elapsed.TotalSeconds -lt 60) {
  $h = [W]::FindWindowW("PlanaLauncherWindow", [NullString]::Value)
  if ($h -ne [IntPtr]::Zero -and -not $made) { $made = 1; "window made after $($t.Elapsed.TotalSeconds)" }
  if ($h -ne [IntPtr]::Zero -and [W]::IsWindowVisible($h)) { "window visible after $($t.Elapsed.TotalSeconds)"; break }
  if ($p.HasExited) { "exited $($p.ExitCode)"; break }
  Start-Sleep -Milliseconds 50
}
if ($Look) { Start-Sleep 6; Shot look; return }
Start-Sleep 1; Shot second1; Start-Sleep 4; Shot first
$r = New-Object W+R; [void][W]::GetWindowRect($h, [ref]$r); "rect $($r.L) $($r.T) $($r.Rr) $($r.B)"
$w = $r.Rr - $r.L; $q = $r.B - $r.T
foreach ($pos in @(@(0.87, 0.9))) {
  [void][W]::SetCursorPos($r.L + [int]($w*$pos[0]), $r.T + [int]($q*$pos[1])); Start-Sleep 1
  [W]::mouse_event(2,0,0,0,[UIntPtr]::Zero); [W]::mouse_event(4,0,0,0,[UIntPtr]::Zero)
}
foreach ($n in 1..6) { Start-Sleep 10; "hung: $([W]::IsHungAppWindow([W]::FindWindowW('PlanaLauncherWindow', [NullString]::Value)))"; Shot "after$n" }
Get-ChildItem "$env:LOCALAPPDATA\Programs\PlanaEngine" -ErrorAction SilentlyContinue | Out-String
Get-Process | Where-Object Name -match "Plana|msedgewebview2" | Out-String
