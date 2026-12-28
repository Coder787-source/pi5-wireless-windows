// SPDX-License-Identifier: GPL-2.0
// Picture order count, reference picture sets, reference lists and output order, as in
// ITU-T H.265 sections 8.3 and C.5.
#include <stdlib.h>
#include <string.h>
#include "../pi5hevc_ioctl.h"
#include "cmdgen.h"
#include "h265.h"
#include "h265dec.h"

#define MAX_SLICES 600

typedef struct PICTURE_SLOT {
    int reference, needed; /* needed: still to be output */
    int poc;
    unsigned int latency;
    long long time;
} PICTURE_SLOT;

struct H265DEC {
    H265DEC_CALLBACKS callbacks;
    void *context;
    H265_PARAMETERS parameters;
    CMDGEN *commands;

    PICTURE_SLOT slot[PI5HEVC_SLOTS];
    unsigned int max_reorder, max_latency, dpb_size;
    H265_FORMAT format;
    int have_format;

    int start;            /* the next IRAP begins afresh */
    int skip_rasl;        /* its leading pictures that cannot be decoded */
    int previous_poc_lsb, previous_poc_msb;

    /* The picture being collected. */
    H265_SLICE *slice;
    unsigned int slice_count;
    H265_SLICE last_independent;
    int have_independent;
    struct v4l2_ctrl_hevc_slice_params *params;
    unsigned char *bits;
    size_t bits_size, bits_capacity;
    size_t *offset, *length; /* each slice within bits */
    long long time;
    unsigned char *job;
    size_t job_capacity;
};

H265DEC *h265dec_new(const H265DEC_CALLBACKS *callbacks, void *context)
{
    H265DEC *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->callbacks = *callbacks;
    d->context = context;
    d->start = 1;
    d->commands = cmdgen_new();
    d->slice = calloc(MAX_SLICES, sizeof(*d->slice));
    d->params = calloc(MAX_SLICES, sizeof(*d->params));
    d->offset = calloc(MAX_SLICES, sizeof(*d->offset));
    d->length = calloc(MAX_SLICES, sizeof(*d->length));
    if (!d->commands || !d->slice || !d->params || !d->offset || !d->length) {
        h265dec_free(d);
        return NULL;
    }
    return d;
}

void h265dec_free(H265DEC *d)
{
    if (!d) return;
    cmdgen_free(d->commands);
    free(d->slice);
    free(d->params);
    free(d->offset);
    free(d->length);
    free(d->bits);
    free(d->job);
    free(d);
}

/* Output the waiting picture that comes first. */
static int bump(H265DEC *d)
{
    int best = -1;
    unsigned int i;
    for (i = 0; i < PI5HEVC_SLOTS; ++i)
        if (d->slot[i].needed && (best < 0 || d->slot[i].poc < d->slot[best].poc)) best = (int)i;
    if (best < 0) return 0;
    d->slot[best].needed = 0;
    return d->callbacks.output(d->context, (unsigned int)best, d->slot[best].time);
}

static unsigned int waiting(const H265DEC *d)
{
    unsigned int i, n = 0;
    for (i = 0; i < PI5HEVC_SLOTS; ++i) n += d->slot[i].needed != 0;
    return n;
}

static unsigned int fullness(const H265DEC *d)
{
    unsigned int i, n = 0;
    for (i = 0; i < PI5HEVC_SLOTS; ++i) n += d->slot[i].needed || d->slot[i].reference;
    return n;
}

static int late(const H265DEC *d)
{
    unsigned int i;
    for (i = 0; i < PI5HEVC_SLOTS; ++i)
        if (d->max_latency && d->slot[i].needed && d->slot[i].latency >= d->max_latency) return 1;
    return 0;
}

static int flush_output(H265DEC *d)
{
    while (waiting(d))
        if (bump(d)) return -1;
    return 0;
}

static void empty(H265DEC *d)
{
    memset(d->slot, 0, sizeof(d->slot));
}

static int decode_picture(H265DEC *d)
{
    const H265_SLICE *first = &d->slice[0];
    const H265_PPS *pps = &d->parameters.pps[first->pps_id];
    const H265_SPS *sps = &d->parameters.sps[pps->sps_id];
    const unsigned int type = first->p.nal_unit_type, temporal = first->p.nuh_temporal_id_plus1;
    const int irap = type >= 16 && type <= 23, idr = type == 19 || type == 20;
    const int no_rasl = irap && (idr || type <= 18 || d->start);
    const int max_lsb = 1 << (sps->c.log2_max_pic_order_cnt_lsb_minus4 + 4);
    struct v4l2_ctrl_hevc_decode_params dec;
    CMDGEN_FRAME frame;
    CMDGEN_RESULT result;
    PI5HEVC_DECODE_IN *in;
    H265_FORMAT format;
    unsigned int before[16], after[16], nbefore = 0, nafter = 0, entries = 0, i, k, l, dst;
    unsigned int ref_slot[16];
    unsigned int longer[16], nlonger = 0; /* long-term ones used by this picture */
    int poc, msb, lsb, keep[PI5HEVC_SLOTS] = { 0 };
    size_t need, command_bytes;

    if (d->start && !irap) return 0; /* nothing to start from yet */
    if (d->skip_rasl && (type == 8 || type == 9)) return 0;

    format.bit_depth = sps->c.bit_depth_luma_minus8 + 8u;
    i = format.bit_depth > 8 ? 96u : 128u; /* pixels in one column of the buffers */
    format.width = (sps->c.pic_width_in_luma_samples + i - 1) / i * i;
    format.height = (sps->c.pic_height_in_luma_samples + 7u) & ~7u;
    format.picture_width = sps->c.pic_width_in_luma_samples - sps->crop_left - sps->crop_right;
    format.picture_height = sps->c.pic_height_in_luma_samples - sps->crop_top - sps->crop_bottom;
    format.left = sps->crop_left;
    format.top = sps->crop_top;
    format.slots = sps->max_dec_pic_buffering + 2u;
    if (format.slots > PI5HEVC_SLOTS) format.slots = PI5HEVC_SLOTS;
    if (sps->c.pic_width_in_luma_samples > PI5HEVC_MAX_WIDTH || format.height > PI5HEVC_MAX_HEIGHT ||
        format.height < 64) return -1;

    /* Picture order count. */
    lsb = idr ? 0 : (int)first->poc_lsb;
    if (no_rasl) msb = 0;
    else if (lsb < d->previous_poc_lsb && d->previous_poc_lsb - lsb >= max_lsb / 2)
        msb = d->previous_poc_msb + max_lsb;
    else if (lsb > d->previous_poc_lsb && lsb - d->previous_poc_lsb > max_lsb / 2)
        msb = d->previous_poc_msb - max_lsb;
    else msb = d->previous_poc_msb;
    poc = msb + lsb;

    if (no_rasl) {
        /* A new sequence: what is waiting goes out first, unless the stream says to drop it. */
        if (!d->start && first->no_output_of_prior_pics) empty(d);
        if (flush_output(d)) return -1;
        empty(d);
        d->skip_rasl = type != 19 && type != 20;
        d->start = 0;
    } else if (irap) {
        d->skip_rasl = 0;
    }
    if (!d->have_format || memcmp(&format, &d->format, sizeof(format))) {
        if (!no_rasl) return -1; /* the size may only change at a new sequence */
        if (d->callbacks.format(d->context, &format)) return -1;
        d->format = format;
        d->have_format = 1;
    }
    d->max_reorder = sps->max_num_reorder;
    d->dpb_size = sps->max_dec_pic_buffering;
    d->max_latency = sps->max_latency_plus1 ? sps->max_num_reorder + sps->max_latency_plus1 - 1 : 0;

    if (temporal == 1 && !(type >= 6 && type <= 9) && !(type < 16 && !(type & 1))) {
        d->previous_poc_lsb = lsb;
        d->previous_poc_msb = msb;
    }

    /* Reference picture set: what is not listed stops being a reference. */
    memset(&dec, 0, sizeof(dec));
    memset(ref_slot, 0xFF, sizeof(ref_slot));
    if (!irap || !no_rasl) {
        const H265_RPS *rps = &first->rps;
        for (i = 0; !idr && i < rps->negative + rps->positive && i < 16; ++i) {
            const int wanted = poc + rps->delta[i];
            dec.dpb[i].pic_order_cnt_val = wanted;
            for (k = 0; k < PI5HEVC_SLOTS; ++k)
                if (d->slot[k].reference && d->slot[k].poc == wanted) {
                    keep[k] = 1;
                    ref_slot[i] = k;
                }
            if (rps->used[i]) {
                if (i < rps->negative) before[nbefore++] = i;
                else after[nafter++] = i;
            }
            entries = i + 1;
        }
        for (i = 0; !idr && i < first->lt_count && entries < 16; ++i) {
            const unsigned int mask = (unsigned int)max_lsb - 1u;
            const int full = poc - (int)(first->lt_msb_cycle[i] * (unsigned int)max_lsb) - (poc & (int)mask) +
                             (int)first->lt_lsb[i];
            int wanted = first->lt_msb_present[i] ? full : (int)first->lt_lsb[i];
            for (k = 0; k < PI5HEVC_SLOTS; ++k) {
                if (!d->slot[k].reference || keep[k]) continue;
                if (first->lt_msb_present[i] ? d->slot[k].poc != full
                                             : ((unsigned int)d->slot[k].poc & mask) != first->lt_lsb[i]) continue;
                keep[k] = 1;
                ref_slot[entries] = k;
                wanted = d->slot[k].poc;
                break;
            }
            dec.dpb[entries].pic_order_cnt_val = wanted;
            dec.dpb[entries].flags = V4L2_HEVC_DPB_ENTRY_LONG_TERM_REFERENCE;
            if (first->lt_used[i]) longer[nlonger++] = entries;
            ++entries;
        }
    }
    dec.num_active_dpb_entries = (unsigned char)entries;
    for (k = 0; k < PI5HEVC_SLOTS; ++k)
        if (!keep[k]) d->slot[k].reference = 0;

    /* Make room. */
    while (waiting(d) && (waiting(d) > d->max_reorder || late(d) || fullness(d) >= d->dpb_size))
        if (bump(d)) return -1;
    for (dst = 0; dst < d->format.slots; ++dst)
        if (!d->slot[dst].needed && !d->slot[dst].reference) break;
    if (dst == d->format.slots) return -1;
    /* A reference that was never decoded (a broken stream) reads the current picture. */
    for (i = 0; i < 16; ++i)
        if (ref_slot[i] >= PI5HEVC_SLOTS)
            ref_slot[i] = i < entries || !i ? dst : ref_slot[i - 1];

    /* Reference lists. */
    for (i = 0; i < d->slice_count; ++i) {
        H265_SLICE *s = &d->slice[i];
        struct v4l2_ctrl_hevc_slice_params *p = &d->params[i];
        *p = s->p;
        p->slice_pic_order_cnt = poc;
        p->data_byte_offset = (unsigned int)(d->offset[i] + s->header_bytes);
        p->bit_size = (unsigned int)(8 * (d->length[i] - s->header_bytes));
        if (p->slice_type == V4L2_HEVC_SLICE_TYPE_I) continue;
        if (!(nbefore + nafter + nlonger)) return -1;
        for (l = 0; l < (p->slice_type == V4L2_HEVC_SLICE_TYPE_B ? 2u : 1u); ++l) {
            unsigned int count = (l ? p->num_ref_idx_l1_active_minus1 : p->num_ref_idx_l0_active_minus1) + 1u;
            unsigned char *list = l ? p->ref_idx_l1 : p->ref_idx_l0;
            unsigned char ordered[64];
            unsigned int n = 0;
            while (n < count || n < nbefore + nafter + nlonger) {
                for (k = 0; k < (l ? nafter : nbefore) && n < 64; ++k)
                    ordered[n++] = (unsigned char)(l ? after[k] : before[k]);
                for (k = 0; k < (l ? nbefore : nafter) && n < 64; ++k)
                    ordered[n++] = (unsigned char)(l ? before[k] : after[k]);
                for (k = 0; k < nlonger && n < 64; ++k) ordered[n++] = (unsigned char)longer[k];
            }
            for (k = 0; k < count && k < 16; ++k)
                list[k] = ordered[s->modification[l] ? s->list_entry[l][k] : k];
        }
    }

    frame.sps = &sps->c;
    frame.pps = &pps->c;
    frame.scaling = pps->has_scaling ? &pps->scaling : &sps->scaling;
    frame.dec = &dec;
    frame.slices = d->params;
    frame.slice_count = d->slice_count;
    frame.bitstream_bytes = (unsigned int)d->bits_size;
    {
        /* Tile widths: the command builder wants them spelled out. */
        struct v4l2_ctrl_hevc_pps tiled = pps->c;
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
    }

    command_bytes = (size_t)result.command_count * 8;
    need = sizeof(*in) + command_bytes + d->bits_size;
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
    in->CurrPoc = (unsigned int)poc;
    in->HeightInCtbs = result.height_in_ctbs;
    in->CommandCount = result.command_count;
    in->BitstreamBytes = (unsigned int)d->bits_size;
    memcpy(in + 1, result.commands, command_bytes);
    memcpy(d->job + sizeof(*in) + command_bytes, d->bits, d->bits_size);
    if (d->callbacks.decode(d->context, d->job, need)) {
        /* The picture is lost: carry on, and let it be replaced. */
        return -1;
    }

    for (k = 0; k < PI5HEVC_SLOTS; ++k)
        if (d->slot[k].needed) ++d->slot[k].latency;
    d->slot[dst].reference = 1;
    d->slot[dst].needed = first->pic_output;
    d->slot[dst].poc = poc;
    d->slot[dst].latency = 0;
    d->slot[dst].time = d->time;
    while (waiting(d) && (waiting(d) > d->max_reorder || late(d)))
        if (bump(d)) return -1;
    return 0;
}

static int finish_picture(H265DEC *d)
{
    int rv = 0;
    if (d->slice_count) rv = decode_picture(d);
    d->slice_count = 0;
    d->bits_size = 0;
    d->have_independent = 0;
    return rv;
}

static int add_slice(H265DEC *d, const unsigned char *nal, size_t size, long long time)
{
    H265_SLICE *s;
    if (d->slice_count >= MAX_SLICES || size > PI5HEVC_MAX_BITSTREAM - d->bits_size) return -1;
    s = &d->slice[d->slice_count];
    if (h265_parse_slice(&d->parameters, nal, size, d->have_independent ? &d->last_independent : NULL, s))
        return -1;
    if (s->first_in_pic && d->slice_count) {
        const H265_SLICE header = *s;
        int rv = finish_picture(d);
        s = &d->slice[0];
        *s = header;
        if (rv) return rv;
    }
    if (!d->slice_count) {
        if (!s->first_in_pic) return -1; /* the start of the picture is missing */
        d->time = time;
    }
    if (!(s->p.flags & V4L2_HEVC_SLICE_PARAMS_FLAG_DEPENDENT_SLICE_SEGMENT)) {
        d->last_independent = *s;
        d->have_independent = 1;
    }
    if (d->bits_size + size > d->bits_capacity) {
        size_t capacity = (d->bits_size + size) * 2;
        unsigned char *bits = realloc(d->bits, capacity);
        if (!bits) return -1;
        d->bits = bits;
        d->bits_capacity = capacity;
    }
    memcpy(d->bits + d->bits_size, nal, size);
    d->offset[d->slice_count] = d->bits_size;
    d->length[d->slice_count] = size;
    d->bits_size += size;
    ++d->slice_count;
    return 0;
}

int h265dec_decode(H265DEC *d, const unsigned char *data, size_t size, long long time)
{
    size_t i = 0, start = 0;
    int result = 0, open = 0;

    for (;;) {
        /* Find the next start code. */
        while (i + 3 <= size && !(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)) ++i;
        if (i + 3 > size) i = size;
        if (open) {
            size_t end = i;
            const unsigned char *nal = data + start;
            while (end > start && data[end - 1] == 0) --end;
            if (end - start >= 3 && !(nal[0] & 1) && !(nal[1] >> 3)) { /* base layer only */
                const unsigned int type = (nal[0] >> 1) & 63;
                if (type < 32) {
                    if (add_slice(d, nal, end - start, time)) result = -1;
                } else if (type <= 37) {
                    /* Parameter sets and delimiters end the picture before them. */
                    if (finish_picture(d)) result = -1;
                    if (type == 33) h265_parse_sps(&d->parameters, nal, end - start);
                    if (type == 34) h265_parse_pps(&d->parameters, nal, end - start);
                    if (type == 36 || type == 37) d->start = 1; /* end of sequence */
                }
            }
        }
        if (i >= size) break;
        i += 3;
        start = i;
        open = 1;
    }
    if (finish_picture(d)) result = -1;
    return result;
}

int h265dec_drain(H265DEC *d)
{
    return flush_output(d);
}

void h265dec_flush(H265DEC *d)
{
    d->slice_count = 0;
    d->bits_size = 0;
    d->have_independent = 0;
    empty(d);
    d->start = 1;
}
