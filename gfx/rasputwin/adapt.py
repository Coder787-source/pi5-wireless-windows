# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Adapts a RasPutWin checkout so its graphics driver runs on rpi5-uefi's Windows setup.

Usage: adapt.py <rasputwin checkout>. Every edit must match exactly once, so a changed
upstream fails here instead of producing a driver that misbehaves."""
import pathlib, re, shutil, sys

root = pathlib.Path(sys.argv[1])
here = pathlib.Path(__file__).resolve().parent

def edit(path, *pairs):
    f = root / path
    text = f.read_text(encoding="utf-8").replace("\r\n", "\n")
    for old, new in pairs:
        if text.count(old) != 1:
            sys.exit(f"{path}: expected one match, found {text.count(old)}: {old[:70]!r}")
        text = text.replace(old, new)
    f.write_text(text, encoding="utf-8", newline="\r\n")

# Firmware requests go to rpi5-uefi's mailbox driver, which already owns the mailbox.
edit("drivers/include/rasputwin_hw.h",
     ('L"\\\\DosDevices\\\\Bcm2712Mbox"', 'L"\\\\Device\\\\Pi5Mailbox"'))

# Nothing here turns on the video decoder's clock, so its registers must not be touched.
edit("drivers/vc7km/dxgk_entry_m1.c",
     ("    va = MmMapIoSpaceEx(phys, VC7_LEN_HEVC_INTC, PAGE_READWRITE | PAGE_NOCACHE);\n",
      "    va = NULL; /* rpi5-uefi: the decoder's clock is off */\n"),
     ("    Vc7MmioWrite32(ext, Vc7MmioHevcIntc, 0x00UL, 0);\n", ""))

edit("drivers/vc7km/vc7km.inf",
     ("%Vc7Km.DeviceDesc% = Vc7Km_Install, ACPI\\VEN_BRCM&DEV_2720\n", ""),
     ("Vc7Km_Install, ACPI\\BRCM2720", "Vc7Km_Install, ACPI\\RPI1001"),
     ("%ManufacturerName% = Standard,NTARM64.10.0...16299", "%ManufacturerName% = Standard,NTARM64.10.0...25319"),
     ("[Standard.NTARM64.10.0...16299]", "[Standard.NTARM64.10.0...25319]"),
     ("vc7umd11.dll = 1,,\n", "vc7umd11.dll = 1,,\npi5vc7res.sys = 1,,\n"),
     ("[Vc7Km_CopyFiles]\nvc7km.sys\nvc7umd11.dll\n", "[Vc7Km_CopyFiles]\nvc7km.sys\nvc7umd11.dll\npi5vc7res.sys\n"),
     ("AddService = vc7km, 0x00000002, Vc7Km_Service_Inst\n",
      "AddService = vc7km, 0x00000002, Vc7Km_Service_Inst\n"
      "AddService = pi5vc7res,, Pi5Res_Service_Inst\n\n"
      "[Pi5Res_Service_Inst]\n"
      "DisplayName   = %Pi5Res.ServiceDesc%\n"
      "ServiceType   = 1\nStartType     = 3\nErrorControl  = 1\n"
      "ServiceBinary = %13%\\pi5vc7res.sys\n\n"
      "[Vc7Km_Install.NTARM64.Filters]\n"
      "AddFilter = pi5vc7res,, Pi5Res_Filter\n\n"
      "[Pi5Res_Filter]\nFilterPosition = Lower\n\n"
      "[Vc7Km_Install.NTARM64.Wdf]\nKmdfService = pi5vc7res, Pi5Res_Wdf\n\n"
      "[Pi5Res_Wdf]\nKmdfLibraryVersion = 1.33\n"),
     ('ManufacturerName = "RasPutWin Project"', 'ManufacturerName = "RasPutWin Project, adapted for rpi5-uefi"'),
     ('Vc7Km.ServiceDesc = ', 'Pi5Res.ServiceDesc = "Pi 5 graphics resource layout"\nVc7Km.ServiceDesc = '))

edit("tools/windows/build_vc7_gpu.ps1",
     ('$signFiles = @("$OutDir\\$DriverName.sys")\n',
      '$signFiles = @("$OutDir\\$DriverName.sys", "$OutDir\\pi5vc7res.sys")\n'),
     ('Write-Host "=== [3/4] Running InfVerif & Inf2Cat ===" -ForegroundColor Cyan\n',
      'Copy-Item $env:PI5_RES_SYS (Join-Path $OutDir "pi5vc7res.sys") -Force\n'
      'Write-Host "=== [3/4] Running InfVerif & Inf2Cat ===" -ForegroundColor Cyan\n'))

# These are not RasPutWin's builds, so they must not carry its certificate name.
theirs = "CN=RasPutWin Kernel Driver Signing CA, O=RasPutWin Project"
for name in ("New-DriverSigningCert", "build_vc7umd11", "build_vc7_gpu"):
    f = root / f"tools/windows/{name}.ps1"
    text = f.read_text(encoding="utf-8")
    if theirs not in text: sys.exit(f"{name}: certificate name not found")
    f.write_text(text.replace(theirs, "CN=Pi 5 graphics test build"), encoding="utf-8")
print("adapted", root)
