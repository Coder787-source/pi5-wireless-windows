# Installs the Pi 5 HDMI audio driver: trusts its test certificate, stages it, creates the device.
$ErrorActionPreference = 'Stop'
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'Run this on the Raspberry Pi 5.' }
$log = Join-Path $PSScriptRoot 'install-log.txt'
Start-Transcript -Path $log -Force | Out-Null
try {
    $cer = Join-Path $PSScriptRoot 'pi5-audio-test.cer'
    foreach ($store in 'Root', 'TrustedPublisher') { certutil -f -addstore $store $cer | Out-Null }
    $inf = Join-Path $PSScriptRoot 'pi5hdmiaudio.inf'
    pnputil /add-driver $inf
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class Pi5Device {
    [StructLayout(LayoutKind.Sequential)]
    struct DevInfo { public int Size; public Guid Class; public int Inst; public IntPtr Reserved; }
    [DllImport("setupapi.dll", SetLastError = true)] static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid c, IntPtr h);
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool SetupDiCreateDeviceInfoW(IntPtr s, string name, ref Guid c, string desc, IntPtr h, int flags, ref DevInfo d);
    [DllImport("setupapi.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr s, ref DevInfo d, int prop, byte[] value, int size);
    [DllImport("setupapi.dll", SetLastError = true)] static extern bool SetupDiCallClassInstaller(int f, IntPtr s, ref DevInfo d);
    [DllImport("setupapi.dll")] static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
    [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr h, string id, string inf, int flags, out bool reboot);
    public static void Create(string id) {
        var media = new Guid("4d36e96c-e325-11ce-bfc1-08002be10318");
        IntPtr set = SetupDiCreateDeviceInfoList(ref media, IntPtr.Zero);
        if (set == new IntPtr(-1)) throw new Win32Exception();
        try {
            var d = new DevInfo(); d.Size = Marshal.SizeOf(typeof(DevInfo));
            if (!SetupDiCreateDeviceInfoW(set, "MEDIA", ref media, null, IntPtr.Zero, 1, ref d)) throw new Win32Exception();
            var ids = System.Text.Encoding.Unicode.GetBytes(id + "\0\0");
            if (!SetupDiSetDeviceRegistryPropertyW(set, ref d, 1, ids, ids.Length)) throw new Win32Exception();
            if (!SetupDiCallClassInstaller(0x19, set, ref d)) throw new Win32Exception();
        } finally { SetupDiDestroyDeviceInfoList(set); }
    }
    public static bool Update(string id, string inf) {
        bool reboot;
        if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, id, inf, 1, out reboot)) throw new Win32Exception();
        return reboot;
    }
}
'@
    Remove-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\pi5hdmiaudio' -Name Trip -ErrorAction SilentlyContinue
    $mine = { Get-PnpDevice -Class MEDIA -ErrorAction SilentlyContinue | Where-Object {
        (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_HardwareIds -ErrorAction SilentlyContinue).Data -contains 'Root\Pi5HdmiAudio' } }
    if (!(& $mine)) { [Pi5Device]::Create('Root\Pi5HdmiAudio') }
    $reboot = [Pi5Device]::Update('Root\Pi5HdmiAudio', $inf)
    Start-Sleep -Seconds 3
    & $mine | Format-List FriendlyName, Status, Problem
    Write-Host "Restart needed: $reboot"
    Write-Host 'Done. Click the speaker icon by the clock and play something.'
} catch {
    Write-Host "FAILED: $($_.Exception.Message)" -ForegroundColor Red
} finally {
    Stop-Transcript | Out-Null
}
