# RP1 ADC

Five-channel 12-bit ADC (`ACPI\RPI000B`); channel 4 is the on-die temperature sensor.

The first build froze a Raspberry Pi 5 because it read the ADC block while the
block's clock (`CLK_ADC_CTRL`, clocks_main + 0x144) was off. This version turns the
clock on first (same sequence as RasPutWin's clock driver), never touches the ADC at
start-up, and refuses to read unless the clock bit is confirmed set.

Tested on one Pi 5 on 28 December 2026: the driver starts, `CLK_ADC_CTRL` reads back
0x10000800, and a channel 4 read returned 820 (661 mV, 53.1 C), in line with the
board's thermal zone. External channels 0-3 are not tested (the pins need the ADC
function selected). The clock block address (RP1 window + 0x18000) matches the
`ACPI\RPI0003` memory resource. Test with `IOCTL_ADC_READ` in `public.h`.
