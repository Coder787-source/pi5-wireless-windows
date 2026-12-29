# RP1 I2S0-2

`ACPI\RPI0009\0..2` are the three Synopsys DesignWare I2S controllers in RP1 (blocks at RP1 offsets `0xa0000`,
`0xa4000`, `0xa8000`). This driver turns the shared `clk_i2s` on (xosc, divide 1) at start-up and gives
Administrators and SYSTEM bounded register access (`IOCTL_I2S_QUERY`, `IOCTL_I2S_REG`, see `public.h`).
Register access is refused while the clock is off, and no I2S register is touched at start-up.

It does **not** route pins (use the GPIO driver: GPIO18-21 alt function for I2S0/I2S1), start DMA, or provide a
Windows audio endpoint. That needs an audio miniport on top of this and the RP1 DMA service.

Clock offsets and the absence of any reset or second clock for I2S come from the Raspberry Pi Linux
`clk-rp1.c` and `rp1.dtsi`.

## PIO (`ACPI\RPI000F`) is not built

The firmware reports only 32 bytes (`0x178000-0x17801f`) for the PIO block, which cannot cover its instruction
memory and state machines, and Linux drives RP1 PIO through the RP1 firmware rather than direct register access.
A driver needs a firmware change (a full 4 KiB resource) or a way to talk to the RP1 firmware first.

## Test result (one Pi 5, 29 December 2026)

Installed on all three instances (`oem` package from workflow run 52572223009); each started OK with `CLK_I2S_CTRL` = `0x10000800`
(enabled, xosc, divide 1). `Pi5I2s.ps1` read the DesignWare component registers of each instance without any problem:
`COMP_TYPE` = `0x445701A0` (DesignWare I2S), `COMP_VERSION` = `0x3131312A` (1.11a). I2S0 and I2S1 report identical parameters
(`COMP_PARAM_1` `0x092407FE` / `0x092407EE`); I2S2 is a smaller instance (`0x026402EE`, `COMP_PARAM_2` `0x4A4`).
Nothing was sent on any pin and no audio was played.
