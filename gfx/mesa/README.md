# Mesa for the Pi 5 GPU on Windows (experimental)

Runs Mesa's open-source V3D driver natively on Windows 11 ARM64 as a Direct3D
10.1 driver. Programs keep the normal driver unless started with `PI5_MESA=1`.

## What works, on one Pi 5 (8 GB, C1), 27 December 2026

- Direct3D 10 off-screen drawing, checked pixel by pixel.
- WebGL 2 in Edge 159, in its own window with page drawing on the processor.
  One test page at 1024x1024, average time per frame:

  | | Processor (SwiftShader) | Mesa on the GPU |
  | --- | --- | --- |
  | Simple shader | 4.88 ms | 1.18 ms |
  | Heavy shader | 43.8 ms | 11.1 ms |

## What does not

- Sharing pictures with Windows, so no windows drawn by Mesa, no GPU page drawing
  in Edge, and no Mesa for the desktop.
- Multisampling, Direct3D 11 feature levels (the GPU has no tessellation), Vulkan.

## Risks

While it is installed, any program on the PC can send **unchecked** commands to the
GPU. A bad command list can stall it. The driver then resets the GPU, but that has
not been tested with a real stall. Do not sign in to anything in a browser that
uses Mesa.

## Install

1. Get the drivers from the **Build Pi 5 graphics driver for C1** workflow, trust
   its certificate, turn on test signing, and install `pi5-v3d` and `pi5-graphics`.
   The rest of damian5466's drivers must already be installed.
2. Download the `pi5-d3d10` artifact of **Build Mesa Direct3D 10 for Pi 5**.
3. As administrator, in that folder:
   `powershell -ExecutionPolicy Bypass -File .\Install-Mesa.ps1`, then restart.
4. Run `Edge-Mesa.cmd`, or start any Direct3D 10 program with `PI5_MESA=1` set.

`Install-Mesa.ps1 -Remove` undoes it. A graphics driver update also does.

## How it fits together

- `mesa-windows-v3d.patch`: changes to Mesa 26.1.0 (arehnman/virtio-win-mesa,
  commit 76c095b), built for Windows with `zig cc` by `build-d3d10.sh`.
- `pi5_drm.c`: carries Mesa's kernel calls to the driver through `D3DKMTEscape`.
  Off unless the Pi5Graphics service key has `MesaEscape=1`.
- `v3d_d3d10.c`: connects Mesa's Direct3D layer to its V3D driver.
- `umd_switch.c`: the small `Pi5D3D.dll` that picks a driver for each program.
- `pi5_tri.c`, `pi5_d3d.cpp`: tests that draw a triangle and check the pixels.
- `../pi5-graphics-start.patch`: the kernel side, for damian5466's drivers.

`PI5_MESA_DUMP=1` records GPU jobs to files, and `PI5_MESA_DRY=1` skips running them.
