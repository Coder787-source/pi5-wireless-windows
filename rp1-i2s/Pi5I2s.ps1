# Reads the DesignWare component registers of each RP1 I2S instance through the Pi5I2s driver.
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Pi5I2sApi {
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] static extern int CM_Get_Device_Interface_List_Size(out int len, ref Guid g, string dev, uint flags);
  [DllImport("cfgmgr32.dll", CharSet=CharSet.Unicode)] static extern int CM_Get_Device_Interface_List(ref Guid g, string dev, char[] buf, int len, uint flags);
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] i, int il, byte[] o, int ol, out int ret, IntPtr ov);
  public static string[] Paths() {
    Guid g = new Guid("6b1e4c92-27d0-4a35-9c48-e1730fa52b64"); int len;
    CM_Get_Device_Interface_List_Size(out len, ref g, null, 0); if (len < 2) return new string[0];
    char[] b = new char[len]; CM_Get_Device_Interface_List(ref g, null, b, len, 0);
    return new string(b).Split(new char[]{'\0'}, StringSplitOptions.RemoveEmptyEntries);
  }
  public static uint[] Query(string path) {
    using (var h = CreateFile(path, 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid) return null; byte[] o = new byte[40]; int r;
      if (!DeviceIoControl(h, 0x00226000, null, 0, o, o.Length, out r, IntPtr.Zero)) return null;
      uint[] u = new uint[10]; for (int i = 0; i < 10; i++) u[i] = BitConverter.ToUInt32(o, i * 4); return u;
    }
  }
}
'@
foreach ($p in [Pi5I2sApi]::Paths()) {
  $u = [Pi5I2sApi]::Query($p)
  if (-not $u) { "query failed for $p"; continue }
  "I2S$($u[2]): clkCtrl=0x{0:X} div={1} compType=0x{2:X} compVersion=0x{3:X} param1=0x{4:X} param2=0x{5:X} status=0x{6:X}" -f $u[3],$u[4],$u[5],$u[6],$u[7],$u[8],$u[9]
}
