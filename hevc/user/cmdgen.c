// SPDX-License-Identifier: GPL-2.0
// The slice loop of Linux's hevc_d_h265_setup() around its command-building functions.
#include "../gen/shim.h"
#include "hevc_d_cmds.h"
#include "cmdgen.h"

struct CMDGEN {
    struct hevc_d_dev dev;
    struct hevc_d_ctx ctx;
    struct hevc_d_dec_state state;
    struct hevc_d_dec_env de;
};

CMDGEN *cmdgen_new(void)
{
    CMDGEN *g = calloc(1, sizeof(*g));
    if (!g) return NULL;
    g->ctx.dev = &g->dev;
    g->de.cmd_max = CMD_BUFFER_SIZE_INIT;
    if (hwbuf_alloc(&g->dev, &g->de.cmd, g->de.cmd_max * sizeof(u64), 0)) {
        free(g);
        return NULL;
    }
    return g;
}

void cmdgen_free(CMDGEN *g)
{
    if (!g) return;
    free_ps_info(&g->state);
    hwbuf_free(&g->dev, &g->de.cmd);
    free(g);
}

int cmdgen_frame(CMDGEN *g, const CMDGEN_FRAME *f, CMDGEN_RESULT *result)
{
    struct hevc_d_dec_state *s = &g->state;
    struct hevc_d_dec_env *de = &g->de;
    const struct v4l2_ctrl_hevc_slice_params *slices = f->slices;
    struct hevc_d_run run = { { f->scaling } };
    unsigned int i, j, prev_rs, ctb_size_y, previous_start = 0;
    struct hevc_d_hwbuf cmd = de->cmd;
    unsigned int cmd_max = de->cmd_max;

    if (!f->slice_count) return -1;
    /* Nothing carries over from the previous picture but the command buffer. */
    free_ps_info(s);
    memset(s, 0, sizeof(*s));
    memset(de, 0, sizeof(*de));
    de->ctx = &g->ctx;
    de->cmd = cmd;
    de->cmd_max = cmd_max;
    de->dpbno_col = ~0U;

    s->slice_temporal_mvp = !!(slices[0].flags & V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_TEMPORAL_MVP_ENABLED);
    s->sps = *f->sps;
    s->pps = *f->pps;
    if (updated_ps(s)) return -1;
    ctb_size_y = 1U << s->log2_ctb_size;
    de->pic_width_in_ctbs_y = (s->sps.pic_width_in_luma_samples + ctb_size_y - 1) / ctb_size_y;
    de->pic_height_in_ctbs_y = (s->sps.pic_height_in_luma_samples + ctb_size_y - 1) / ctb_size_y;
    s->use_aux = !!(s->sps.flags & V4L2_HEVC_SPS_FLAG_SPS_TEMPORAL_MVP_ENABLED);
    s->mk_aux = s->use_aux && (s->sps.sps_max_sub_layers_minus1 >= slices[0].nuh_temporal_id_plus1 ||
                               is_ref_unit_type(slices[0].nal_unit_type));
    de->rpi_config2 = mk_config2(s);
    s->src_addr = 0;
    s->dec = f->dec;

    for (i = 0; i != f->slice_count; ++i) {
        const struct v4l2_ctrl_hevc_slice_params *const sh = slices + i;
        const bool last_slice = i + 1 == f->slice_count;
        int rv;

        s->sh = sh;
        if (sh->slice_segment_addr >= s->ctb_size || sh->data_byte_offset >= f->bitstream_bytes) return -1;
        s->data_len = min(sh->bit_size / 8 + 1, f->bitstream_bytes - sh->data_byte_offset);
        s->slice_qp = 26 + s->pps.init_qp_minus26 + sh->slice_qp_delta;
        s->max_num_merge_cand = sh->slice_type == HEVC_SLICE_I ? 0 : (5 - sh->five_minus_max_num_merge_cand);
        s->dependent_slice_segment_flag = !!(sh->flags & V4L2_HEVC_SLICE_PARAMS_FLAG_DEPENDENT_SLICE_SEGMENT);
        s->nb_refs[0] = sh->slice_type == HEVC_SLICE_I ? 0 : sh->num_ref_idx_l0_active_minus1 + 1;
        s->nb_refs[1] = sh->slice_type != HEVC_SLICE_B ? 0 : sh->num_ref_idx_l1_active_minus1 + 1;
        sanitize_ref_idx(s->ref_idx_l0, sh->ref_idx_l0, s->nb_refs[0]);
        sanitize_ref_idx(s->ref_idx_l1, sh->ref_idx_l1, s->nb_refs[1]);
        for (j = 0; j != s->nb_refs[0]; ++j) s->idx_inuse |= 1 << s->ref_idx_l0[j];
        for (j = 0; j != s->nb_refs[1]; ++j) s->idx_inuse |= 1 << s->ref_idx_l1[j];
        if (s->sps.flags & V4L2_HEVC_SPS_FLAG_SCALING_LIST_ENABLED)
            populate_scaling_factors(&run, de, s);
        s->start_ts = s->ctb_addr_rs_to_ts[sh->slice_segment_addr];
        if (i != 0 && s->start_ts <= previous_start) return -1; /* slices out of order */
        previous_start = s->start_ts;
        s->start_ctb_x = sh->slice_segment_addr % de->pic_width_in_ctbs_y;
        s->start_ctb_y = sh->slice_segment_addr / de->pic_width_in_ctbs_y;
        prev_rs = !s->start_ts ? 0 : s->ctb_addr_ts_to_rs[s->start_ts - 1];
        s->prev_ctb_x = prev_rs % de->pic_width_in_ctbs_y;
        s->prev_ctb_y = prev_rs / de->pic_width_in_ctbs_y;
        rv = (s->pps.flags & V4L2_HEVC_PPS_FLAG_ENTROPY_CODING_SYNC_ENABLED) ?
            wpp_decode_slice(de, s, last_slice) : decode_slice(de, s, last_slice);
        if (rv) return -1;
        ++s->slice_idx;
    }

    result->commands = (const unsigned long long *)de->cmd.ptr;
    result->command_count = de->cmd_len;
    result->config2 = de->rpi_config2;
    result->height_in_ctbs = de->pic_height_in_ctbs_y;
    result->collocated = de->dpbno_col;
    result->write_mv = s->mk_aux;
    return 0;
}
