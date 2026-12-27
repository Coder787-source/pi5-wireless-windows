# Mesa V3D on Windows (experimental)

Mesa 26.1.0 (arehnman/virtio-win-mesa, commit 76c095b) plus `mesa-windows-v3d.patch`,
cross-compiled for Windows ARM64 with `zig cc` (`cross.ini`, shims in `winshim/`,
zlib 1.3.1). `pi5_drm.c` carries Mesa's kernel calls to the driver through
`D3DKMTEscape`; `pi5_tri.c` draws one triangle and checks the pixels.
The kernel side is off unless the Pi5Graphics service key has `MesaEscape=1`.
It does not validate command lists: development use only.
