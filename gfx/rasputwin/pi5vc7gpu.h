/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* vc7km hands its GPU interrupt handler to the driver that owns the GPU device. */
#pragma once
#define PI5_GPU_NAME L"\\Device\\Pi5Vc7Gpu"
#define PI5_GPU_VERSION 1u
/* Kernel only. A null handler, or closing the handle, disconnects. */
#define IOCTL_PI5_GPU_CONNECT CTL_CODE(0x8271UL, 0x900, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef BOOLEAN (*PI5_GPU_HANDLER)(PVOID context); /* At device IRQL. */
typedef struct { ULONG Version, Reserved; PI5_GPU_HANDLER Handler; PVOID Context; } PI5_GPU_CONNECT;
