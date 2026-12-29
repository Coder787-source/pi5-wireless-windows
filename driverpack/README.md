# Driver pack for Pi 5, Pi 500 and CM5

The Pi 500 and Compute Module 5 use the same BCM2712 chip and RP1 I/O chip as the Pi 5, so the same drivers apply.
Windows binds a driver by the ACPI device ID that the UEFI firmware exposes. Nothing here checks the board model.

- `Get-Pi5Inventory.ps1` shows which hardware blocks the firmware exposes and whether each has a working driver.
- `Install-DriverPack.ps1 -Path <folder>` installs every driver package in a folder (trusts its test certificate first).

Untested on Pi 500 and CM5: no such hardware was available. Expected board differences:

- Pi 500: no fan header (the fan driver stays idle), keyboard-integrated board, same Wi-Fi/Bluetooth module.
- CM5: Wi-Fi/Bluetooth, eMMC and fan depend on the module variant and carrier board.
- Firmware must come from a Pi 500/CM5 build of the UEFI firmware; the drivers cannot replace it.
