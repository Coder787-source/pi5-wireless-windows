// SPDX-License-Identifier: GPL-2.0
// Reference lists and decoder jobs for pictures that arrive as DXVA structures. The logic follows
// h265dec.c (ITU-T H.265 8.3), but the reference picture set comes from the app.
#include <stdlib.h>
#include <string.h>
#include "cmdgen.h"
#include "h265.h"
#include "dxvadec.h"

#define MAX_SLICES 600
void (*dxvadec_trace)(const char *text);
#define TRACE(t) do { if (dxvadec_trace) dxvadec_trace(t); } while (0)
#define NO_SLOT 0xFFFFFFFFu

struct DXVADEC {
    DXVADEC_IO io;
    void *context;
    CMDGEN *commands;
    H265_PARAMETERS *parameters;
    H265_FORMAT format;
    int have_format;

    unsigned int surface_slot[128];            /* where each of the app's pictures lives, or NO_SLOT */

    H265_SLICE *slice;
    struct v4l2_ctrl_hevc_slice_params *params;
    size_t *offset, *length;
    unsigned char *bits;
    size_t bits_capacity;
    unsigned char *job;
    size_t job_capacity;
    unsigned char *picture;
    size_t picture_capacity;
};

DXVADEC *dxvadec_new(const DXVADEC_IO *io, void *context)
{
    DXVADEC *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->io = *io;
    d->context = context;
    d->commands = cmdgen_new();
    d->parameters = calloc(1, sizeof(*d->parameters));
    d->slice = calloc(MAX_SLICES, sizeof(*d->slice));
    d->params = calloc(MAX_SLICES, sizeof(*d->params));
    d->offset = calloc(MAX_SLICES, sizeof(*d->offset));
    d->length = calloc(MAX_SLICES, sizeof(*d->length));
    if (!d->commands || !d->parameters || !d->slice || !d->params || !d->offset || !d->length) {
        dxvadec_free(d);
        return NULL;
    }
    dxvadec_reset(d);
    return d;
}

void dxvadec_free(DXVADEC *d)
{
    if (!d) return;
    if (d->commands) cmdgen_free(d->commands);
    free(d->parameters);
    free(d->slice);
    free(d->params);
    free(d->offset);
    free(d->length);
    free(d->bits);
    free(d->job);
    free(d->picture);
    free(d);
}

void dxvadec_reset(DXVADEC *d)
{
    unsigned int i;
    for (i = 0; i < 128; ++i) d->surface_slot[i] = NO_SLOT;
}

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

/* The app's lists are in coded (diagonal scan) order; the decoder wants raster order. */
static void scaling_from_dxva(struct v4l2_ctrl_hevc_scaling_matrix *m, const DXVA_Qmatrix_HEVC *q)
{
    unsigned char scan4[16], scan8[64];
    unsigned int i, k;
    diagonal_scan(4, scan4);
    diagonal_scan(8, scan8);
    for (k = 0; k < 6; ++k)
        for (i = 0; i < 16; ++i) m->scaling_list_4x4[k][scan4[i]] = q->ucScalingLists0[k][i];
    for (k = 0; k < 6; ++k)
        for (i = 0; i < 64; ++i) {
            m->scaling_list_8x8[k][scan8[i]] = q->ucScalingLists1[k][i];
            m->scaling_list_16x16[k][scan8[i]] = q->ucScalingLists2[k][i];
        }
    for (k = 0; k < 2; ++k)
        for (i = 0; i < 64; ++i) m->scaling_list_32x32[k][scan8[i]] = q->ucScalingLists3[k][i];
    for (k = 0; k < 6; ++k) m->scaling_list_dc_coef_16x16[k] = q->ucScalingListDCCoefSizeID2[k];
    for (k = 0; k < 2; ++k) m->scaling_list_dc_coef_32x32[k] = q->ucScalingListDCCoefSizeID3[k];
}

static void parameters_from_dxva(H265_PARAMETERS *p, const DXVA_PicParams_HEVC *d, const DXVA_Qmatrix_HEVC *q)
{
    H265_SPS *s = &p->sps[0];
    H265_PPS *pps = &p->pps[0];
    struct v4l2_ctrl_hevc_sps *c = &s->c;
    struct v4l2_ctrl_hevc_pps *r = &pps->c;
    const unsigned int min_cb = 1u << (d->log2_min_luma_coding_block_size_minus3 + 3);
    unsigned int i;
    unsigned long long f = 0, g = 0;

    memset(p, 0, sizeof(*p));
    c->pic_width_in_luma_samples = (unsigned short)(d->PicWidthInMinCbsY * min_cb);
    c->pic_height_in_luma_samples = (unsigned short)(d->PicHeightInMinCbsY * min_cb);
    c->chroma_format_idc = 1;
    c->bit_depth_luma_minus8 = (unsigned char)d->bit_depth_luma_minus8;
    c->bit_depth_chroma_minus8 = (unsigned char)d->bit_depth_chroma_minus8;
    c->log2_max_pic_order_cnt_lsb_minus4 = (unsigned char)d->log2_max_pic_order_cnt_lsb_minus4;
    c->sps_max_dec_pic_buffering_minus1 = d->sps_max_dec_pic_buffering_minus1;
    c->log2_min_luma_coding_block_size_minus3 = d->log2_min_luma_coding_block_size_minus3;
    c->log2_diff_max_min_luma_coding_block_size = d->log2_diff_max_min_luma_coding_block_size;
    c->log2_min_luma_transform_block_size_minus2 = d->log2_min_transform_block_size_minus2;
    c->log2_diff_max_min_luma_transform_block_size = d->log2_diff_max_min_transform_block_size;
    c->max_transform_hierarchy_depth_inter = d->max_transform_hierarchy_depth_inter;
    c->max_transform_hierarchy_depth_intra = d->max_transform_hierarchy_depth_intra;
    c->pcm_sample_bit_depth_luma_minus1 = (unsigned char)d->pcm_sample_bit_depth_luma_minus1;
    c->pcm_sample_bit_depth_chroma_minus1 = (unsigned char)d->pcm_sample_bit_depth_chroma_minus1;
    c->log2_min_pcm_luma_coding_block_size_minus3 = (unsigned char)d->log2_min_pcm_luma_coding_block_size_minus3;
    c->log2_diff_max_min_pcm_luma_coding_block_size = (unsigned char)d->log2_diff_max_min_pcm_luma_coding_block_size;
    c->num_short_term_ref_pic_sets = d->num_short_term_ref_pic_sets;
    c->num_long_term_ref_pics_sps = d->num_long_term_ref_pics_sps;
    if (d->scaling_list_enabled_flag) f |= V4L2_HEVC_SPS_FLAG_SCALING_LIST_ENABLED;
    if (d->amp_enabled_flag) f |= V4L2_HEVC_SPS_FLAG_AMP_ENABLED;
    if (d->sample_adaptive_offset_enabled_flag) f |= V4L2_HEVC_SPS_FLAG_SAMPLE_ADAPTIVE_OFFSET;
    if (d->pcm_enabled_flag) f |= V4L2_HEVC_SPS_FLAG_PCM_ENABLED;
    if (d->pcm_loop_filter_disabled_flag) f |= V4L2_HEVC_SPS_FLAG_PCM_LOOP_FILTER_DISABLED;
    if (d->long_term_ref_pics_present_flag) f |= V4L2_HEVC_SPS_FLAG_LONG_TERM_REF_PICS_PRESENT;
    if (d->sps_temporal_mvp_enabled_flag) f |= V4L2_HEVC_SPS_FLAG_SPS_TEMPORAL_MVP_ENABLED;
    if (d->strong_intra_smoothing_enabled_flag) f |= V4L2_HEVC_SPS_FLAG_STRONG_INTRA_SMOOTHING_ENABLED;
    c->flags = f;
    s->rps_count = d->num_short_term_ref_pic_sets;
    s->lt_count = d->num_long_term_ref_pics_sps;
    s->max_dec_pic_buffering = (unsigned int)d->sps_max_dec_pic_buffering_minus1 + 1u;
    s->valid = 1;
    if (q && d->scaling_list_enabled_flag) scaling_from_dxva(&s->scaling, q);

    r->num_extra_slice_header_bits = (unsigned char)d->num_extra_slice_header_bits;
    r->num_ref_idx_l0_default_active_minus1 = d->num_ref_idx_l0_default_active_minus1;
    r->num_ref_idx_l1_default_active_minus1 = d->num_ref_idx_l1_default_active_minus1;
    r->init_qp_minus26 = d->init_qp_minus26;
    r->diff_cu_qp_delta_depth = d->diff_cu_qp_delta_depth;
    r->pps_cb_qp_offset = d->pps_cb_qp_offset;
    r->pps_cr_qp_offset = d->pps_cr_qp_offset;
    r->num_tile_columns_minus1 = d->num_tile_columns_minus1;
    r->num_tile_rows_minus1 = d->num_tile_rows_minus1;
    for (i = 0; i < 19 && i < 20; ++i) r->column_width_minus1[i] = (unsigned char)d->column_width_minus1[i];
    for (i = 0; i < 21 && i < 22; ++i) r->row_height_minus1[i] = (unsigned char)d->row_height_minus1[i];
    r->pps_beta_offset_div2 = d->pps_beta_offset_div2;
    r->pps_tc_offset_div2 = d->pps_tc_offset_div2;
    r->log2_parallel_merge_level_minus2 = d->log2_parallel_merge_level_minus2;
    if (d->dependent_slice_segments_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_DEPENDENT_SLICE_SEGMENT_ENABLED;
    if (d->output_flag_present_flag) g |= V4L2_HEVC_PPS_FLAG_OUTPUT_FLAG_PRESENT;
    if (d->sign_data_hiding_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_SIGN_DATA_HIDING_ENABLED;
    if (d->cabac_init_present_flag) g |= V4L2_HEVC_PPS_FLAG_CABAC_INIT_PRESENT;
    if (d->constrained_intra_pred_flag) g |= V4L2_HEVC_PPS_FLAG_CONSTRAINED_INTRA_PRED;
    if (d->transform_skip_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_TRANSFORM_SKIP_ENABLED;
    if (d->cu_qp_delta_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_CU_QP_DELTA_ENABLED;
    if (d->pps_slice_chroma_qp_offsets_present_flag) g |= V4L2_HEVC_PPS_FLAG_PPS_SLICE_CHROMA_QP_OFFSETS_PRESENT;
    if (d->weighted_pred_flag) g |= V4L2_HEVC_PPS_FLAG_WEIGHTED_PRED;
    if (d->weighted_bipred_flag) g |= V4L2_HEVC_PPS_FLAG_WEIGHTED_BIPRED;
    if (d->transquant_bypass_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_TRANSQUANT_BYPASS_ENABLED;
    if (d->tiles_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_TILES_ENABLED;
    if (d->entropy_coding_sync_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_ENTROPY_CODING_SYNC_ENABLED;
    if (d->uniform_spacing_flag) g |= V4L2_HEVC_PPS_FLAG_UNIFORM_SPACING;
    if (d->loop_filter_across_tiles_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_LOOP_FILTER_ACROSS_TILES_ENABLED;
    if (d->pps_loop_filter_across_slices_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_PPS_LOOP_FILTER_ACROSS_SLICES_ENABLED;
    if (d->deblocking_filter_override_enabled_flag) g |= V4L2_HEVC_PPS_FLAG_DEBLOCKING_FILTER_OVERRIDE_ENABLED;
    if (d->pps_deblocking_filter_disabled_flag) g |= V4L2_HEVC_PPS_FLAG_PPS_DISABLE_DEBLOCKING_FILTER;
    if (d->lists_modification_present_flag) g |= V4L2_HEVC_PPS_FLAG_LISTS_MODIFICATION_PRESENT;
    if (d->slice_segment_header_extension_present_flag) g |= V4L2_HEVC_PPS_FLAG_SLICE_SEGMENT_HEADER_EXTENSION_PRESENT;
    if (d->deblocking_filter_override_enabled_flag || d->pps_deblocking_filter_disabled_flag ||
        d->pps_beta_offset_div2 || d->pps_tc_offset_div2)
        g |= V4L2_HEVC_PPS_FLAG_DEBLOCKING_FILTER_CONTROL_PRESENT;
    r->flags = g;
    pps->sps_id = 0;
    pps->has_scaling = 0; /* the lists in the Qmatrix are the ones to use, whichever header they came from */
    pps->valid = 1;
    pps->scaling = s->scaling;
    for (i = 1; i < H265_MAX_PPS; ++i) p->pps[i] = *pps; /* a slice names its PPS; they are all this one */
}

/* Where the NAL unit starts in a slice's bytes: after a start code, if there is one. */
static const unsigned char *nal_of(const unsigned char *data, size_t size, size_t *length)
{
    size_t i = 0, end = size;
    while (i + 3 <= size && i < 4 && !(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)) ++i;
    if (i + 3 <= size && i < 4 && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) i += 3;
    else i = 0;
    while (end > i && data[end - 1] == 0) --end;
    *length = end - i;
    return data + i;
}

int dxvadec_frame(DXVADEC *d, const DXVA_PicParams_HEVC *pic, const DXVA_Qmatrix_HEVC *qmatrix,
                  const DXVA_Slice_HEVC_Short *slices, unsigned int slice_count,
                  const unsigned char *bitstream, size_t bitstream_bytes,
                  void *out, size_t out_bytes, unsigned int *coded_width, unsigned int *coded_height)
{
    H265_PARAMETERS *params = d->parameters;
    const H265_SPS *sps;
    const H265_PPS *pps;
    struct v4l2_ctrl_hevc_decode_params dec;
    struct v4l2_ctrl_hevc_pps tiled;
    CMDGEN_FRAME frame;
    CMDGEN_RESULT result;
    PI5HEVC_DECODE_IN *in;
    H265_FORMAT format;
    PI5HEVC_NV12_IN read;
    unsigned int before[8], after[8], longer[8], nbefore = 0, nafter = 0, nlonger = 0, entries = 0;
    unsigned int ref_slot[16], i, k, l, dst, depth, bytes_per_sample;
    unsigned int surface = pic->CurrPic.Index7Bits;
    int keep[PI5HEVC_SLOTS] = { 0 };
    size_t bits_size = 0, command_bytes, need, picture_bytes;
    unsigned int count = 0;

    if (!slice_count || slice_count > MAX_SLICES) return -1;
    parameters_from_dxva(params, pic, qmatrix);
    TRACE("frame: parameters built");
    sps = &params->sps[0];
    pps = &params->pps[0];

    depth = sps->c.bit_depth_luma_minus8 + 8u;
    bytes_per_sample = depth > 8 ? 2u : 1u;
    i = depth > 8 ? 96u : 128u;
    format.bit_depth = depth;
    format.width = (sps->c.pic_width_in_luma_samples + i - 1) / i * i;
    format.height = (sps->c.pic_height_in_luma_samples + 7u) & ~7u;
    format.picture_width = sps->c.pic_width_in_luma_samples;
    format.picture_height = sps->c.pic_height_in_luma_samples;
    format.left = format.top = 0;
    format.slots = (unsigned int)sps->max_dec_pic_buffering + 2u;
    if (format.slots > PI5HEVC_SLOTS) format.slots = PI5HEVC_SLOTS;
    if (format.slots < 3) format.slots = 3;
    if (sps->c.pic_width_in_luma_samples > PI5HEVC_MAX_WIDTH || format.height > PI5HEVC_MAX_HEIGHT ||
        format.height < 64) return -1;
    if (!d->have_format || memcmp(&format, &d->format, sizeof(format))) {
        if (d->io.format(d->context, &format)) return -1;
        d->format = format;
        d->have_format = 1;
        dxvadec_reset(d);
    }
    TRACE("frame: format ok");

    /* The app's reference picture set: positions in RefPicList. */
    memset(&dec, 0, sizeof(dec));
    for (i = 0; i < 16; ++i) ref_slot[i] = NO_SLOT;
    for (i = 0; i < 15; ++i) {
        const DXVA_PicEntry_HEVC *e = &pic->RefPicList[i];
        unsigned int slot;
        if (e->bPicEntry == 0xFF) continue;
        slot = d->surface_slot[e->Index7Bits];
        dec.dpb[i].pic_order_cnt_val = pic->PicOrderCntValList[i];
        if (e->AssociatedFlag) dec.dpb[i].flags = V4L2_HEVC_DPB_ENTRY_LONG_TERM_REFERENCE;
        if (slot != NO_SLOT && slot < PI5HEVC_SLOTS) {
            ref_slot[i] = slot;
            keep[slot] = 1;
        }
        entries = i + 1;
    }
    dec.num_active_dpb_entries = (unsigned char)entries;
    for (i = 0; i < 8; ++i) {
        if (pic->RefPicSetStCurrBefore[i] < 15) before[nbefore++] = pic->RefPicSetStCurrBefore[i];
        if (pic->RefPicSetStCurrAfter[i] < 15) after[nafter++] = pic->RefPicSetStCurrAfter[i];
        if (pic->RefPicSetLtCurr[i] < 15) longer[nlonger++] = pic->RefPicSetLtCurr[i];
    }

    /* The slot for this picture: one nothing refers to any longer. */
    for (dst = 0; dst < format.slots; ++dst)
        if (!keep[dst]) break;
    if (dst == format.slots) return -1;
    for (i = 0; i < 128; ++i)
        if (d->surface_slot[i] == dst) d->surface_slot[i] = NO_SLOT;
    /* A reference that is missing (a broken stream) reads the current picture. */
    for (i = 0; i < 16; ++i)
        if (ref_slot[i] >= PI5HEVC_SLOTS) ref_slot[i] = dst;

    /* Slice headers. */
    TRACE("frame: references done");
    params->dxva = 1;
    params->dxva_total_curr = nbefore + nafter + nlonger;
    params->dxva_rps_bits = pic->wNumBitsForShortTermRPSInSlice;
    memset(&params->dxva_rps, 0, sizeof(params->dxva_rps));
    {
        int have_independent = 0;
        H265_SLICE last_independent;
        memset(&last_independent, 0, sizeof(last_independent));
        for (i = 0; i < slice_count; ++i) {
            size_t length, location = slices[i].BSNALunitDataLocation, size = slices[i].SliceBytesInBuffer;
            const unsigned char *nal;
            H265_SLICE *s = &d->slice[count];
            if (slices[i].wBadSliceChopping) return -1;
            if (location > bitstream_bytes || size > bitstream_bytes - location) return -1;
            nal = nal_of(bitstream + location, size, &length);
            if (length < 3 || bits_size + length > PI5HEVC_MAX_BITSTREAM) return -1;
            if (h265_parse_slice(params, nal, length, have_independent ? &last_independent : NULL, s)) return -1;
            if (!(s->p.flags & V4L2_HEVC_SLICE_PARAMS_FLAG_DEPENDENT_SLICE_SEGMENT)) {
                last_independent = *s;
                have_independent = 1;
            }
            if (bits_size + length > d->bits_capacity) {
                size_t capacity = (bits_size + length) * 2;
                unsigned char *grown = realloc(d->bits, capacity);
                if (!grown) return -1;
                d->bits = grown;
                d->bits_capacity = capacity;
            }
            memcpy(d->bits + bits_size, nal, length);
            d->offset[count] = bits_size;
            d->length[count] = length;
            bits_size += length;
            ++count;
        }
    }
    params->dxva = 0;
    TRACE("frame: slices parsed");

    /* Reference lists. */
    for (i = 0; i < count; ++i) {
        H265_SLICE *s = &d->slice[i];
        struct v4l2_ctrl_hevc_slice_params *p = &d->params[i];
        *p = s->p;
        p->slice_pic_order_cnt = pic->CurrPicOrderCntVal;
        p->data_byte_offset = (unsigned int)(d->offset[i] + s->header_bytes);
        p->bit_size = (unsigned int)(8 * (d->length[i] - s->header_bytes));
        if (p->slice_type == V4L2_HEVC_SLICE_TYPE_I) continue;
        if (!(nbefore + nafter + nlonger)) return -1;
        for (l = 0; l < (p->slice_type == V4L2_HEVC_SLICE_TYPE_B ? 2u : 1u); ++l) {
            unsigned int wanted = (l ? p->num_ref_idx_l1_active_minus1 : p->num_ref_idx_l0_active_minus1) + 1u;
            unsigned char *list = l ? p->ref_idx_l1 : p->ref_idx_l0;
            unsigned char ordered[64];
            unsigned int n = 0;
            while (n < wanted || n < nbefore + nafter + nlonger) {
                for (k = 0; k < (l ? nafter : nbefore) && n < 64; ++k)
                    ordered[n++] = (unsigned char)(l ? after[k] : before[k]);
                for (k = 0; k < (l ? nbefore : nafter) && n < 64; ++k)
                    ordered[n++] = (unsigned char)(l ? before[k] : after[k]);
                for (k = 0; k < nlonger && n < 64; ++k) ordered[n++] = (unsigned char)longer[k];
            }
            for (k = 0; k < wanted && k < 16; ++k)
                list[k] = ordered[s->modification[l] ? s->list_entry[l][k] : k];
        }
    }

    frame.sps = &sps->c;
    frame.scaling = &sps->scaling;
    frame.dec = &dec;
    frame.slices = d->params;
    frame.slice_count = count;
    frame.bitstream_bytes = (unsigned int)bits_size;
    tiled = pps->c;
    if ((tiled.flags & V4L2_HEVC_PPS_FLAG_TILES_ENABLED) && (tiled.flags & V4L2_HEVC_PPS_FLAG_UNIFORM_SPACING)) {
        const unsigned int ctb = 1u << (sps->c.log2_min_luma_coding_block_size_minus3 + 3 +
                                        sps->c.log2_diff_max_min_luma_coding_block_size);
        const unsigned int w = (sps->c.pic_width_in_luma_samples + ctb - 1) / ctb;
        const unsigned int h = (sps->c.pic_height_in_luma_samples + ctb - 1) / ctb;
        const unsigned int columns = tiled.num_tile_columns_minus1 + 1u, rows = tiled.num_tile_rows_minus1 + 1u;
        for (i = 0; i + 1 < columns; ++i)
            tiled.column_width_minus1[i] = (unsigned char)((i + 1) * w / columns - i * w / columns - 1);
        for (i = 0; i + 1 < rows; ++i)
            tiled.row_height_minus1[i] = (unsigned char)((i + 1) * h / rows - i * h / rows - 1);
    }
    frame.pps = &tiled;
    if (cmdgen_frame(d->commands, &frame, &result)) return -1;
    TRACE("frame: commands built");

    command_bytes = (size_t)result.command_count * 8;
    need = sizeof(*in) + command_bytes + bits_size;
    if (need > d->job_capacity) {
        unsigned char *job = realloc(d->job, need * 2);
        if (!job) return -1;
        d->job = job;
        d->job_capacity = need * 2;
    }
    in = (PI5HEVC_DECODE_IN *)d->job;
    memset(in, 0, sizeof(*in));
    in->DstSlot = dst;
    for (i = 0; i < 16; ++i) in->RefSlot[i] = ref_slot[i];
    in->ColSlot = result.collocated < 16 ? ref_slot[result.collocated] : 0xFFFFFFFF;
    in->WriteMv = (unsigned int)result.write_mv;
    in->Config2 = result.config2;
    in->FrameSize = ((unsigned int)sps->c.pic_height_in_luma_samples << 16) | sps->c.pic_width_in_luma_samples;
    in->CurrPoc = (unsigned int)pic->CurrPicOrderCntVal;
    in->HeightInCtbs = result.height_in_ctbs;
    in->CommandCount = result.command_count;
    in->BitstreamBytes = (unsigned int)bits_size;
    memcpy(in + 1, result.commands, command_bytes);
    memcpy(d->job + sizeof(*in) + command_bytes, d->bits, bits_size);
    TRACE("frame: job ready, calling driver");
    if (d->io.decode(d->context, d->job, need)) return -1;
    TRACE("frame: driver decode ok");

    d->surface_slot[surface] = dst;

    /* The finished picture, in the layout the app asked for. */
    *coded_width = sps->c.pic_width_in_luma_samples;
    *coded_height = sps->c.pic_height_in_luma_samples;
    picture_bytes = (size_t)*coded_width * bytes_per_sample * *coded_height * 3 / 2;
    if (picture_bytes > out_bytes) return -1;
    memset(&read, 0, sizeof(read));
    read.Slot = dst;
    read.Stride = *coded_width * bytes_per_sample;
    read.Width = *coded_width & ~1u;
    read.Height = *coded_height & ~1u;
    read.Depth = depth;
    return d->io.read(d->context, &read, out, picture_bytes);
}
