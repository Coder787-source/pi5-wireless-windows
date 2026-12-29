/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PI5_ADC_PUBLIC_H
#define PI5_ADC_PUBLIC_H
#include <stdint.h>
/* Include Windows.h/winioctl.h or ntddk.h first. */
static const GUID GUID_DEVINTERFACE_PI5_ADC =
    {0x6b0c8e12,0x4a57,0x4d0b,{0x9a,0x3f,0x2c,0x51,0xd7,0x08,0xe6,0x31}};
#define IOCTL_ADC_READ CTL_CODE(FILE_DEVICE_UNKNOWN,0x800,METHOD_BUFFERED,FILE_READ_ACCESS)
#define ADC_ABI_VERSION 1u
#define ADC_CHANNEL_TEMPERATURE 4u
typedef struct ADC_READ {
    uint32_t size, version;
    uint32_t channel;        /* in: 0-3 external inputs, 4 = on-die temperature */
    uint32_t raw;            /* out: 12-bit result */
    uint32_t millivolts;     /* out: raw scaled against a 3.3 V reference */
    int32_t  temperature_millicelsius; /* out: channel 4 only, else INT32_MIN */
    uint32_t cs;             /* out: control/status register after conversion */
    uint32_t status;         /* out: 0 ok */
} ADC_READ;
#endif
