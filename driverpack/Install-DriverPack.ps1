# Installs every driver package found under -Path (one sub-folder per driver, each with an .inf, .sys, .cat and .cer).
# Works on Pi 5, Pi 500 and Compute Module 5: a driver only binds to a device if the firmware exposes its ACPI ID,
# so packages for hardware your board lacks (for example the fan on a Pi 500) simply stay unused.
# Run from an elevated PowerShell on the Pi. Test-signed drivers need test signing on (bcdedit /set testsigning on).
param([Parameter(Mandatory)][string]$Path, [switch]$WhatIf)
$ErrorActionPreference = 'Stop'
$inf = Get-ChildItem $Path -Recurse -Filter *.inf
if (-not $inf) { throw "No .inf files under $Path" }
foreach ($i in $inf) {
    $cer = Get-ChildItem $i.DirectoryName -Filter *.cer | Select-Object -First 1
    "== $($i.Name)"
    if ($WhatIf) { continue }
    if ($cer) { certutil -addstore -f Root $cer.FullName | Out-Null; certutil -addstore -f TrustedPublisher $cer.FullName | Out-Null }
    pnputil /add-driver $i.FullName /install | Select-Object -Last 2
}
"Done. Run Get-Pi5Inventory.ps1 to see which devices have drivers."
