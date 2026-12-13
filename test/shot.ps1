param([string]$exe, [string]$out, [int]$page)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices; using System.Drawing;
public static class Snap {
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  public struct RECT { public int L, T, R, B; }
  public static void Shot(IntPtr h, string file) {
    RECT r; GetWindowRect(h, out r);
    using (var bmp = new Bitmap(r.R - r.L, r.B - r.T)) { using (var g = Graphics.FromImage(bmp)) { var dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); } bmp.Save(file); }
  }
}
"@ -ReferencedAssemblies System.Drawing
$env:VICEHA_SETUP_PAGE = "$page"
$p = Start-Process $exe -PassThru
Start-Sleep -Milliseconds 2500
$p.Refresh()
[Snap]::Shot($p.MainWindowHandle, $out)
Stop-Process -Id $p.Id
