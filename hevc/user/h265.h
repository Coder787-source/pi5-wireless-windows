/* SPDX-License-Identifier: GPL-2.0 */
/* H.265 header parsing (8-bit 4:2:0 Main profile) into the Linux decoder's structures. */
#pragma once
#include <stddef.h>
#include <linux/v4l2-controls.h>

#define H265_MAX_SPS 16
#define H265_MAX_PPS 64
#define H265_MAX_ENTRIES 16

typedef struct H265_RPS {
    unsigned int negative, positive;
    int delta[32];          /* negative ones first, nearest first */
    unsigned char used[32];
} H265_RPS;

typedef struct H265_SPS {
    int valid;
    struct v4l2_ctrl_hevc_sps c;
    unsigned int crop_left, crop_right, crop_top, crop_bottom; /* in pixels */
    unsigned int max_num_reorder, max_latency_plus1, max_dec_pic_buffering;
    unsigned int rps_count;
    H265_RPS rps[64];
    unsigned int lt_count; /* long-term candidates listed in the SPS */
    unsigned int lt_lsb[32];
    unsigned char lt_used[32];
    struct v4l2_ctrl_hevc_scaling_matrix scaling;
} H265_SPS;

typedef struct H265_PPS {
    int valid;
    unsigned int sps_id;
    int has_scaling;
    struct v4l2_ctrl_hevc_pps c;
    struct v4l2_ctrl_hevc_scaling_matrix scaling;
} H265_PPS;

typedef struct H265_SLICE {
    struct v4l2_ctrl_hevc_slice_params p; /* without offsets, sizes and reference indices */
    int first_in_pic, no_output_of_prior_pics, pic_output;
    unsigned int pps_id, poc_lsb;
    H265_RPS rps;
    /* Long-term references: low bits of each one's order count, and if given, which wrap. */
    unsigned int lt_count;
    unsigned int lt_lsb[16], lt_msb_cycle[16];
    unsigned char lt_used[16], lt_msb_present[16];
    int modification[2];
    unsigned char list_entry[2][32];
    size_t header_bytes; /* offset of the slice data in the NAL unit */
} H265_SLICE;

typedef struct H265_PARAMETERS {
    H265_SPS sps[H265_MAX_SPS];
    H265_PPS pps[H265_MAX_PPS];
    /* DXVA hands over the reference picture set of the picture, not the SPS lists it came from.
     * With dxva set, a slice header's set is skipped (dxva_rps_bits long if coded in the slice)
     * and these are used in its place. */
    int dxva;
    H265_RPS dxva_rps;
    unsigned int dxva_rps_bits, dxva_total_curr;
} H265_PARAMETERS;

/* nal points at the two byte NAL unit header. 0 on success, -1 if broken or unsupported. */
int h265_parse_sps(H265_PARAMETERS *params, const unsigned char *nal, size_t size);
int h265_parse_pps(H265_PARAMETERS *params, const unsigned char *nal, size_t size);
/* previous: the header of the last independent slice, for dependent slice segments. */
int h265_parse_slice(const H265_PARAMETERS *params, const unsigned char *nal, size_t size,
                     const H265_SLICE *previous, H265_SLICE *slice);
