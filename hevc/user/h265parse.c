// SPDX-License-Identifier: GPL-2.0
// Syntax as in ITU-T H.265 section 7.3. The input is untrusted: every count is range checked.
#include <stdlib.h>
#include <string.h>
#include "h265.h"

typedef struct BITS {
    unsigned char *data; /* without emulation prevention bytes */
    size_t size, pos;    /* pos in bits */
    int failed;
} BITS;

static int bits_open(BITS *b, const unsigned char *nal, size_t size, size_t limit)
{
    size_t i, n = 0;
    unsigned int zeros = 0;
    if (size < 3) return -1;
    if (size > limit) size = limit;
    b->data = malloc(size);
    if (!b->data) return -1;
    for (i = 0; i < size; ++i) {
        if (zeros >= 2 && nal[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = nal[i] ? 0 : zeros + 1;
        b->data[n++] = nal[i];
    }
    b->size = n;
    b->pos = 16; /* past the NAL unit header */
    b->failed = 0;
    return 0;
}

static unsigned int u(BITS *b, unsigned int n)
{
    unsigned int v = 0;
    while (n--) {
        if (b->pos >= b->size * 8) {
            b->failed = 1;
            return 0;
        }
        v = (v << 1) | ((b->data[b->pos >> 3] >> (7 - (b->pos & 7))) & 1);
        ++b->pos;
    }
    return v;
}

static void skip(BITS *b, size_t n)
{
    b->pos += n;
    if (b->pos > b->size * 8) b->failed = 1;
}

static unsigned int ue(BITS *b)
{
    unsigned int zeros = 0;
    while (!u(b, 1)) {
        if (++zeros > 31 || b->failed) {
            b->failed = 1;
            return 0;
        }
    }
    return zeros ? (1u << zeros) - 1 + u(b, zeros) : 0;
}

static int se(BITS *b)
{
    unsigned int v = ue(b);
    return (v & 1) ? (int)((v >> 1) + 1) : -(int)(v >> 1);
}

/* ue() and se() with a range: outside it the stream is rejected. */
static unsigned int uec(BITS *b, unsigned int limit)
{
    unsigned int v = ue(b);
    if (v > limit) {
        b->failed = 1;
        return 0;
    }
    return v;
}

static int sec(BITS *b, int low, int high)
{
    int v = se(b);
    if (v < low || v > high) {
        b->failed = 1;
        return 0;
    }
    return v;
}

static unsigned int bits_for(unsigned int count) /* Ceil(Log2(count)) */
{
    unsigned int n = 0;
    while ((1u << n) < count && n < 31) ++n;
    return n;
}

static void profile_tier_level(BITS *b, unsigned int sub_layers_minus1)
{
    unsigned char profile[8], level[8];
    unsigned int i;
    skip(b, 88 + 8);
    for (i = 0; i < sub_layers_minus1; ++i) {
        profile[i] = (unsigned char)u(b, 1);
        level[i] = (unsigned char)u(b, 1);
    }
    if (sub_layers_minus1)
        skip(b, 2 * (8 - sub_layers_minus1));
    for (i = 0; i < sub_layers_minus1; ++i) {
        if (profile[i]) skip(b, 88);
        if (level[i]) skip(b, 8);
    }
}

/* Position (raster) of coefficient i in the up-right diagonal scan of an n by n block. */
static void diagonal_scan(unsigned int n, unsigned char *out)
{
    unsigned int i = 0;
    int x = 0, y = 0;
    while (i < n * n) {
        while (y >= 0) {
            if (x < (int)n && y < (int)n) out[i++] = (unsigned char)(y * n + x);
            --y;
            ++x;
        }
        y = x;
        x = 0;
    }
}

static const unsigned char default_intra[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18,
    17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
    24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31,
    29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115 };
static const unsigned char default_inter[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 17, 17, 17, 17, 18,
    18, 18, 18, 18, 18, 20, 20, 20, 20, 20, 20, 20, 24, 24, 24, 24,
    24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 28, 28, 28, 28, 28,
    28, 33, 33, 33, 33, 33, 41, 41, 41, 41, 54, 54, 54, 71, 71, 91 };

static unsigned char *scaling_list(struct v4l2_ctrl_hevc_scaling_matrix *m, unsigned int size_id, unsigned int matrix)
{
    switch (size_id) {
    case 0: return m->scaling_list_4x4[matrix];
    case 1: return m->scaling_list_8x8[matrix];
    case 2: return m->scaling_list_16x16[matrix];
    default: return m->scaling_list_32x32[matrix / 3];
    }
}

static void set_dc(struct v4l2_ctrl_hevc_scaling_matrix *m, unsigned int size_id, unsigned int matrix, unsigned int v)
{
    if (size_id == 2) m->scaling_list_dc_coef_16x16[matrix] = (unsigned char)v;
    if (size_id == 3) m->scaling_list_dc_coef_32x32[matrix / 3] = (unsigned char)v;
}

static void default_list(struct v4l2_ctrl_hevc_scaling_matrix *m, unsigned int size_id, unsigned int matrix)
{
    unsigned char scan[64], *list = scaling_list(m, size_id, matrix);
    const unsigned char *values = matrix < 3 ? default_intra : default_inter;
    unsigned int i;
    if (!size_id) {
        memset(list, 16, 16);
        return;
    }
    diagonal_scan(8, scan);
    for (i = 0; i < 64; ++i) list[scan[i]] = values[i];
    set_dc(m, size_id, matrix, 16);
}

static void default_matrix(struct v4l2_ctrl_hevc_scaling_matrix *m)
{
    unsigned int size_id, matrix;
    for (size_id = 0; size_id < 4; ++size_id)
        for (matrix = 0; matrix < 6; matrix += size_id == 3 ? 3 : 1)
            default_list(m, size_id, matrix);
}

static void scaling_list_data(BITS *b, struct v4l2_ctrl_hevc_scaling_matrix *m)
{
    unsigned int size_id, matrix, i;
    for (size_id = 0; size_id < 4; ++size_id) {
        const unsigned int step = size_id == 3 ? 3 : 1;
        const unsigned int count = size_id ? 64 : 16;
        unsigned char scan[64];
        diagonal_scan(size_id ? 8 : 4, scan);
        for (matrix = 0; matrix < 6 && !b->failed; matrix += step) {
            unsigned char *list = scaling_list(m, size_id, matrix);
            if (!u(b, 1)) { /* predicted from the default or from an earlier matrix */
                unsigned int delta = uec(b, matrix / step);
                if (!delta) {
                    default_list(m, size_id, matrix);
                } else {
                    unsigned int ref = matrix - delta * step;
                    memcpy(list, scaling_list(m, size_id, ref), count);
                    if (size_id == 2) set_dc(m, size_id, matrix, m->scaling_list_dc_coef_16x16[ref]);
                    if (size_id == 3) set_dc(m, size_id, matrix, m->scaling_list_dc_coef_32x32[ref / 3]);
                }
            } else {
                int next = 8;
                if (size_id > 1) {
                    next = sec(b, -7, 247) + 8;
                    set_dc(m, size_id, matrix, (unsigned int)next);
                }
                for (i = 0; i < count; ++i) {
                    next = (next + sec(b, -128, 127) + 256) % 256;
                    list[scan[i]] = (unsigned char)next;
                }
            }
        }
    }
}

/* index == count: a set coded in a slice header. */
static void short_term_rps(BITS *b, H265_RPS *out, const H265_RPS *sets, unsigned int index, unsigned int count)
{
    unsigned int i, n;
    memset(out, 0, sizeof(*out));
    if (index && u(b, 1)) { /* predicted from an earlier set */
        const unsigned int back = index == count ? uec(b, index - 1) + 1 : 1;
        const H265_RPS *ref = &sets[index - back];
        const int sign = (int)u(b, 1);
        const int delta_rps = (1 - 2 * sign) * (int)(uec(b, 32767) + 1);
        const int refs = (int)(ref->negative + ref->positive);
        unsigned char used[33], use[33];
        int j, d;
        for (j = 0; j <= refs; ++j) {
            used[j] = (unsigned char)u(b, 1);
            use[j] = used[j] ? 1 : (unsigned char)u(b, 1);
        }
        n = 0;
#define ADD(value, flag) do { if (n < H265_MAX_ENTRIES) { out->delta[n] = (value); out->used[n++] = (flag); } \
                              else b->failed = 1; } while (0)
        for (j = (int)ref->positive - 1; j >= 0; --j) {
            d = ref->delta[ref->negative + j] + delta_rps;
            if (d < 0 && use[ref->negative + j]) ADD(d, used[ref->negative + j]);
        }
        if (delta_rps < 0 && use[refs]) ADD(delta_rps, used[refs]);
        for (j = 0; j < (int)ref->negative; ++j) {
            d = ref->delta[j] + delta_rps;
            if (d < 0 && use[j]) ADD(d, used[j]);
        }
        out->negative = n;
        for (j = (int)ref->negative - 1; j >= 0; --j) {
            d = ref->delta[j] + delta_rps;
            if (d > 0 && use[j]) ADD(d, used[j]);
        }
        if (delta_rps > 0 && use[refs]) ADD(delta_rps, used[refs]);
        for (j = 0; j < (int)ref->positive; ++j) {
            d = ref->delta[ref->negative + j] + delta_rps;
            if (d > 0 && use[ref->negative + j]) ADD(d, used[ref->negative + j]);
        }
        out->positive = n - out->negative;
#undef ADD
    } else {
        unsigned int negative = uec(b, H265_MAX_ENTRIES), positive = uec(b, H265_MAX_ENTRIES);
        int d = 0;
        if (negative + positive > H265_MAX_ENTRIES) {
            b->failed = 1;
            return;
        }
        out->negative = negative;
        out->positive = positive;
        for (i = 0; i < negative; ++i) {
            d -= (int)uec(b, 32767) + 1;
            out->delta[i] = d;
            out->used[i] = (unsigned char)u(b, 1);
        }
        d = 0;
        for (i = negative; i < negative + positive; ++i) {
            d += (int)uec(b, 32767) + 1;
            out->delta[i] = d;
            out->used[i] = (unsigned char)u(b, 1);
        }
    }
}

int h265_parse_sps(H265_PARAMETERS *params, const unsigned char *nal, size_t size)
{
    BITS b;
    H265_SPS *s;
    unsigned int sub_layers, id, i, chroma, present, scaling;
    int result = -1;

    if (bits_open(&b, nal, size, 65536)) return -1;
    s = calloc(1, sizeof(*s));
    if (!s) goto out;
    s->c.video_parameter_set_id = (unsigned char)u(&b, 4);
    sub_layers = u(&b, 3);
    skip(&b, 1);
    if (sub_layers > 6) goto out;
    profile_tier_level(&b, sub_layers);
    id = uec(&b, H265_MAX_SPS - 1);
    s->c.seq_parameter_set_id = (unsigned char)id;
    s->c.sps_max_sub_layers_minus1 = (unsigned char)sub_layers;
    chroma = ue(&b);
    if (chroma != 1) goto out; /* 4:2:0 only */
    s->c.chroma_format_idc = 1;
    s->c.pic_width_in_luma_samples = (unsigned short)uec(&b, 8192);
    s->c.pic_height_in_luma_samples = (unsigned short)uec(&b, 8192);
    if (u(&b, 1)) {
        s->crop_left = 2 * uec(&b, 4096);
        s->crop_right = 2 * uec(&b, 4096);
        s->crop_top = 2 * uec(&b, 4096);
        s->crop_bottom = 2 * uec(&b, 4096);
    }
    s->c.bit_depth_luma_minus8 = (unsigned char)uec(&b, 8);
    s->c.bit_depth_chroma_minus8 = (unsigned char)uec(&b, 8);
    /* Main and Main 10: 8 or 10 bits, the same for both. */
    if (s->c.bit_depth_luma_minus8 != s->c.bit_depth_chroma_minus8 ||
        (s->c.bit_depth_luma_minus8 != 0 && s->c.bit_depth_luma_minus8 != 2)) goto out;
    s->c.log2_max_pic_order_cnt_lsb_minus4 = (unsigned char)uec(&b, 12);
    present = u(&b, 1);
    for (i = present ? 0 : sub_layers; i <= sub_layers; ++i) {
        s->max_dec_pic_buffering = uec(&b, 15) + 1;
        s->max_num_reorder = uec(&b, 15);
        s->max_latency_plus1 = ue(&b);
    }
    s->c.sps_max_dec_pic_buffering_minus1 = (unsigned char)(s->max_dec_pic_buffering - 1);
    s->c.sps_max_num_reorder_pics = (unsigned char)s->max_num_reorder;
    s->c.log2_min_luma_coding_block_size_minus3 = (unsigned char)uec(&b, 3);
    s->c.log2_diff_max_min_luma_coding_block_size = (unsigned char)uec(&b, 3);
    s->c.log2_min_luma_transform_block_size_minus2 = (unsigned char)uec(&b, 3);
    s->c.log2_diff_max_min_luma_transform_block_size = (unsigned char)uec(&b, 3);
    s->c.max_transform_hierarchy_depth_inter = (unsigned char)uec(&b, 4);
    s->c.max_transform_hierarchy_depth_intra = (unsigned char)uec(&b, 4);
    scaling = u(&b, 1);
    if (scaling) {
        s->c.flags |= V4L2_HEVC_SPS_FLAG_SCALING_LIST_ENABLED;
        default_matrix(&s->scaling);
        if (u(&b, 1)) scaling_list_data(&b, &s->scaling);
    }
    if (u(&b, 1)) s->c.flags |= V4L2_HEVC_SPS_FLAG_AMP_ENABLED;
    if (u(&b, 1)) s->c.flags |= V4L2_HEVC_SPS_FLAG_SAMPLE_ADAPTIVE_OFFSET;
    if (u(&b, 1)) {
        s->c.flags |= V4L2_HEVC_SPS_FLAG_PCM_ENABLED;
        s->c.pcm_sample_bit_depth_luma_minus1 = (unsigned char)u(&b, 4);
        s->c.pcm_sample_bit_depth_chroma_minus1 = (unsigned char)u(&b, 4);
        s->c.log2_min_pcm_luma_coding_block_size_minus3 = (unsigned char)uec(&b, 2);
        s->c.log2_diff_max_min_pcm_luma_coding_block_size = (unsigned char)uec(&b, 2);
        if (u(&b, 1)) s->c.flags |= V4L2_HEVC_SPS_FLAG_PCM_LOOP_FILTER_DISABLED;
    }
    s->rps_count = uec(&b, 64);
    s->c.num_short_term_ref_pic_sets = (unsigned char)s->rps_count;
    for (i = 0; i < s->rps_count && !b.failed; ++i)
        short_term_rps(&b, &s->rps[i], s->rps, i, s->rps_count);
    if (u(&b, 1)) {
        s->c.flags |= V4L2_HEVC_SPS_FLAG_LONG_TERM_REF_PICS_PRESENT;
        s->lt_count = uec(&b, 32);
        s->c.num_long_term_ref_pics_sps = (unsigned char)s->lt_count;
        for (i = 0; i < s->lt_count && !b.failed; ++i) {
            s->lt_lsb[i] = u(&b, s->c.log2_max_pic_order_cnt_lsb_minus4 + 4u);
            s->lt_used[i] = (unsigned char)u(&b, 1);
        }
    }
    if (u(&b, 1)) s->c.flags |= V4L2_HEVC_SPS_FLAG_SPS_TEMPORAL_MVP_ENABLED;
    if (u(&b, 1)) s->c.flags |= V4L2_HEVC_SPS_FLAG_STRONG_INTRA_SMOOTHING_ENABLED;
    /* The rest (display information and extensions) is not needed. */

    {
        const unsigned int log2_cb = s->c.log2_min_luma_coding_block_size_minus3 + 3;
        const unsigned int log2_ctb = log2_cb + s->c.log2_diff_max_min_luma_coding_block_size;
        const unsigned int w = s->c.pic_width_in_luma_samples, h = s->c.pic_height_in_luma_samples;
        if (b.failed || log2_ctb < 4 || log2_ctb > 6 || !w || !h ||
            (w & ((1u << log2_cb) - 1)) || (h & ((1u << log2_cb) - 1)) ||
            s->crop_left + s->crop_right >= w || s->crop_top + s->crop_bottom >= h)
            goto out;
    }
    s->valid = 1;
    params->sps[id] = *s;
    result = 0;
out:
    free(s);
    free(b.data);
    return result;
}

int h265_parse_pps(H265_PARAMETERS *params, const unsigned char *nal, size_t size)
{
    BITS b;
    H265_PPS *p;
    unsigned int id, i;
    __u64 flags = 0;
    int result = -1;

    if (bits_open(&b, nal, size, 65536)) return -1;
    p = calloc(1, sizeof(*p));
    if (!p) goto out;
#define FLAG(name) do { if (u(&b, 1)) flags |= V4L2_HEVC_PPS_FLAG_##name; } while (0)
    id = uec(&b, H265_MAX_PPS - 1);
    p->sps_id = uec(&b, H265_MAX_SPS - 1);
    p->c.pic_parameter_set_id = (unsigned char)id;
    FLAG(DEPENDENT_SLICE_SEGMENT_ENABLED);
    FLAG(OUTPUT_FLAG_PRESENT);
    p->c.num_extra_slice_header_bits = (unsigned char)u(&b, 3);
    FLAG(SIGN_DATA_HIDING_ENABLED);
    FLAG(CABAC_INIT_PRESENT);
    p->c.num_ref_idx_l0_default_active_minus1 = (unsigned char)uec(&b, 14);
    p->c.num_ref_idx_l1_default_active_minus1 = (unsigned char)uec(&b, 14);
    p->c.init_qp_minus26 = (signed char)sec(&b, -38, 25); /* as low as -38 for 10 bits */
    FLAG(CONSTRAINED_INTRA_PRED);
    FLAG(TRANSFORM_SKIP_ENABLED);
    if (u(&b, 1)) {
        flags |= V4L2_HEVC_PPS_FLAG_CU_QP_DELTA_ENABLED;
        p->c.diff_cu_qp_delta_depth = (unsigned char)uec(&b, 3);
    }
    p->c.pps_cb_qp_offset = (signed char)sec(&b, -12, 12);
    p->c.pps_cr_qp_offset = (signed char)sec(&b, -12, 12);
    FLAG(PPS_SLICE_CHROMA_QP_OFFSETS_PRESENT);
    FLAG(WEIGHTED_PRED);
    FLAG(WEIGHTED_BIPRED);
    FLAG(TRANSQUANT_BYPASS_ENABLED);
    FLAG(TILES_ENABLED);
    FLAG(ENTROPY_CODING_SYNC_ENABLED);
    if (flags & V4L2_HEVC_PPS_FLAG_TILES_ENABLED) {
        p->c.num_tile_columns_minus1 = (unsigned char)uec(&b, 19);
        p->c.num_tile_rows_minus1 = (unsigned char)uec(&b, 21);
        if (u(&b, 1)) {
            flags |= V4L2_HEVC_PPS_FLAG_UNIFORM_SPACING;
        } else {
            for (i = 0; i < p->c.num_tile_columns_minus1; ++i)
                p->c.column_width_minus1[i] = (unsigned char)uec(&b, 255);
            for (i = 0; i < p->c.num_tile_rows_minus1; ++i)
                p->c.row_height_minus1[i] = (unsigned char)uec(&b, 255);
        }
        FLAG(LOOP_FILTER_ACROSS_TILES_ENABLED);
    }
    FLAG(PPS_LOOP_FILTER_ACROSS_SLICES_ENABLED);
    if (u(&b, 1)) {
        flags |= V4L2_HEVC_PPS_FLAG_DEBLOCKING_FILTER_CONTROL_PRESENT;
        FLAG(DEBLOCKING_FILTER_OVERRIDE_ENABLED);
        if (u(&b, 1)) {
            flags |= V4L2_HEVC_PPS_FLAG_PPS_DISABLE_DEBLOCKING_FILTER;
        } else {
            p->c.pps_beta_offset_div2 = (signed char)sec(&b, -6, 6);
            p->c.pps_tc_offset_div2 = (signed char)sec(&b, -6, 6);
        }
    }
    p->has_scaling = (int)u(&b, 1);
    if (p->has_scaling) {
        default_matrix(&p->scaling);
        scaling_list_data(&b, &p->scaling);
    }
    FLAG(LISTS_MODIFICATION_PRESENT);
    p->c.log2_parallel_merge_level_minus2 = (unsigned char)uec(&b, 4);
    FLAG(SLICE_SEGMENT_HEADER_EXTENSION_PRESENT);
    if (u(&b, 1) && u(&b, 1)) goto out; /* range extension: not the Main profile */
#undef FLAG
    if (b.failed) goto out;
    p->c.flags = flags;
    p->valid = 1;
    params->pps[id] = *p;
    result = 0;
out:
    free(p);
    free(b.data);
    return result;
}

static void pred_weight_table(BITS *b, struct v4l2_hevc_pred_weight_table *w, const unsigned int count[2])
{
    unsigned int l, i, j, denom;
    int chroma_denom;
    w->luma_log2_weight_denom = (unsigned char)uec(b, 7);
    w->delta_chroma_log2_weight_denom = (signed char)sec(b, -7, 7);
    chroma_denom = w->luma_log2_weight_denom + w->delta_chroma_log2_weight_denom;
    if (chroma_denom < 0 || chroma_denom > 7) {
        b->failed = 1;
        return;
    }
    denom = (unsigned int)chroma_denom;
    for (l = 0; l < 2; ++l) {
        signed char *luma_weight = l ? w->delta_luma_weight_l1 : w->delta_luma_weight_l0;
        signed char *luma_offset = l ? w->luma_offset_l1 : w->luma_offset_l0;
        signed char (*chroma_weight)[2] = l ? w->delta_chroma_weight_l1 : w->delta_chroma_weight_l0;
        signed char (*chroma_offset)[2] = l ? w->chroma_offset_l1 : w->chroma_offset_l0;
        unsigned char luma[16], chroma[16];
        for (i = 0; i < count[l]; ++i) luma[i] = (unsigned char)u(b, 1);
        for (i = 0; i < count[l]; ++i) chroma[i] = (unsigned char)u(b, 1);
        for (i = 0; i < count[l]; ++i) {
            if (luma[i]) {
                luma_weight[i] = (signed char)sec(b, -128, 127);
                luma_offset[i] = (signed char)sec(b, -128, 127);
            }
            if (!chroma[i]) continue;
            for (j = 0; j < 2; ++j) {
                int weight, offset;
                chroma_weight[i][j] = (signed char)sec(b, -128, 127);
                weight = (1 << denom) + chroma_weight[i][j];
                offset = sec(b, -512, 511) - ((128 * weight) >> denom) + 128;
                chroma_offset[i][j] = (signed char)(offset < -128 ? -128 : offset > 127 ? 127 : offset);
            }
        }
    }
}

int h265_parse_slice(const H265_PARAMETERS *params, const unsigned char *nal, size_t size,
                     const H265_SLICE *previous, H265_SLICE *s)
{
    BITS b;
    const H265_SPS *sps;
    const H265_PPS *pps;
    struct v4l2_ctrl_hevc_slice_params *p = &s->p;
    unsigned int type, first, pps_id, ctb, width, height, address = 0, dependent = 0, i, l;
    int no_output = 0, result = -1;
    __u64 pf;

    /* A slice header is small; entry points are the only part that grows. */
    if (bits_open(&b, nal, size, 16384)) return -1;
    type = (nal[0] >> 1) & 63;
    first = u(&b, 1);
    if (type >= 16 && type <= 23) no_output = (int)u(&b, 1);
    pps_id = uec(&b, H265_MAX_PPS - 1);
    pps = &params->pps[pps_id];
    if (b.failed || !pps->valid || !params->sps[pps->sps_id].valid) goto out;
    sps = &params->sps[pps->sps_id];
    pf = pps->c.flags;
    ctb = 1u << (sps->c.log2_min_luma_coding_block_size_minus3 + 3 + sps->c.log2_diff_max_min_luma_coding_block_size);
    width = (sps->c.pic_width_in_luma_samples + ctb - 1) / ctb;
    height = (sps->c.pic_height_in_luma_samples + ctb - 1) / ctb;
    if (!first) {
        if (pf & V4L2_HEVC_PPS_FLAG_DEPENDENT_SLICE_SEGMENT_ENABLED) dependent = u(&b, 1);
        address = u(&b, bits_for(width * height));
        if (address >= width * height) goto out;
    }

    if (dependent) {
        if (!previous || previous->pps_id != pps_id) goto out;
        *s = *previous;
    } else {
        memset(s, 0, sizeof(*s));
        s->pic_output = 1;
    }
    s->first_in_pic = (int)first;
    s->no_output_of_prior_pics = no_output;
    s->pps_id = pps_id;
    p->nal_unit_type = (unsigned char)type;
    p->nuh_temporal_id_plus1 = nal[1] & 7;
    p->slice_segment_addr = address;

    if (!dependent) {
        const int idr = type == 19 || type == 20;
        unsigned int count[2] = { 0, 0 }, total = 0;
        int sao_luma = 0, sao_chroma = 0, tmvp = 0, disabled, across;

        skip(&b, pps->c.num_extra_slice_header_bits);
        p->slice_type = (unsigned char)uec(&b, 2);
        if (pf & V4L2_HEVC_PPS_FLAG_OUTPUT_FLAG_PRESENT) s->pic_output = (int)u(&b, 1);
        if (!idr) {
            s->poc_lsb = u(&b, sps->c.log2_max_pic_order_cnt_lsb_minus4 + 4u);
            if (!u(&b, 1)) {
                if (params->dxva) {
                    skip(&b, params->dxva_rps_bits);
                    s->rps = params->dxva_rps;
                } else {
                    short_term_rps(&b, &s->rps, sps->rps, sps->rps_count, sps->rps_count);
                }
            } else {
                unsigned int index = sps->rps_count > 1 ? u(&b, bits_for(sps->rps_count)) : 0;
                if (params->dxva) {
                    s->rps = params->dxva_rps;
                } else {
                    if (index >= sps->rps_count) goto out;
                    s->rps = sps->rps[index];
                }
            }
            if (sps->c.flags & V4L2_HEVC_SPS_FLAG_LONG_TERM_REF_PICS_PRESENT) {
                const unsigned int from_sps = sps->lt_count ? uec(&b, sps->lt_count) : 0;
                const unsigned int own = uec(&b, 16);
                unsigned int cycle = 0;
                if (from_sps + own > 16) goto out;
                s->lt_count = from_sps + own;
                for (i = 0; i < s->lt_count && !b.failed; ++i) {
                    if (i < from_sps) {
                        const unsigned int index = sps->lt_count > 1 ? u(&b, bits_for(sps->lt_count)) : 0;
                        if (index >= sps->lt_count) goto out;
                        s->lt_lsb[i] = sps->lt_lsb[index];
                        s->lt_used[i] = sps->lt_used[index];
                    } else {
                        s->lt_lsb[i] = u(&b, sps->c.log2_max_pic_order_cnt_lsb_minus4 + 4u);
                        s->lt_used[i] = (unsigned char)u(&b, 1);
                    }
                    if (i == 0 || i == from_sps) cycle = 0; /* counted up within each group */
                    s->lt_msb_present[i] = (unsigned char)u(&b, 1);
                    if (s->lt_msb_present[i]) cycle += uec(&b, 65535);
                    s->lt_msb_cycle[i] = cycle;
                }
            }
            if (sps->c.flags & V4L2_HEVC_SPS_FLAG_SPS_TEMPORAL_MVP_ENABLED) tmvp = (int)u(&b, 1);
        }
        if (sps->c.flags & V4L2_HEVC_SPS_FLAG_SAMPLE_ADAPTIVE_OFFSET) {
            sao_luma = (int)u(&b, 1);
            sao_chroma = (int)u(&b, 1);
        }
        for (i = 0; i < s->rps.negative + s->rps.positive; ++i) total += s->rps.used[i];
        for (i = 0; i < s->lt_count; ++i) total += s->lt_used[i];
        if (params->dxva) total = params->dxva_total_curr;
        p->flags = V4L2_HEVC_SLICE_PARAMS_FLAG_COLLOCATED_FROM_L0;
        if (p->slice_type != V4L2_HEVC_SLICE_TYPE_I) {
            const int is_b = p->slice_type == V4L2_HEVC_SLICE_TYPE_B;
            if (!total) goto out;
            count[0] = pps->c.num_ref_idx_l0_default_active_minus1 + 1u;
            if (is_b) count[1] = pps->c.num_ref_idx_l1_default_active_minus1 + 1u;
            if (u(&b, 1)) {
                count[0] = uec(&b, 14) + 1;
                if (is_b) count[1] = uec(&b, 14) + 1;
            }
            if ((pf & V4L2_HEVC_PPS_FLAG_LISTS_MODIFICATION_PRESENT) && total > 1) {
                for (l = 0; l < (is_b ? 2u : 1u); ++l) {
                    s->modification[l] = (int)u(&b, 1);
                    if (!s->modification[l]) continue;
                    for (i = 0; i < count[l]; ++i) {
                        s->list_entry[l][i] = (unsigned char)u(&b, bits_for(total));
                        if (s->list_entry[l][i] >= total) goto out;
                    }
                }
            }
            if (is_b && u(&b, 1)) p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_MVD_L1_ZERO;
            if ((pf & V4L2_HEVC_PPS_FLAG_CABAC_INIT_PRESENT) && u(&b, 1))
                p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_CABAC_INIT;
            if (tmvp) {
                unsigned int from_l0 = 1;
                if (is_b) from_l0 = u(&b, 1);
                if (!from_l0) p->flags &= ~(__u64)V4L2_HEVC_SLICE_PARAMS_FLAG_COLLOCATED_FROM_L0;
                if (count[from_l0 ? 0 : 1] > 1)
                    p->collocated_ref_idx = (unsigned char)uec(&b, count[from_l0 ? 0 : 1] - 1);
            }
            if (((pf & V4L2_HEVC_PPS_FLAG_WEIGHTED_PRED) && !is_b) ||
                ((pf & V4L2_HEVC_PPS_FLAG_WEIGHTED_BIPRED) && is_b))
                pred_weight_table(&b, &p->pred_weight_table, count);
            p->five_minus_max_num_merge_cand = (unsigned char)uec(&b, 4);
            p->num_ref_idx_l0_active_minus1 = (unsigned char)(count[0] - 1);
            if (is_b) p->num_ref_idx_l1_active_minus1 = (unsigned char)(count[1] - 1);
        }
        p->slice_qp_delta = (signed char)sec(&b, -64, 64);
        if (pf & V4L2_HEVC_PPS_FLAG_PPS_SLICE_CHROMA_QP_OFFSETS_PRESENT) {
            p->slice_cb_qp_offset = (signed char)sec(&b, -12, 12);
            p->slice_cr_qp_offset = (signed char)sec(&b, -12, 12);
        }
        disabled = !!(pf & V4L2_HEVC_PPS_FLAG_PPS_DISABLE_DEBLOCKING_FILTER);
        p->slice_beta_offset_div2 = pps->c.pps_beta_offset_div2;
        p->slice_tc_offset_div2 = pps->c.pps_tc_offset_div2;
        if ((pf & V4L2_HEVC_PPS_FLAG_DEBLOCKING_FILTER_OVERRIDE_ENABLED) && u(&b, 1)) {
            disabled = (int)u(&b, 1);
            if (!disabled) {
                p->slice_beta_offset_div2 = (signed char)sec(&b, -6, 6);
                p->slice_tc_offset_div2 = (signed char)sec(&b, -6, 6);
            }
        }
        across = !!(pf & V4L2_HEVC_PPS_FLAG_PPS_LOOP_FILTER_ACROSS_SLICES_ENABLED);
        if (across && (sao_luma || sao_chroma || !disabled)) across = (int)u(&b, 1);
        if (sao_luma) p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_SAO_LUMA;
        if (sao_chroma) p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_SAO_CHROMA;
        if (tmvp) p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_TEMPORAL_MVP_ENABLED;
        if (disabled) p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_DEBLOCKING_FILTER_DISABLED;
        if (across) p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_LOOP_FILTER_ACROSS_SLICES_ENABLED;
    } else {
        p->flags |= V4L2_HEVC_SLICE_PARAMS_FLAG_DEPENDENT_SLICE_SEGMENT;
    }

    if (pf & (V4L2_HEVC_PPS_FLAG_TILES_ENABLED | V4L2_HEVC_PPS_FLAG_ENTROPY_CODING_SYNC_ENABLED)) {
        unsigned int entries = uec(&b, 4096);
        if (entries) {
            unsigned int length = uec(&b, 31) + 1;
            skip(&b, (size_t)entries * length); /* the hardware finds the rows itself */
        }
    }
    if (pf & V4L2_HEVC_PPS_FLAG_SLICE_SEGMENT_HEADER_EXTENSION_PRESENT)
        skip(&b, 8 * (size_t)uec(&b, 256));
    skip(&b, 1); /* byte_alignment() */
    b.pos = (b.pos + 7) & ~(size_t)7;
    if (b.failed || b.pos / 8 > b.size) goto out;

    /* Turn the offset back into one that counts the emulation prevention bytes. */
    {
        size_t wanted = b.pos / 8, seen = 0, k;
        unsigned int zeros = 0;
        for (k = 0; k < size; ++k) {
            if (zeros >= 2 && nal[k] == 3) {
                zeros = 0;
                continue;
            }
            if (seen == wanted) break;
            ++seen;
            zeros = nal[k] ? 0 : zeros + 1;
        }
        if (k >= size) goto out;
        s->header_bytes = k;
    }
    result = 0;
out:
    free(b.data);
    return result;
}
