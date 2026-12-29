/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PI5_I2S_PUBLIC_H
#define PI5_I2S_PUBLIC_H
#include <stdint.h>
/* Include Windows.h/winioctl.h or ntddk.h first. */
static const GUID GUID_DEVINTERFACE_PI5_I2S =
    {0x6b1e4c92,0x27d0,0x4a35,{0x9c,0x48,0xe1,0x73,0x0f,0xa5,0x2b,0x64}};
#define IOCTL_I2S_QUERY CTL_CODE(FILE_DEVICE_UNKNOWN,0x800,METHOD_BUFFERED,FILE_READ_ACCESS)
#define IOCTL_I2S_REG   CTL_CODE(FILE_DEVICE_UNKNOWN,0x801,METHOD_BUFFERED,FILE_WRITE_ACCESS)
#define I2S_ABI_VERSION 1u

/* DesignWare I2S registers worth knowing (offsets into the 4 KiB block). */
#define I2S_REG_IER 0x000u
#define I2S_REG_IRER 0x004u
#define I2S_REG_ITER 0x008u
#define I2S_REG_CER 0x00cu
#define I2S_REG_CCR 0x010u
#define I2S_REG_COMP_PARAM_2 0x1f0u
#define I2S_REG_COMP_PARAM_1 0x1f4u
#define I2S_REG_COMP_VERSION 0x1f8u
#define I2S_REG_COMP_TYPE 0x1fcu

typedef struct I2S_INFO {
    uint32_t size, version;
    uint32_t instance;        /* 0, 1 or 2 (I2S0..I2S2) */
    uint32_t clock_ctrl;      /* CLK_I2S_CTRL */
    uint32_t clock_div;       /* CLK_I2S_DIV_INT */
    uint32_t comp_type;       /* read only when the clock is on */
    uint32_t comp_version;
    uint32_t comp_param1, comp_param2;
    uint32_t status;          /* 0 ok, else NTSTATUS */
} I2S_INFO;

/* Raw 32-bit register access inside this instance's block. Offset must be 4-byte
 * aligned and below 0x200. Refused while the I2S clock is off. Administrators and SYSTEM only. */
typedef struct I2S_REG {
    uint32_t size, version;
    uint32_t offset;          /* in */
    uint32_t write;           /* in: 0 = read, 1 = write */
    uint32_t value;           /* in (write) / out (read) */
    uint32_t status;          /* out: 0 ok, else NTSTATUS */
} I2S_REG;
#endif
