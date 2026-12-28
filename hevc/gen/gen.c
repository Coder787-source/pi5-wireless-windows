// SPDX-License-Identifier: GPL-2.0
// Turns one frame's parameters into the decoder's command list, using the Linux driver's own
// functions (extracted.h). The slice loop follows hevc_d_h265_setup().
#include "shim.h"
#include "extracted.h"
#include "../pi5hevc_ioctl.h"
#include "frame.h" /* sps, pps, dec, slices[], scaling-free, slot numbers, bitstream */

int main(int argc, char **argv)
{
    static struct hevc_d_dev dev;
    static struct hevc_d_ctx ctx;
    static struct hevc_d_dec_state state;
    static struct hevc_d_dec_env de;
    struct hevc_d_dec_state *s = &state;
    PI5HEVC_DECODE_IN in = { 0 };
    unsigned int i, j, prev_rs, ctb_size_y, n = sizeof(slices) / sizeof(slices[0]);
    FILE *out;

    if (argc != 2) return 2;
    ctx.dev = &dev;
    de.ctx = &ctx;
    de.cmd_max = CMD_BUFFER_SIZE_INIT;
    if (hwbuf_alloc(&dev, &de.cmd, de.cmd_max * sizeof(u64), 0)) return 1;
    de.dpbno_col = ~0U;

    s->slice_temporal_mvp = !!(slices[0].flags & V4L2_HEVC_SLICE_PARAMS_FLAG_SLICE_TEMPORAL_MVP_ENABLED);
    s->sps = sps;
    s->pps = pps;
    if (updated_ps(s)) return 1;
    ctb_size_y = 1U << s->log2_ctb_size;
    de.pic_width_in_ctbs_y = (s->sps.pic_width_in_luma_samples + ctb_size_y - 1) / ctb_size_y;
    de.pic_height_in_ctbs_y = (s->sps.pic_height_in_luma_samples + ctb_size_y - 1) / ctb_size_y;
    s->use_aux = !!(s->sps.flags & V4L2_HEVC_SPS_FLAG_SPS_TEMPORAL_MVP_ENABLED);
    s->mk_aux = s->use_aux && (s->sps.sps_max_sub_layers_minus1 >= slices[0].nuh_temporal_id_plus1 ||
                               is_ref_unit_type(slices[0].nal_unit_type));
    de.rpi_config2 = mk_config2(s);
    s->src_addr = 0;
    s->dec = &dec;

    for (i = 0; i != n; ++i) {
        const struct v4l2_ctrl_hevc_slice_params *const sh = slices + i;
        const bool last_slice = i + 1 == n;
        int rv;

        s->sh = sh;
        s->data_len = min(sh->bit_size / 8 + 1, (u32)sizeof(bitstream) - sh->data_byte_offset);
        s->slice_qp = 26 + s->pps.init_qp_minus26 + sh->slice_qp_delta;
        s->max_num_merge_cand = sh->slice_type == HEVC_SLICE_I ? 0 : (5 - sh->five_minus_max_num_merge_cand);
        s->dependent_slice_segment_flag = !!(sh->flags & V4L2_HEVC_SLICE_PARAMS_FLAG_DEPENDENT_SLICE_SEGMENT);
        s->nb_refs[0] = sh->slice_type == HEVC_SLICE_I ? 0 : sh->num_ref_idx_l0_active_minus1 + 1;
        s->nb_refs[1] = sh->slice_type != HEVC_SLICE_B ? 0 : sh->num_ref_idx_l1_active_minus1 + 1;
        sanitize_ref_idx(s->ref_idx_l0, sh->ref_idx_l0, s->nb_refs[0]);
        sanitize_ref_idx(s->ref_idx_l1, sh->ref_idx_l1, s->nb_refs[1]);
        for (j = 0; j != s->nb_refs[0]; ++j) s->idx_inuse |= 1 << s->ref_idx_l0[j];
        for (j = 0; j != s->nb_refs[1]; ++j) s->idx_inuse |= 1 << s->ref_idx_l1[j];
        s->start_ts = s->ctb_addr_rs_to_ts[sh->slice_segment_addr];
        s->start_ctb_x = sh->slice_segment_addr % de.pic_width_in_ctbs_y;
        s->start_ctb_y = sh->slice_segment_addr / de.pic_width_in_ctbs_y;
        prev_rs = !s->start_ts ? 0 : s->ctb_addr_ts_to_rs[s->start_ts - 1];
        s->prev_ctb_x = prev_rs % de.pic_width_in_ctbs_y;
        s->prev_ctb_y = prev_rs / de.pic_width_in_ctbs_y;
        rv = (s->pps.flags & V4L2_HEVC_PPS_FLAG_ENTROPY_CODING_SYNC_ENABLED) ?
            wpp_decode_slice(&de, s, last_slice) : decode_slice(&de, s, last_slice);
        if (rv) return 1;
        ++s->slice_idx;
    }

    in.DstSlot = dst_slot;
    for (i = 0; i < 16; ++i) in.RefSlot[i] = ref_slot[i];
    in.ColSlot = de.dpbno_col < 16 ? ref_slot[de.dpbno_col] : 0xFFFFFFFF;
    in.WriteMv = s->mk_aux;
    in.Config2 = de.rpi_config2;
    in.FrameSize = ((u32)s->sps.pic_height_in_luma_samples << 16) | s->sps.pic_width_in_luma_samples;
    in.CurrPoc = slices[0].slice_pic_order_cnt;
    in.HeightInCtbs = de.pic_height_in_ctbs_y;
    in.CommandCount = de.cmd_len;
    in.BitstreamBytes = sizeof(bitstream);
    out = fopen(argv[1], "wb");
    if (!out) return 1;
    fwrite(&in, sizeof(in), 1, out);
    fwrite(de.cmd.ptr, sizeof(u64), de.cmd_len, out);
    fwrite(bitstream, 1, sizeof(bitstream), out);
    return fclose(out) != 0;
}
