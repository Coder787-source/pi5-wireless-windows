# SPDX-License-Identifier: BSD-2-Clause-Patent
# Installs the PWM0 driver on ACPI\RPI0008\0 only. The Pi 5 fan (ACPI\RPI0008\1) has the
# same hardware ID, so a normal "pnputil /install" would take the fan driver over too.
# Run in an elevated PowerShell, from the folder with pi5pwm.inf, .cat, .sys and the .cer.
param([string]$Folder = $PSScriptRoot, [string]$Instance = 'ACPI\RPI0008\0')
$ErrorActionPreference = 'Stop'
$inf = Join-Path $Folder 'pi5pwm.inf'
if (-not (Test-Path $inf)) { throw "pi5pwm.inf not found in $Folder" }
if ($Instance -ne 'ACPI\RPI0008\0') { throw 'Only ACPI\RPI0008\0 (PWM0) is allowed; \1 is the fan.' }
foreach ($cer in Get-ChildItem $Folder -Filter *.cer) {
  certutil -addstore -f Root $cer.FullName | Out-Null
  certutil -addstore -f TrustedPublisher $cer.FullName | Out-Null
}
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Text;
public static class DevInstall {
  [StructLayout(LayoutKind.Sequential)] public struct SP_DEVINFO_DATA { public int cbSize; public Guid ClassGuid; public int DevInst; public IntPtr Reserved; }
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct SP_DEVINSTALL_PARAMS { public int cbSize; public int Flags; public int FlagsEx; public IntPtr hwndParent; public IntPtr InstallMsgHandler; public IntPtr InstallMsgHandlerContext; public IntPtr FileQueue; public IntPtr ClassInstallReserved; public int Reserved; [MarshalAs(UnmanagedType.ByValTStr, SizeConst=260)] public string DriverPath; }
  [StructLayout(LayoutKind.Sequential, CharSet=CharSet.Unicode)] public struct SP_DRVINFO_DATA { public int cbSize; public int DriverType; public IntPtr Reserved; [MarshalAs(UnmanagedType.ByValTStr, SizeConst=256)] public string Description; [MarshalAs(UnmanagedType.ByValTStr, SizeConst=256)] public string MfgName; [MarshalAs(UnmanagedType.ByValTStr, SizeConst=256)] public string ProviderName; public long DriverDate; public long DriverVersion; }
  [DllImport("setupapi.dll", SetLastError=true)] static extern IntPtr SetupDiCreateDeviceInfoList(IntPtr g, IntPtr h);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool SetupDiOpenDeviceInfo(IntPtr s, string id, IntPtr h, int f, ref SP_DEVINFO_DATA d);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool SetupDiGetDeviceInstallParams(IntPtr s, ref SP_DEVINFO_DATA d, ref SP_DEVINSTALL_PARAMS p);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool SetupDiSetDeviceInstallParams(IntPtr s, ref SP_DEVINFO_DATA d, ref SP_DEVINSTALL_PARAMS p);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiBuildDriverInfoList(IntPtr s, ref SP_DEVINFO_DATA d, int type);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool SetupDiEnumDriverInfo(IntPtr s, ref SP_DEVINFO_DATA d, int type, int idx, ref SP_DRVINFO_DATA i);
  [DllImport("setupapi.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool SetupDiSetSelectedDriver(IntPtr s, ref SP_DEVINFO_DATA d, ref SP_DRVINFO_DATA i);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
  [DllImport("newdev.dll", SetLastError=true, CharSet=CharSet.Unicode)] static extern bool DiInstallDevice(IntPtr h, IntPtr s, ref SP_DEVINFO_DATA d, ref SP_DRVINFO_DATA i, int flags, out bool reboot);
  public static string Run(string instance, string inf) {
    IntPtr set = SetupDiCreateDeviceInfoList(IntPtr.Zero, IntPtr.Zero);
    if (set == (IntPtr)(-1)) return "CreateDeviceInfoList " + Marshal.GetLastWin32Error();
    try {
      var d = new SP_DEVINFO_DATA(); d.cbSize = Marshal.SizeOf(d);
      if (!SetupDiOpenDeviceInfo(set, instance, IntPtr.Zero, 0, ref d)) return "OpenDeviceInfo " + Marshal.GetLastWin32Error();
      var p = new SP_DEVINSTALL_PARAMS(); p.cbSize = Marshal.SizeOf(p);
      if (!SetupDiGetDeviceInstallParams(set, ref d, ref p)) return "GetInstallParams " + Marshal.GetLastWin32Error();
      p.Flags |= 0x00010000; /* DI_ENUMSINGLEINF */ p.DriverPath = inf;
      if (!SetupDiSetDeviceInstallParams(set, ref d, ref p)) return "SetInstallParams " + Marshal.GetLastWin32Error();
      if (!SetupDiBuildDriverInfoList(set, ref d, 2)) return "BuildDriverInfoList " + Marshal.GetLastWin32Error();
      var i = new SP_DRVINFO_DATA(); i.cbSize = Marshal.SizeOf(i);
      if (!SetupDiEnumDriverInfo(set, ref d, 2, 0, ref i)) return "EnumDriverInfo (INF does not match this device or is not signed) " + Marshal.GetLastWin32Error();
      if (!SetupDiSetSelectedDriver(set, ref d, ref i)) return "SetSelectedDriver " + Marshal.GetLastWin32Error();
      bool reboot;
      if (!DiInstallDevice(IntPtr.Zero, set, ref d, ref i, 0, out reboot)) return "DiInstallDevice " + Marshal.GetLastWin32Error();
      return reboot ? "OK (restart needed)" : "OK";
    } finally { SetupDiDestroyDeviceInfoList(set); }
  }
}
'@
"Installing $inf on $Instance"
[DevInstall]::Run($Instance, $inf)
Get-PnpDevice -InstanceId 'ACPI\RPI0008\0','ACPI\RPI0008\1' | Select-Object InstanceId,Status,Problem | Format-Table -AutoSize | Out-String
foreach ($i in 'ACPI\RPI0008\0','ACPI\RPI0008\1') { "$i driver: " + (Get-PnpDeviceProperty -InstanceId $i -KeyName 'DEVPKEY_Device_DriverInfPath').Data }
