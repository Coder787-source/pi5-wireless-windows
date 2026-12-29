/* SPDX-License-Identifier: GPL-2.0 */
/* Parameters of one picture in, decoder commands out. */
#pragma once
#include <stddef.h>
#include <linux/v4l2-controls.h>

typedef struct CMDGEN CMDGEN;

typedef struct CMDGEN_FRAME {
    const struct v4l2_ctrl_hevc_sps *sps;
    const struct v4l2_ctrl_hevc_pps *pps;
    const struct v4l2_ctrl_hevc_scaling_matrix *scaling; /* used when the SPS enables lists */
    const struct v4l2_ctrl_hevc_decode_params *dec;
    const struct v4l2_ctrl_hevc_slice_params *slices;
    unsigned int slice_count, bitstream_bytes;
} CMDGEN_FRAME;

typedef struct CMDGEN_RESULT {
    const unsigned long long *commands;
    unsigned int command_count, config2, height_in_ctbs;
    unsigned int collocated; /* index into dec->dpb, or ~0 */
    int write_mv;
} CMDGEN_RESULT;

CMDGEN *cmdgen_new(void);
void cmdgen_free(CMDGEN *g);
/* 0 on success. The commands stay valid until the next call. */
int cmdgen_frame(CMDGEN *g, const CMDGEN_FRAME *frame, CMDGEN_RESULT *result);
