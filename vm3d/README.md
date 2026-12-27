# 3D driver for Windows 11 ARM64 in a VM on the Pi 5

Built from source only. Nothing prebuilt is taken from any third party package.

Sources (pinned): arehnman/yttrium-virtio-gpu e9917ae, arehnman/virtio-win-mesa 76c095b,
LINBIT/generate-cat-file 65ebf4d, microsoft/DirectX-Headers v1.619.1.

Patches and build scripts are adapted from reeledMarek/win11-arm64-viogpu3d (0181609,
BSD-3-Clause, see LICENSE.reference), reviewed 2026-12-27. Changes from that project:
no prebuilt binaries, no replacement of the Windows Vulkan loader, no unpinned downloads,
a fresh signing key per build.
