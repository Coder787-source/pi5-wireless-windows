#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Makes decoder test files: python3 gen.py LINUX_TREE clip.hevc out.job

Headers come from ffmpeg's trace_headers, commands from the Linux driver's functions, and the
expected pictures from ffmpeg's software decoder.
"""
import hashlib
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def extract(linux):
    text = (linux / 'drivers/media/platform/raspberrypi/hevc_dec/hevc_d_h265.c').read_text()

    def between(start, end):
        a, b = text.index(start), text.index(end)
        return text[a:b]

    return (between('/* Maximum length of command buffer', 'static int hwbuf_alloc(')
            + between('static size_t next_size(', 'static struct hevc_d_dec_env *dec_env_new(')
            .replace('static size_t next_size(const size_t x)\n{\n\treturn hevc_d_round_up_size(x + 1);\n}\n', '')
            + between('static u32 mk_config2(', 'static int hevc_d_h265_setup('))


def trace(clip):
    """[(nal title, [(bit position, name, value)])] in stream order."""
    log = subprocess.run(['ffmpeg', '-hide_banner', '-i', clip, '-c', 'copy', '-bsf:v', 'trace_headers',
                          '-f', 'null', '-'], capture_output=True, text=True, check=True).stderr
    units, started = [], False
    for line in log.splitlines():
        m = re.match(r'\[trace_headers @ [^]]*\] (.*)', line)
        if not m:
            continue
        body = m.group(1)
        if body.startswith('Packet:'):
            started = True # what precedes the first packet repeats the parameter sets
            continue
        f = re.match(r'(\d+)\s+(\S+)\s+([01]*)\s*=\s*(-?\d+)$', body.strip())
        if f:
            if started:
                units[-1][1].append((int(f.group(1)), f.group(2), int(f.group(4)), len(f.group(3))))
        elif started:
            units.append((body.strip(), []))
    return units


def nal_units(data):
    starts = [m.end() for m in re.finditer(b'\x00\x00\x01', data)]
    for i, a in enumerate(starts):
        b = starts[i + 1] - 3 if i + 1 < len(starts) else len(data)
        while b > a and data[b - 1] == 0:
            b -= 1
        yield data[a:b]


def raw_offset(nal, rbsp_offset):
    """Offset in the NAL, emulation prevention bytes included, of RBSP byte rbsp_offset."""
    zeros = seen = 0
    for i, byte in enumerate(nal):
        if zeros >= 2 and byte == 3:
            zeros = 0
            continue
        if seen == rbsp_offset:
            return i
        seen += 1
        zeros = zeros + 1 if byte == 0 else 0
    raise ValueError('offset past the end')


def fields(unit):
    return {name: value for _, name, value, _ in unit}


def arr(f, name, n):
    return [f.get(f'{name}[{i}]', 0) for i in range(n)]


def cinit(values):
    return '{' + ', '.join(cinit(v) if isinstance(v, list) else str(v) for v in values) + '}'


def struct_init(d):
    return '{ ' + ', '.join(f'.{k} = {cinit(v) if isinstance(v, list) else v}' for k, v in d.items()) + ' }'


def rps(f):
    """Short-term reference picture set as [(delta poc, used)]: negative ones first."""
    if f.get('inter_ref_pic_set_prediction_flag'):
        raise NotImplementedError('predicted reference picture sets')
    out, d = [], 0
    for i in range(f.get('num_negative_pics', 0)):
        d -= f[f'delta_poc_s0_minus1[{i}]'] + 1
        out.append((d, f[f'used_by_curr_pic_s0_flag[{i}]']))
    d = 0
    for i in range(f.get('num_positive_pics', 0)):
        d += f[f'delta_poc_s1_minus1[{i}]'] + 1
        out.append((d, f[f'used_by_curr_pic_s1_flag[{i}]']))
    return out


def sps_struct(f):
    flags = 0
    for bit, name in enumerate(['separate_colour_plane_flag', 'scaling_list_enabled_flag', 'amp_enabled_flag',
                                'sample_adaptive_offset_enabled_flag', 'pcm_enabled_flag',
                                'pcm_loop_filter_disabled_flag', 'long_term_ref_pics_present_flag',
                                'sps_temporal_mvp_enabled_flag', 'strong_intra_smoothing_enabled_flag']):
        flags |= f.get(name, 0) << bit
    if f.get('scaling_list_enabled_flag') or f.get('long_term_ref_pics_present_flag') or f.get('pcm_enabled_flag'):
        raise NotImplementedError('scaling lists, long-term references and PCM are not handled')
    names = ['pic_width_in_luma_samples', 'pic_height_in_luma_samples', 'bit_depth_luma_minus8',
             'bit_depth_chroma_minus8', 'log2_max_pic_order_cnt_lsb_minus4',
             'log2_min_luma_coding_block_size_minus3', 'log2_diff_max_min_luma_coding_block_size',
             'log2_min_luma_transform_block_size_minus2', 'log2_diff_max_min_luma_transform_block_size',
             'max_transform_hierarchy_depth_inter', 'max_transform_hierarchy_depth_intra',
             'num_short_term_ref_pic_sets', 'chroma_format_idc', 'sps_max_sub_layers_minus1']
    d = {n: f.get(n, 0) for n in names}
    d['sps_max_dec_pic_buffering_minus1'] = f.get(f"sps_max_dec_pic_buffering_minus1[{d['sps_max_sub_layers_minus1']}]", 0)
    d['flags'] = flags
    return d


def pps_struct(f):
    bits = {0: 'dependent_slice_segments_enabled_flag', 1: 'output_flag_present_flag',
            2: 'sign_data_hiding_enabled_flag', 3: 'cabac_init_present_flag', 4: 'constrained_intra_pred_flag',
            5: 'transform_skip_enabled_flag', 6: 'cu_qp_delta_enabled_flag',
            7: 'pps_slice_chroma_qp_offsets_present_flag', 8: 'weighted_pred_flag', 9: 'weighted_bipred_flag',
            10: 'transquant_bypass_enabled_flag', 11: 'tiles_enabled_flag', 12: 'entropy_coding_sync_enabled_flag',
            13: 'loop_filter_across_tiles_enabled_flag', 14: 'pps_loop_filter_across_slices_enabled_flag',
            15: 'deblocking_filter_override_enabled_flag', 16: 'pps_deblocking_filter_disabled_flag',
            17: 'lists_modification_present_flag'}
    if f.get('tiles_enabled_flag') or f.get('lists_modification_present_flag'):
        raise NotImplementedError('tiles and list modification are not handled')
    names = ['num_extra_slice_header_bits', 'num_ref_idx_l0_default_active_minus1',
             'num_ref_idx_l1_default_active_minus1', 'init_qp_minus26', 'diff_cu_qp_delta_depth',
             'pps_cb_qp_offset', 'pps_cr_qp_offset', 'pps_beta_offset_div2', 'pps_tc_offset_div2',
             'log2_parallel_merge_level_minus2']
    d = {n: f.get(n, 0) for n in names}
    d['flags'] = sum(f.get(name, 0) << bit for bit, name in bits.items())
    return d


def weights(f, lists):
    w = {'luma_log2_weight_denom': f.get('luma_log2_weight_denom', 0),
         'delta_chroma_log2_weight_denom': f.get('delta_chroma_log2_weight_denom', 0)}
    denom = w['luma_log2_weight_denom'] + w['delta_chroma_log2_weight_denom']
    for l, n in enumerate(lists):
        w[f'delta_luma_weight_l{l}'] = arr(f, f'delta_luma_weight_l{l}', 16)
        w[f'luma_offset_l{l}'] = arr(f, f'luma_offset_l{l}', 16)
        dw = [[f.get(f'delta_chroma_weight_l{l}[{i}][{j}]', 0) for j in range(2)] for i in range(16)]
        off = [[0, 0] for _ in range(16)]
        for i in range(n):
            if not f.get(f'chroma_weight_l{l}_flag[{i}]'):
                continue
            for j in range(2):
                weight = (1 << denom) + dw[i][j]
                delta = f.get(f'chroma_offset_l{l}[{i}][{j}]', 0) # ffmpeg's name for delta_chroma_offset
                off[i][j] = max(-128, min(127, delta - ((128 * weight) >> denom) + 128))
        w[f'delta_chroma_weight_l{l}'] = dw
        w[f'chroma_offset_l{l}'] = off
    return w


def main(linux, clip, out_path):
    data = Path(clip).read_bytes()
    units = [u for u in trace(clip) if u[1]]
    raw = [n for n in nal_units(data)]
    # Pair each traced unit with its bytes by type; parameter sets may also appear as extradata.
    slices_raw = [n for n in raw if ((n[0] >> 1) & 63) < 32]
    sps_f = pps_f = None
    pictures, si = [], 0
    for title, unit in units:
        f = fields(unit)
        kind = f.get('nal_unit_type')
        if kind == 33:
            sps_f = f
        elif kind == 34:
            pps_f = f
        elif kind is not None and kind < 32:
            nal = slices_raw[si]
            si += 1
            assert (nal[0] >> 1) & 63 == kind, 'trace and stream disagree'
            if f.get('first_slice_segment_in_pic_flag'):
                pictures.append([])
            pictures[-1].append((unit, f, nal))
    # Parameter sets live in extradata when the first packet starts at a slice.
    if sps_f is None or pps_f is None:
        raise SystemExit('no parameter sets traced')

    sps, pps = sps_struct(sps_f), pps_struct(pps_f)
    width, height = sps['pic_width_in_luma_samples'], sps['pic_height_in_luma_samples']
    aligned_w, aligned_h = (width + 127) & ~127, (height + 7) & ~7
    yuv = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', clip, '-f', 'rawvideo',
                          '-pix_fmt', 'yuv420p', '-'], capture_output=True, check=True).stdout
    size = width * height * 3 // 2
    expected = [hashlib.md5(yuv[i:i + size]).digest() for i in range(0, len(yuv), size)]
    assert len(expected) == len(pictures), (len(expected), len(pictures))

    sps_sets = []
    if sps['num_short_term_ref_pic_sets']:
        raise NotImplementedError('reference picture sets in the SPS')

    tmp = Path(tempfile.mkdtemp())
    (tmp / 'extracted.h').write_text(extract(Path(linux)))
    (tmp / 'include/linux').mkdir(parents=True)
    (tmp / 'include/linux/v4l2-controls.h').write_text((Path(linux) / 'include/uapi/linux/v4l2-controls.h').read_text())

    max_lsb = 1 << (sps['log2_max_pic_order_cnt_lsb_minus4'] + 4)
    prev_lsb = prev_msb = 0
    dpb = {}  # poc -> slot
    jobs, order, gop, gop_base = [], [], 0, 0
    for index, picture in enumerate(pictures):
        unit0, f0, _ = picture[0]
        kind = f0['nal_unit_type']
        idr = kind in (19, 20)
        lsb = 0 if idr else f0['slice_pic_order_cnt_lsb']
        if idr:
            prev_lsb = prev_msb = 0
            dpb = {}
            if index:
                gop += 1
        msb = prev_msb
        if not idr:
            if lsb < prev_lsb and prev_lsb - lsb >= max_lsb // 2:
                msb = prev_msb + max_lsb
            elif lsb > prev_lsb and lsb - prev_lsb > max_lsb // 2:
                msb = prev_msb - max_lsb
        poc = msb + lsb
        if int(f0['nuh_temporal_id_plus1']) == 1 and not (6 <= kind <= 9) and not (kind < 16 and kind % 2 == 0):
            prev_lsb, prev_msb = lsb, msb

        refs = [] if idr else [(poc + d, used) for d, used in rps(f0)]
        keep = {p for p, _ in refs}
        dpb = {p: s for p, s in dpb.items() if p in keep}
        dst = next(s for s in range(17) if s not in dpb.values())
        entries = [p for p, _ in refs]  # dpb[] as handed to the hardware logic
        before = [i for i, (p, u) in enumerate(refs) if u and p < poc]
        after = [i for i, (p, u) in enumerate(refs) if u and p > poc]
        ref_slot = [dpb.get(p, dst) for p in entries]
        ref_slot += [ref_slot[-1] if ref_slot else dst] * (16 - len(ref_slot))

        slice_inits, bitstream = [], b''
        for unit, f, nal in picture:
            last = max(range(len(unit)), key=lambda i: unit[i][0])
            end_bit = unit[last][0] + unit[last][3]
            header = raw_offset(nal, (end_bit + 7) // 8)
            stype = f['slice_type'] if 'slice_type' in f else f0['slice_type']
            nref = [0, 0]
            if stype != 2:
                override = f.get('num_ref_idx_active_override_flag', 0)
                nref[0] = 1 + (f['num_ref_idx_l0_active_minus1'] if override else pps['num_ref_idx_l0_default_active_minus1'])
                if stype == 0:
                    nref[1] = 1 + (f['num_ref_idx_l1_active_minus1'] if override else pps['num_ref_idx_l1_default_active_minus1'])
            lists = []
            for l, n in enumerate(nref):
                base = (before + after) if l == 0 else (after + before)
                lists.append([base[i % len(base)] for i in range(n)] + [0] * (16 - n) if n else [0] * 16)
            pf = pps['flags']
            disabled = f.get('slice_deblocking_filter_disabled_flag', (pf >> 16) & 1)
            across = f.get('slice_loop_filter_across_slices_enabled_flag', (pf >> 14) & 1)
            flags = (f.get('slice_sao_luma_flag', 0) | f.get('slice_sao_chroma_flag', 0) << 1
                     | f.get('slice_temporal_mvp_enabled_flag', 0) << 2 | f.get('mvd_l1_zero_flag', 0) << 3
                     | f.get('cabac_init_flag', 0) << 4 | f.get('collocated_from_l0_flag', 1) << 5
                     | disabled << 7 | across << 8 | f.get('dependent_slice_segment_flag', 0) << 9)
            sh = {'bit_size': 8 * (len(nal) - header), 'data_byte_offset': len(bitstream) + header,
                  'nal_unit_type': kind, 'nuh_temporal_id_plus1': f['nuh_temporal_id_plus1'],
                  'slice_type': stype, 'slice_pic_order_cnt': poc,
                  'num_ref_idx_l0_active_minus1': max(nref[0] - 1, 0),
                  'num_ref_idx_l1_active_minus1': max(nref[1] - 1, 0),
                  'collocated_ref_idx': f.get('collocated_ref_idx', 0),
                  'five_minus_max_num_merge_cand': f.get('five_minus_max_num_merge_cand', 0),
                  'slice_qp_delta': f.get('slice_qp_delta', 0),
                  'slice_cb_qp_offset': f.get('slice_cb_qp_offset', 0),
                  'slice_cr_qp_offset': f.get('slice_cr_qp_offset', 0),
                  'slice_beta_offset_div2': f.get('slice_beta_offset_div2', pps['pps_beta_offset_div2']),
                  'slice_tc_offset_div2': f.get('slice_tc_offset_div2', pps['pps_tc_offset_div2']),
                  'slice_segment_addr': f.get('slice_segment_address', 0),
                  'ref_idx_l0': lists[0], 'ref_idx_l1': lists[1], 'flags': flags}
            text = struct_init(sh)[:-2] + ', .pred_weight_table = ' + struct_init(weights(f, nref)) + ' }'
            slice_inits.append(text)
            bitstream += nal

        dpb_init = ', '.join(f'[{i}] = {{ .pic_order_cnt_val = {p} }}' for i, p in enumerate(entries))
        (tmp / 'frame.h').write_text(
            f'static const struct v4l2_ctrl_hevc_sps sps = {struct_init(sps)};\n'
            f'static const struct v4l2_ctrl_hevc_pps pps = {struct_init(pps)};\n'
            f'static const struct v4l2_ctrl_hevc_decode_params dec = {{ .num_active_dpb_entries = {len(entries)}'
            + (f', .dpb = {{ {dpb_init} }}' if entries else '') + ' };\n'
            'static const struct v4l2_ctrl_hevc_slice_params slices[] = {\n' + ',\n'.join(slice_inits) + '\n};\n'
            f'static const unsigned int dst_slot = {dst}, ref_slot[16] = {cinit(ref_slot)};\n'
            f'static const unsigned char bitstream[] = {cinit(list(bitstream))};\n')
        source = tmp / 'gen.c'
        source.write_text((HERE / 'gen.c').read_text().replace('"shim.h"', f'"{HERE}/shim.h"')
                          .replace('"../pi5hevc_ioctl.h"', f'"{HERE.parent}/pi5hevc_ioctl.h"'))
        subprocess.run(['gcc', '-O1', '-w', '-DCTL_CODE(a,b,c,d)=0', f'-I{tmp}/include', f'-I{tmp}', str(source),
                        '-o', str(tmp / 'gen')], check=True)
        subprocess.run([str(tmp / 'gen'), str(tmp / 'frame.bin')], check=True)
        dpb[poc] = dst
        jobs.append((gop, poc, (tmp / 'frame.bin').read_bytes()))

    # ffmpeg writes pictures in output order: by GOP, then picture order count.
    rank = {key: i for i, key in enumerate(sorted((g, p) for g, p, _ in jobs))}
    with open(out_path, 'wb') as out:
        out.write(struct.pack('<6I', 0x314A5648, len(jobs), aligned_w, aligned_h, width, height))
        for g, poc, blob in jobs:
            out.write(struct.pack('<Ii16s', len(blob), poc, expected[rank[(g, poc)]]) + blob)
    print(f'{out_path}: {len(jobs)} frames {width}x{height}, {Path(out_path).stat().st_size} bytes')


if __name__ == '__main__':
    main(*sys.argv[1:4])
