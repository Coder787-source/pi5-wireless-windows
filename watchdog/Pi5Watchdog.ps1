# Control the Raspberry Pi 5 hardware watchdog. Writes need SYSTEM (the driver only lets SYSTEM write).
#   Pi5Watchdog.ps1 status
#   Pi5Watchdog.ps1 start [timeoutMs]    arm (1000-15000 ms); the board resets if it is not petted in time
#   Pi5Watchdog.ps1 pet
#   Pi5Watchdog.ps1 stop
param([Parameter(Mandatory)][ValidateSet('status', 'start', 'pet', 'stop')][string]$Action, [uint32]$TimeoutMs = 15000)
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class Pi5Wdt {
  [DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint c, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] i, int il, byte[] o, int ol, out int ret, IntPtr ov);
  static uint Ctl(uint fn, uint access) { return (0x22u << 16) | (access << 14) | (fn << 2); }
  public static string Run(string action, uint ms) {
    bool write = action != "status";
    SafeFileHandle h = CreateFile("\\\\.\\Pi5Pm", write ? 0xC0000000u : 0x80000000u, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
    if (h.IsInvalid) return "open failed: " + Marshal.GetLastWin32Error();
    int ret; bool ok;
    if (action == "status") {
      byte[] o = new byte[256];
      ok = DeviceIoControl(h, Ctl(0x880, 1), null, 0, o, o.Length, out ret, IntPtr.Zero);
      if (!ok) return "query failed: " + Marshal.GetLastWin32Error();
      uint rstc = BitConverter.ToUInt32(o, 64), rsts = BitConverter.ToUInt32(o, 68), wdog = BitConverter.ToUInt32(o, 72);
      return string.Format("RSTC=0x{0:X} RSTS=0x{1:X} WDOG=0x{2:X} (~{3} ms left)", rstc, rsts, wdog, (ulong)(wdog & 0xFFFFF) * 1000 / 65536);
    }
    if (action == "start") { ok = DeviceIoControl(h, Ctl(0x884, 2), BitConverter.GetBytes(ms), 4, null, 0, out ret, IntPtr.Zero); }
    else if (action == "pet") { ok = DeviceIoControl(h, Ctl(0x885, 2), null, 0, null, 0, out ret, IntPtr.Zero); }
    else { ok = DeviceIoControl(h, Ctl(0x886, 2), null, 0, null, 0, out ret, IntPtr.Zero); }
    return ok ? "ok" : "failed: " + Marshal.GetLastWin32Error();
  }
}
'@
[Pi5Wdt]::Run($Action, $TimeoutMs)
