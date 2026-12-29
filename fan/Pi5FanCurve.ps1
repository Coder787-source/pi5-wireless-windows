# User-editable fan curve for the Pi 5. Runs in the background and tells the Pi5Fan driver what speed to hold,
# based on the CPU temperature, using the points in fan-curve.json (temperature in C -> fan percent).
# Safety: the driver keeps its own watchdog (full speed when the temperature is missing/stale, the fan stalls, or >= 75 C),
# and every request here only lasts a few seconds, so if this script stops the driver goes back to its built-in curve.
# Usage: Pi5FanCurve.ps1 [-Config fan-curve.json] [-Once]   (-Once prints what it would do and applies it one time)
param([string]$Config = (Join-Path $PSScriptRoot 'fan-curve.json'), [switch]$Once, [int]$Seconds = 0)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Pi5FanApi {
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] static extern int CM_Get_Device_Interface_List_Size(out int len, ref Guid g, string dev, uint flags);
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] static extern int CM_Get_Device_Interface_List(ref Guid g, string dev, char[] buf, int len, uint flags);
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] i, int il, byte[] o, int ol, out int ret, IntPtr ov);
  public static string Path() {
    Guid g = new Guid("d8ec3564-b921-4cef-afe7-9cf7d5622511"); int len;
    CM_Get_Device_Interface_List_Size(out len, ref g, null, 0); if (len < 2) return null;
    char[] b = new char[len]; CM_Get_Device_Interface_List(ref g, null, b, len, 0); return new string(b).Split('\0')[0];
  }
  public static SafeFileHandle Open(bool write) { string p = Path(); if (p == null) return null; return CreateFile(p, write ? 0xC0000000u : 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero); }
  public static byte[] Query() {
    using (var h = Open(false)) { if (h == null || h.IsInvalid) return null; byte[] o = new byte[256]; int r;
      if (!DeviceIoControl(h, 0x00226000, null, 0, o, o.Length, out r, IntPtr.Zero)) return null; Array.Resize(ref o, r); return o; }
  }
  public static string Set(uint pct, uint ms) {
    using (var h = Open(true)) { if (h == null || h.IsInvalid) return "open failed";
      byte[] i = new byte[16]; BitConverter.GetBytes(16u).CopyTo(i,0); BitConverter.GetBytes(2u).CopyTo(i,4); BitConverter.GetBytes(pct).CopyTo(i,8); BitConverter.GetBytes(ms).CopyTo(i,12);
      int r; if (!DeviceIoControl(h, 0x0022A004, i, 16, null, 0, out r, IntPtr.Zero)) return "ioctl failed " + Marshal.GetLastWin32Error();
      return "ok"; }
  }
}
'@

function Load-Curve {
  $c = Get-Content $Config -Raw | ConvertFrom-Json
  $pts = @($c.points | ForEach-Object { , @([double]$_[0], [double]$_[1]) } | Sort-Object { $_[0] })
  if ($pts.Count -lt 2) { throw 'fan-curve.json needs at least two points' }
  foreach ($p in $pts) { if ($p[1] -lt 0 -or $p[1] -gt 100) { throw 'percent must be 0-100' } }
  [pscustomobject]@{ Points = $pts; MinPercent = [double]$c.minPercent; HoldMs = [uint32]$c.holdMs; IntervalMs = [int]$c.intervalMs; MaxStaleMs = [uint32]$c.maxTempAgeMs }
}
function Pct($pts, [double]$t, [double]$min) {
  if ($t -le $pts[0][0]) { $v = $pts[0][1] }
  elseif ($t -ge $pts[-1][0]) { $v = $pts[-1][1] }
  else { for ($i = 1; $i -lt $pts.Count; $i++) { if ($t -le $pts[$i][0]) { $a = $pts[$i-1]; $b = $pts[$i]; $v = $a[1] + ($b[1]-$a[1]) * ($t-$a[0]) / ($b[0]-$a[0]); break } } }
  [uint32][Math]::Round([Math]::Max($v, $min))
}
$cv = Load-Curve
$end = if ($Seconds -gt 0) { (Get-Date).AddSeconds($Seconds) } else { [datetime]::MaxValue }
$last = -1
try {
  while ((Get-Date) -lt $end) {
    $q = [Pi5FanApi]::Query()
    if ($q) {
      $u = 0..(($q.Length/4)-1) | % { [BitConverter]::ToUInt32($q, $_*4) }
      $t = [BitConverter]::ToInt32($q, 60) / 1000.0
      $ageOk = $u[16] -le $cv.MaxStaleMs -and (($u[17] -band 6) -eq 0)   # flags 2 no temp, 4 stale temp
      if ($ageOk) {
        $want = Pct $cv.Points $t $cv.MinPercent
        if ($want -ne $last) { Write-Host ("{0:HH:mm:ss} temp {1:N1} C -> fan {2}%" -f (Get-Date), $t, $want); $last = $want }
        [void][Pi5FanApi]::Set($want, $cv.HoldMs)
      } else { Write-Host 'temperature missing or stale: leaving the fan to the driver'; $last = -1 }
    }
    if ($Once) { break }
    Start-Sleep -Milliseconds $cv.IntervalMs
  }
} finally { [void][Pi5FanApi]::Set(0, 1) }   # release: manual request expires immediately, driver curve resumes
