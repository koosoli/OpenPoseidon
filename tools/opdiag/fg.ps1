# Brings a freshly launched game window to the front (dot-sourced by the test scripts). Jobs run
# from a hidden, WMI-started PowerShell, which Windows does not let take the foreground, so the
# game window could open behind others; topmost-then-not plus the Alt-key trick lifts it.
Add-Type -Namespace MwFg -Name W -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
[DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
'@ -ErrorAction SilentlyContinue
function Bring-GameToFront([System.Diagnostics.Process]$p, [int]$timeoutSec = 90) {
  $deadline = [DateTime]::UtcNow.AddSeconds($timeoutSec)
  while ([DateTime]::UtcNow -lt $deadline -and !$p.HasExited) {
    $p.Refresh()
    if ($p.MainWindowHandle -ne [IntPtr]::Zero) {
      $h = $p.MainWindowHandle
      [MwFg.W]::ShowWindow($h, 9) | Out-Null                                  # SW_RESTORE
      [MwFg.W]::SetWindowPos($h, [IntPtr](-1), 0, 0, 0, 0, 0x0043) | Out-Null  # TOPMOST, no move/size, show
      [MwFg.W]::SetWindowPos($h, [IntPtr](-2), 0, 0, 0, 0, 0x0043) | Out-Null  # back to NOTOPMOST (stays in front)
      [MwFg.W]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [MwFg.W]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)  # Alt tap
      [MwFg.W]::SetForegroundWindow($h) | Out-Null
      Write-Host "window brought to front"
      return
    }
    Start-Sleep -Milliseconds 250
  }
}
