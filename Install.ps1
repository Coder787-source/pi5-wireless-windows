# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
Install Raspberry Pi 5 Bluetooth and Wi-Fi drivers on Windows 11 ARM64.
.DESCRIPTION
Run in an elevated ARM64 PowerShell on the Pi, after booting firmware\RPI_EFI.fd.
Installs damian5466's Bluetooth drivers, then the Wi-Fi driver if this copy of
the package contains one.
.PARAMETER AllDamianDrivers
Install all 22 bundled drivers from damian5466 (graphics, Ethernet, fan, GPIO
and others), not only the three that Bluetooth needs.
.PARAMETER CheckOnly
Report whether the board is ready, without changing anything.
#>
[CmdletBinding()]
param([switch]$AllDamianDrivers, [switch]$CheckOnly)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$identity = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (!$identity.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'Run this in an elevated PowerShell.' }
if ($env:PROCESSOR_ARCHITECTURE -ne 'ARM64') { throw 'Run this in native ARM64 PowerShell on the Raspberry Pi 5.' }

$damian = Join-Path $PSScriptRoot 'damian'
$wifiScript = Join-Path $PSScriptRoot 'wifi\Install-Pi5Wifi.ps1'
$hasWifi = Test-Path -LiteralPath (Join-Path $PSScriptRoot 'wifi\driver\cyw43455\cyw43455.sys')

$testSigning = (bcdedit /enum '{current}' | Out-String) -match '(?im)^testsigning\s+Yes'
$radio = @(Get-PnpDevice -PresentOnly | Where-Object InstanceId -like 'ACPI\RPI1017*')
if ($testSigning) { Write-Host '[ok]   Test signing is on.' }
else { Write-Warning 'Test signing is off. Run: bcdedit /set testsigning on   then restart (Secure Boot must be off).' }
if ($radio) { Write-Host '[ok]   The firmware describes the Bluetooth radio.' }
else { Write-Warning 'The firmware does not describe the Bluetooth radio. Boot firmware\RPI_EFI.fd first.' }

if ($CheckOnly) {
    & $wifiScript -CheckOnly
    if (!$hasWifi) { Write-Host 'This copy has no compiled Wi-Fi driver yet. See README.md, "Build the Wi-Fi driver".' }
    return
}
if (!$testSigning -or !$radio) { throw 'Fix the warnings above first. Nothing was changed.' }

if ($AllDamianDrivers) {
    & (Join-Path $damian 'install.ps1') -TrustTestCertificate
} else {
    foreach ($store in 'Root', 'TrustedPublisher') {
        Import-Certificate -FilePath (Join-Path $damian 'RPi5-test.cer') -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
    }
    & (Join-Path $damian 'install.ps1') -VerifyOnly
    # Pin control, then the UART, then the radio that uses both.
    foreach ($inf in 'bcm2712-gpio\pi5bcmgpio.inf', 'bcm2712-uart\pi5bcmuart.inf', 'cyw-bluetooth\pi5bluetooth.inf') {
        pnputil.exe /add-driver (Join-Path $damian $inf) /install
        # 259: Windows already uses this driver. 3010: restart needed.
        if ($LASTEXITCODE -notin 0, 259, 3010) { throw "pnputil failed for $inf (exit $LASTEXITCODE)" }
    }
}
Write-Host 'Bluetooth drivers installed.'

if ($hasWifi) { & $wifiScript }
else { Write-Warning 'Wi-Fi was skipped: this copy has no compiled Wi-Fi driver. See README.md, "Build the Wi-Fi driver".' }
Write-Host 'Restart Windows to finish.'
