# RP1 ADC (experimental)

Five-channel 12-bit ADC; channel 4 is the on-die temperature sensor.

The first build froze a Raspberry Pi 5 because it read the ADC block while the
block's clock (`CLK_ADC_CTRL`, clocks_main + 0x144) was off. This version turns the
clock on first (same sequence as RasPutWin's clock driver), never touches the ADC at
start-up, and refuses to read unless the clock bit is confirmed set.

Check before installing on a board: the clock block address used here (RP1 window +
0x18000) must match the `ACPI\RPI0003` memory resource.
