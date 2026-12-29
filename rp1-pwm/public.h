/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PI5_PWM_PUBLIC_H
#define PI5_PWM_PUBLIC_H
#include <stdint.h>
/* Include Windows.h/winioctl.h or ntddk.h first. */
static const GUID GUID_DEVINTERFACE_PI5_PWM =
    {0x3f9d2a47,0x81c5,0x4e6b,{0xb2,0x07,0x5a,0x1c,0x94,0xd3,0x6e,0x18}};
#define IOCTL_PWM_SET    CTL_CODE(FILE_DEVICE_UNKNOWN,0x800,METHOD_BUFFERED,FILE_WRITE_ACCESS)
#define IOCTL_PWM_GET    CTL_CODE(FILE_DEVICE_UNKNOWN,0x801,METHOD_BUFFERED,FILE_READ_ACCESS)
#define IOCTL_PWM_SAMPLE CTL_CODE(FILE_DEVICE_UNKNOWN,0x802,METHOD_BUFFERED,FILE_READ_ACCESS)
#define PWM_ABI_VERSION 1u
#define PWM_CHANNELS 4u

#define PWM_FLAG_ENABLE 0x1u  /* run the channel (otherwise stop it) */
#define PWM_FLAG_INVERT 0x2u  /* inverted polarity */
#define PWM_FLAG_ROUTE  0x4u  /* also connect the channel to its 40-pin header pin */

/* Header pins: channel 0 = GPIO12, 1 = GPIO13, 2 = GPIO18, 3 = GPIO19. */
typedef struct PWM_SET {
    uint32_t size, version;
    uint32_t channel;        /* in: 0-3 */
    uint32_t flags;          /* in: PWM_FLAG_* */
    uint32_t period_ns;      /* in: 40 ns .. about 335 ms (50 MHz counter) */
    uint32_t duty_ns;        /* in: high time, clamped to the period */
    uint32_t range;          /* out: counter range written */
    uint32_t duty;           /* out: duty count written */
    uint32_t chan_ctrl;      /* out: channel control read back */
    uint32_t global_ctrl;    /* out: global control read back */
    uint32_t pin_ctrl;       /* out: header pin's GPIO control register read back */
    uint32_t status;         /* out: 0 ok, else NTSTATUS */
} PWM_SET;

typedef struct PWM_STATE {
    uint32_t size, version;
    uint32_t clock_ctrl;     /* CLK_PWM0_CTRL */
    uint32_t global_ctrl;
    uint32_t chan_ctrl[4], range[4], duty[4];
    uint32_t pin_ctrl[4];    /* GPIO control register of each header pin */
    uint32_t pin_status[4];  /* GPIO status register of each header pin */
    uint32_t status;
} PWM_STATE;

/* Reads a header pin's GPIO status register in a tight loop. Bits that change
 * between reads while the channel runs show the waveform reaching the pad. */
typedef struct PWM_SAMPLE {
    uint32_t size, version;
    uint32_t channel;        /* in */
    uint32_t samples;        /* in: 16 .. 20000 */
    uint32_t status_or;      /* out: OR of all reads */
    uint32_t status_and;     /* out: AND of all reads */
    uint32_t toggled;        /* out: bits that changed between consecutive reads */
    uint32_t transitions;    /* out: number of changes seen in the toggling bit that changed most */
    uint32_t status;
} PWM_SAMPLE;
#endif
