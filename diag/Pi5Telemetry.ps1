# Publishes Raspberry Pi 5 sensor readings as Performance Monitor counters ("Pi5 Hardware").
$cat = 'Pi5 Hardware'
$names = 'SoC Temperature (C)', 'SoC Temperature (tenths of C)', 'Fan Speed (RPM)', 'Fan Duty (%)'
if (-not [Diagnostics.PerformanceCounterCategory]::Exists($cat)) {
    $c = New-Object Diagnostics.CounterCreationDataCollection
    foreach ($n in $names) {
        [void]$c.Add((New-Object Diagnostics.CounterCreationData($n, $n, [Diagnostics.PerformanceCounterType]::NumberOfItems32)))
    }
    [void][Diagnostics.PerformanceCounterCategory]::Create($cat, 'Raspberry Pi 5 hardware sensors',
        [Diagnostics.PerformanceCounterCategoryType]::SingleInstance, $c)
}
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
$pc = @{}
foreach ($n in $names) { $pc[$n] = New-Object Diagnostics.PerformanceCounter($cat, $n, $false) }
while ($true) {
    try {
        $z = Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction Stop | Select-Object -First 1
        $tenths = [int][Math]::Round($z.CurrentTemperature - 2731.5)
        $pc['SoC Temperature (tenths of C)'].RawValue = $tenths
        $pc['SoC Temperature (C)'].RawValue = [int][Math]::Round($tenths / 10.0)
    } catch { }
    try {
        # Live values from the fan driver (the registry Diag* values are only a snapshot taken at start).
        $q = [Pi5FanApi]::Query()
        if ($q) {
            $pc['Fan Speed (RPM)'].RawValue = [int][BitConverter]::ToUInt32($q, 12)
            $pc['Fan Duty (%)'].RawValue = [int][BitConverter]::ToUInt32($q, 8)
        }
    } catch { }
    Start-Sleep -Seconds 2
}
