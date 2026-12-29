# Raspberry Pi 5 Wi-Fi and Bluetooth on Windows 11 ARM64

> [!WARNING]
> **Not ready for use yet.** This is an unfinished, experimental project, tested
> on one Raspberry Pi 5 (8 GB, C1 chip). Expect crashes, dropped Wi-Fi and
> startup failures, and possibly data loss.
>
> - Don't install it on a machine or drive you need. Back up first.
> - `Build-Pi5Image.ps1` erases the whole SSD you choose.
> - It needs Secure Boot off and Windows test signing on, which lowers Windows'
>   protection against untrusted drivers.
> - There is no release, support or warranty. Use it at your own risk.
> - Not affiliated with Microsoft, Raspberry Pi, or the authors of the projects
>   it builds on.

## Current state (29 December 2026)

This list is newer than the notes below it. Everything here was tried on one Pi 5
(8 GB) running Windows 11 ARM64 from NVMe, and nowhere else.

| Part | On the test Pi 5 |
| --- | --- |
| Windows 11 from an NVMe SSD | Starts, using a patched driver that is not included here |
| Wi-Fi (this repo's driver) | Works on 5 GHz Wi-Fi 5; about 91 Mbps down and 40 up in one test |
| Graphics driver | [RasPutWin](https://github.com/jay0lee/rasputwin)'s driver, installed over the top. Browsers report hardware-accelerated WebGL, WebGPU and video decode |
| Vulkan (Mesa v3dv, `gfx/mesa`) | Experimental. Buffer and image copies, texture uploads (8-bit and packed 16-bit formats, odd sizes, mipmaps), a drawn triangle and a compute shader give correct results, and frames can be shown in a window. Chrome with `--use-angle=vulkan` gets WebGL and WebGL2 on it. Registered by hand; slow window output; PPSSPP menus draw correctly, games not yet checked. Speed: about 3.4 Gpixels/s fill, a tiny job costs 0.07 ms |
| HDMI sound | Works on the one monitor tried |
| Fan, temperatures, watchdog, RP1 PWM/ADC/I2S | Drivers written; fan curve and PerfMon readings work; the rest are basic |
| Hardware H.265 decode | Works through our own Media Foundation decoder; Microsoft Store apps can't use it yet |
| Bluetooth | Connects, then drops. Paused |
| Ethernet, PIO, camera | Not tested, not possible with current firmware, and dropped, respectively |

Newer work is on this branch's history; older throwaway test files are on the
`mesa-test-bin` branch and are not something to install. The experimental Mesa
interface in our own graphics driver is off by default: turning it on lets any
program on the PC send unchecked commands to the GPU.

This package gets the Pi 5's CYW43455 chip working in Windows by joining two
existing open-source ports with a firmware patch for the Pi 5.

| Part | Comes from | Status |
| --- | --- | --- |
| Bluetooth | [damian5466/rpi5-windows-drivers](https://github.com/damian5466/rpi5-windows-drivers) | Released by its author; tested on a Pi 5 with the D0 chip. No Bluetooth headset microphone (SCO) support |
| Wi-Fi driver | [eggfly/rpi-windows-arm64-drivers](https://github.com/eggfly/rpi-windows-arm64-drivers), unmodified; includes logic ported from Linux `brcmfmac` | Works on a Compute Module 5; **not yet tested on a Pi 5** |
| Firmware patch | `uefi/edk2-platforms-pi5-wifi.patch` in this package | **New; compiled, but never run on hardware**. Built image: `firmware/RPI_EFI.fd` |

The Linux device trees give the Pi 5 and Compute Module 5 the same Wi-Fi power,
SDIO and Bluetooth wiring. Only the module's antenna switch differs. That is why
the driver should work on a Pi 5, but it is not proof.

## What the firmware patch does

Changes 1 and 2 come from eggfly's Compute Module 5 patch. Changes 3 and 4 are new.

1. Uses the right pin function for Wi-Fi on D0 chips. The current firmware uses
   the C0/C1 values on every board.
2. Sets up the Wi-Fi SD host as Linux `sdhci-brcmstb.c` does, so Windows finds the chip.
3. Turns the Wi-Fi chip off and on at every boot, as Linux does. This should let
   a restart recover a chip that has stopped responding.
4. Passes the board's own Wi-Fi MAC address to Windows, in the volatile UEFI
   variable `WlanMacAddress`.

## What is in this package

- `firmware/`: the patched Pi 5 firmware, built from `rpi5-uefi` 0.1a.
- `damian/`: damian5466's signed drivers, release 0.1a, which match that firmware.
  His NVMe package is not included, because it is a modified Microsoft driver.
  If you boot Windows from NVMe, get it from
  [his release](https://github.com/damian5466/rpi5-windows-drivers/releases/tag/0.1a).
- `wifi/`: the Wi-Fi installer. The driver itself is added by the build below.
- `uefi/`: the source of the firmware patch.
- `gfx/`: patches and builds for GPU drawing with Mesa.

## Build the Wi-Fi driver

1. Put these files in a GitHub repository, with `main` as its branch. Include
   `.github` and `.gitattributes`, which some file managers hide.
2. Open **Actions > Build Pi 5 wireless package**, and run it if it has not started.
3. Download `pi5-wireless-complete`. It is this package plus the Wi-Fi driver.

The Wi-Fi driver is signed with a test certificate made during the build. Its
private key is deleted at the end.

## Put Windows on an NVMe SSD

`Build-Pi5Image.ps1` puts Windows, this firmware and the patched NVMe, Ethernet,
fan and Bluetooth drivers on an SSD connected by USB. **Its full run and the
result have not been tested yet.**

You need a Windows 11 PC, a USB adapter for the SSD, and a Windows license for
the edition you choose.

1. Download the ISO from Microsoft's **Windows 11 for Arm-based PCs** page.
   Versions 24H2, 25H2 and 26H2 share the driver family used here.
2. In PowerShell as administrator, in this folder, with your SSD's drive letter:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\Build-Pi5Image.ps1 -Iso "$HOME\Downloads\Win11_Arm64.iso" -SsdDrive D
   ```

   **This erases the whole SSD, including partitions Windows does not show.** The
   script refuses internal, boot and system disks, and erases only after you
   type the SSD's name.
3. Use Safely Remove Hardware, put the SSD in the Pi, remove any SD card, and
   connect Ethernet. The bootloader must be set to boot from NVMe, and adapters
   that are not HAT+ need `PCIE_PROBE=1`.
4. After setup, run `C:\Pi5\Install.ps1` for the remaining checks and Wi-Fi.

If the SSD had a `config.txt`, its overclock lines are kept in the new one, turned
off. To make an image file instead, use `-Output D:\pi5-windows.img` in place of
`-SsdDrive`. That needs 45 GB free and never writes to a physical disk.

Windows is set up with test signing on, trusts damian5466's test certificate, and has
automatic updates off, because an update can replace the patched NVMe driver.
Install security updates yourself, with a backup and a way to restore
`C:\Windows\System32\drivers\stornvme.sys`.

If the first start shows an error and restarts, press F8 at the Windows boot
menu, choose Safe Mode, and then restart normally.

## Install on a Pi that already runs Windows

You need Windows 11 ARM64 already booting through damian5466's `rpi5-uefi`.
Bluetooth can be installed before the Wi-Fi driver is built.

**Back up first.** Copy everything on the Pi's FAT32 boot partition to another
computer. If the Pi does not boot with the new firmware, put the old files back
using that computer. If you boot from NVMe, you need an NVMe adapter for that, or
an SD card with the old files to boot from.

1. Turn off Secure Boot, then run these as administrator:

   ```powershell
   bcdedit /set testsigning on
   powercfg /h off
   ```

2. Replace only `RPI_EFI.fd` on the FAT32 boot partition with `firmware/RPI_EFI.fd`.
   Keep your `config.txt`, `RPI_NV0.bin` and `RPI_NV1.bin`: they hold your
   overclock and firmware settings. If you have no `RPI_NV` files, your settings
   are stored inside the old `RPI_EFI.fd` and will be reset. See "NVMe, PCIe speed and overclocking".
   Shut down, unplug the power for a few seconds, and start again.
3. Extract this package on the Pi. In PowerShell as administrator:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\Install.ps1 -CheckOnly
   powershell -ExecutionPolicy Bypass -File .\Install.ps1
   ```

   This installs Bluetooth, and Wi-Fi if the driver is present. Add
   `-AllDamianDrivers` to install all 22 of damian5466's drivers, including
   graphics, Ethernet and fan control.
4. Restart, then pair devices and choose a network as usual.

## NVMe, PCIe speed and overclocking

- Windows on NVMe needs damian5466's patched NVMe driver. `Install.ps1` never
  installs, removes or replaces a storage driver.
- **PCIe speed** defaults to Gen 2. The Gen 3 setting is in the firmware menu
  (press Esc at startup): **Device Manager > Raspberry Pi Configuration > PCI
  Express > Link Speed**. This firmware does not read `dtparam=pciex1_gen=3`.
- `arm_freq` and `v3d_freq` stay in `config.txt`. The Wi-Fi SD host and Bluetooth
  UART use separate fixed clocks in the Pi 5 device tree.
- For the first boot, use stock clocks and Gen 2, so that instability is not
  mistaken for a driver fault.
- damian5466 tested his drivers only on a D0 chip. Older Pi 5 boards have C1.

## Limits and warnings

- Test signing lowers Windows' protection against untrusted drivers, and needs
  Secure Boot off. Use a machine you can afford to reinstall.
- The installer trusts damian5466's test certificate and, for Wi-Fi, the one from
  your build. Windows will then accept anything signed with those keys.
- Never install a driver for SDIO function 2 (`SD\VID_02D0&PID_4345&FN_2`). It
  makes the chip disappear.
- Restart Windows instead of disabling and re-enabling the Wi-Fi adapter.
- On the Compute Module 5, Wi-Fi reached about 30 Mbps down and 15 Mbps up on
  2.4 GHz. WPA2 works; WPA3 and sleep are untested.

## If Wi-Fi does not appear

Run `wifi\tools\wifi_diag.ps1` and `wifi\tools\read_diag.ps1`.
`DiagSvcStage` shows how far the driver got: 60 is firmware loaded, 120 is ready,
130 is networks found and 140 is connected. The output can contain nearby network
names, so check it before you share it.

## Licenses

- `uefi/`: BSD-2-Clause-Patent, the same as edk2-platforms.
- `Install.ps1`, `wifi/Install-Pi5Wifi.ps1` and the workflow: MIT.
- `gfx/`: MIT for the Mesa patch and tools; BSD-2-Clause-Patent for the patches to
  damian5466's drivers.
- `damian/`: BSD-2-Clause-Patent, except where a package has its own license file.
  See `damian/SOURCE.txt`.
- Wi-Fi driver: GPL-3.0-or-later. The chip firmware has its own license.
