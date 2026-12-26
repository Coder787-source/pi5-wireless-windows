# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
Install the CYW43455 Wi-Fi driver on a Raspberry Pi 5 running Windows 11 ARM64.
.DESCRIPTION
Run in an elevated PowerShell on the Pi, from the extracted pi5-wifi-driver package.
Trusts this package's test certificate, installs the drivers for SDIO functions
1 and 3, and sets the board's own MAC address. Function 2 must stay driverless.
.PARAMETER CheckOnly
Report whether the board is ready, without changing anything.
#>
[CmdletBinding()]
param([switch]$CheckOnly)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$identity = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (!$identity.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run this in an elevated PowerShell.' }
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'Run this in native ARM64 PowerShell on the Raspberry Pi 5.' }

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class Pi5Firmware {
    [StructLayout(LayoutKind.Sequential, Pack = 4)]
    struct TokenPrivileges { public uint Count; public long Luid; public uint Attributes; }
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool LookupPrivilegeValueW(string system, string name, out long luid);
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool AdjustTokenPrivileges(IntPtr token, bool disableAll, ref TokenPrivileges state, uint length, IntPtr previous, IntPtr returned);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern uint GetFirmwareEnvironmentVariableW(string name, string guid, byte[] buffer, uint size);

    // Returns null when the variable does not exist or cannot be read.
    public static byte[] Read(string name, string guid, int size) {
        IntPtr token;
        if (!OpenProcessToken(GetCurrentProcess(), 0x28, out token)) throw new Win32Exception();
        try {
            var state = new TokenPrivileges { Count = 1, Attributes = 2 };
            if (!LookupPrivilegeValueW(null, "SeSystemEnvironmentPrivilege", out state.Luid)) throw new Win32Exception();
            if (!AdjustTokenPrivileges(token, false, ref state, 0, IntPtr.Zero, IntPtr.Zero)) throw new Win32Exception();
        } finally { CloseHandle(token); }
        var buffer = new byte[size];
        return GetFirmwareEnvironmentVariableW(name, guid, buffer, (uint)size) == size ? buffer : null;
    }
}
'@

$ready = $true
function Report([bool]$Ok, [string]$Good, [string]$Bad) {
    if ($Ok) { Write-Host "[ok]   $Good" } else { Write-Warning $Bad; $script:ready = $false }
}

Report ((bcdedit /enum '{current}' | Out-String) -match '(?im)^testsigning\s+Yes') 'Test signing is on.' `
    'Test signing is off. Run: bcdedit /set testsigning on   then restart (Secure Boot must be off).'

$functions = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match '^SD\\VID_02D0&PID_(4345|A9BF)&FN_[123]' })
Report ($functions.Count -ge 3) "The Wi-Fi chip is visible to Windows ($($functions.Count) SDIO functions)." `
    'Windows does not see the Wi-Fi chip. Boot the patched RPI_EFI.fd, then unplug the power for a few seconds and try again.'

$fn2 = $functions | Where-Object InstanceId -match '&FN_2'
$fn2Service = if ($fn2) { ($fn2 | Get-PnpDeviceProperty -KeyName DEVPKEY_Device_Service).Data }
Report (!$fn2Service) 'SDIO function 2 has no driver, as required.' `
    "SDIO function 2 has driver '$fn2Service'. Remove it first: it makes the chip disappear."

$macBytes = [Pi5Firmware]::Read('WlanMacAddress', '{677a7ac5-7d92-4288-8bf0-97048102d11c}', 6)
$mac = if ($macBytes) { ($macBytes | ForEach-Object { $_.ToString('X2') }) -join '' }
if ($mac) { Write-Host '[ok]   The firmware provides this board''s Wi-Fi MAC address.' }
else { Write-Warning 'The firmware provides no Wi-Fi MAC address; the driver will generate a stable one.' }

if ($CheckOnly) { return }
if (!$ready) { throw 'Fix the warnings above first. Nothing was changed.' }

$certificate = Join-Path $PSScriptRoot 'pi5-wifi-test.cer'
$infs = 'driver\cyw43455null\cyw43455null.inf', 'driver\cyw43455\cyw43455.inf' | ForEach-Object { Join-Path $PSScriptRoot $_ }
foreach ($file in @($certificate) + $infs) { if (!(Test-Path -LiteralPath $file)) { throw "Package is incomplete: $file" } }

foreach ($store in 'Root', 'TrustedPublisher') {
    Import-Certificate -FilePath $certificate -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
}
foreach ($inf in $infs) {
    pnputil.exe /add-driver $inf /install
    # 259: Windows already uses this driver. 3010: restart needed.
    if ($LASTEXITCODE -notin 0, 259, 3010) { throw "pnputil failed for $inf (exit $LASTEXITCODE)" }
}

if ($mac) {
    $class = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e972-e325-11ce-bfc1-08002be10318}'
    $key = Get-ChildItem $class -ErrorAction SilentlyContinue | Where-Object {
        $_.PSChildName -match '^\d{4}$' -and $_.GetValue('MatchingDeviceId') -match '^sd\\vid_02d0&pid_(4345|a9bf)&fn_1'
    } | Select-Object -First 1
    if (!$key) { Write-Warning 'Adapter settings not found, so the MAC address was not set. Run this script again after the restart.' }
    elseif ($key.GetValue('MacAddress')) { Write-Host 'Kept the MAC address that is already configured.' }
    else { Set-ItemProperty $key.PSPath -Name MacAddress -Value $mac; Write-Host 'Set the board''s own Wi-Fi MAC address.' }
}
Write-Host 'Done. Restart Windows (do not disable and re-enable the adapter), then pick a network from the taskbar.'
