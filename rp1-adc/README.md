# RP1 ADC (experimental, NOT SAFE YET)

First build froze a Raspberry Pi 5 right after the driver touched the ADC block
on start. The block's clock (clk_adc) is probably gated, and nothing in this
tree enables it. Do not install this build. The next version must turn the clock
on first (register offsets to be taken from the Linux RP1 clock driver) and must
not touch the block at start-up.
