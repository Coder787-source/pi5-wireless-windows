/* SPDX-License-Identifier: GPL-2.0 */
/* Decodes pictures described the way DXVA hands them over: parsed parameters, short slice
 * control and the slice NAL units, with the app keeping the reference picture sets. */
#pragma once
#include <stddef.h>
#include <windows.h>
#include <dxva.h>
#include "h265dec.h"
#include "../pi5hevc_ioctl.h"

typedef struct DXVADEC DXVADEC;

typedef struct DXVADEC_IO {
    int (*format)(void *context, const H265_FORMAT *format);              /* new or changed session */
    int (*decode)(void *context, const void *job, size_t bytes);          /* PI5HEVC_DECODE_IN + commands + bitstream */
    int (*read)(void *context, const PI5HEVC_NV12_IN *in, void *out, size_t bytes);
} DXVADEC_IO;

DXVADEC *dxvadec_new(const DXVADEC_IO *io, void *context);
void dxvadec_free(DXVADEC *d);
/* A new stream or seek: forget every reference. */
void dxvadec_reset(DXVADEC *d);

/* Decodes one picture. qmatrix may be NULL. The picture comes back in out: coded_width by
 * coded_height, luma then chroma, row_bytes apart (NV12, or P010 for 10 bits); out_bytes is its
 * size. Returns 0 on success. */
int dxvadec_frame(DXVADEC *d, const DXVA_PicParams_HEVC *pic, const DXVA_Qmatrix_HEVC *qmatrix,
                  const DXVA_Slice_HEVC_Short *slices, unsigned int slice_count,
                  const unsigned char *bitstream, size_t bitstream_bytes,
                  void *out, size_t out_bytes, unsigned int *coded_width, unsigned int *coded_height);
