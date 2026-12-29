# RP1 PWM0

Four PWM channels on the 40-pin header (`ACPI\RPI0008\0`): channel 0 = GPIO12, 1 = GPIO13,
2 = GPIO18, 3 = GPIO19. The 50 MHz counter gives periods from 40 ns to about 335 ms.

* The fan is PWM1 (`ACPI\RPI0008\1`) and has the same hardware ID. **Never install this with
  `pnputil /install`**; use `Install-Pwm.ps1`, which installs on PWM0 only. The driver also
  refuses to start on any block that is not PWM0.
* Like the ADC driver, it turns the block's clock on first (`CLK_PWM0_CTRL`, clocks_main + 0x74,
  xosc, divide 1) and touches no PWM or pin register at start-up. Pins are connected to the
  header only when a request carries `PWM_FLAG_ROUTE`, and are put back when the channel is
  stopped or the driver stops.
* `IOCTL_PWM_SET`, `IOCTL_PWM_GET`, `IOCTL_PWM_SAMPLE` are in `public.h`. `IOCTL_PWM_SAMPLE`
  watches the pin's GPIO status register: a bit that toggles shows the waveform reaching the
  pad, so a channel can be checked without wiring anything.
* Pin functions (GPIO12/13 alt 0, GPIO18/19 alt 3) come from the Pi 5 pin table and are not yet
  confirmed with a scope or LED.
