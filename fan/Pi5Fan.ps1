# Query or set the Pi 5 fan through the Pi5Fan driver. Usage: Pi5Fan.ps1 status | set <percent> [seconds]
param([string]$Action = 'status', [int]$Percent = 100, [int]$Seconds = 5)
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
function Show { $q = [Pi5FanApi]::Query(); if (-not $q) { 'query failed (driver missing or no access)'; return }
  $u = 0..(($q.Length/4)-1) | % { [BitConverter]::ToUInt32($q, $_*4) }
  "abi=$($u[1]) percent=$($u[2]) rpm=$($u[3]) duty=$($u[5])/2078 manual=$($u[13]) failed=$($u[8]) temp=$([BitConverter]::ToInt32($q,60)/1000) C tempAgeMs=$($u[16]) policyFlags=$($u[17]) (1 spinup,2 no temp,4 stale temp,8 stalled,16 hot) tempStatus=0x$('{0:X}' -f $u[18])" }
if ($Action -eq 'set') { [Pi5FanApi]::Set([uint32]$Percent, [uint32]($Seconds*1000)); Show; Start-Sleep -Seconds $Seconds }
Show
