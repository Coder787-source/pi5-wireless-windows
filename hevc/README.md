# Pi 5 HEVC decoder for Windows (work in progress)

A port of Linux's `drivers/media/platform/raspberrypi/hevc_dec` (GPL-2.0). Not yet usable by
video players: there is no Media Foundation or DirectX video support, only a test tool.

- `pi5hevc.c`, `decode.c`: the driver. Administrators and the system can hand it frames; it
  chooses every address the hardware sees.
- `gen/`: builds the decoder's command list for a clip using the Linux driver's own functions.
  `python3 gen/gen.py <linux tree> clip.hevc clip.job` (8-bit Main profile).
- `test/`: clips made with ffmpeg's test sources, already converted.
- `tool/pi5hevctest.c`: decodes a `.job` file on the Pi and checks every picture against a
  software decoder's.

## Tested

Raspberry Pi 5 (BCM2712 C1), Windows 11 ARM64: every frame identical to software decode for
one 720p intra frame, 60 frames of 720p and 30 frames of 1080p (I, P and B frames). The
hardware needed about 1.1 ms per 720p frame and 2.1 ms per 1080p frame.
