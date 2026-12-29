/* SPDX-License-Identifier: GPL-2.0 */
/* The checks that make a command list safe to hand to hardware that has no IOMMU in front of
 * it: only registers that hold no address, and picture geometry that stays inside the picture
 * the output buffers were sized for. Included by the driver and by the tests. */
#ifndef PI5HEVC_VALIDATE_H
#define PI5HEVC_VALIDATE_H

typedef struct PI5HEVC_GEOMETRY {
    unsigned int width, height; /* of the picture, in pixels */
    unsigned int log2Ctb;       /* 0 until the first sequence register */
    unsigned int depth;         /* 10, or 8 (also when 0): what the buffers were made for */
} PI5HEVC_GEOMETRY;

static __inline int Pi5HevcPosition(const PI5HEVC_GEOMETRY *g, unsigned int x, unsigned int y)
{
    unsigned int ctb;
    if (!g->log2Ctb) return 0;
    ctb = 1u << g->log2Ctb;
    return x < (g->width + ctb - 1) / ctb && y < (g->height + ctb - 1) / ctb;
}

/* 1 if register r may be given value. BFBASE, BFNUM and BFCONTROL are checked by the caller. */
static __inline int Pi5HevcRegisterOk(PI5HEVC_GEOMETRY *g, unsigned int r, unsigned int value)
{
    if (r & 3) return 0;
    switch (r) {
    case 0: { /* SPS0: block sizes and bit depths */
        const unsigned int log2Ctb = (value >> 4) & 15;
        if (log2Ctb < 4 || log2Ctb > 6 || (value & 15) > log2Ctb || ((value >> 16) & 0xFF) != (g->depth == 10 ? 0xAAu : 0x88u)) return 0;
        if (g->log2Ctb && g->log2Ctb != log2Ctb) return 0;
        g->log2Ctb = log2Ctb;
        return 1;
    }
    case 4: /* SPS1: 4:2:0 only */
        return ((value >> 16) & 3) == 1;
    case 12: /* SLICE: size of the last block of a tile */
        return g->log2Ctb && ((value >> 17) & 0x7F) <= (1u << g->log2Ctb) &&
               ((value >> 24) & 0x7F) <= (1u << g->log2Ctb);
    case 16: case 20: case 24: case 52: case 100: /* tile, slice and block positions */
        return Pi5HevcPosition(g, value & 0xFFFF, value >> 16);
    case 56: /* STATUS */
        return Pi5HevcPosition(g, (value >> 5) & 0x1FFF, value >> 18);
    case 8: case 28: case 48: case 64: case 68: case 72: case 96: case 104:
        return 1;
    default:
        /* Probability table, scaling factors, slice messages: data, not addresses. */
        return (r >= 0x1000 && r < 0x1100) || (r >= 0x2000 && r < 0x3000) || (r >= 0x4000 && r < 0x5000);
    }
}

#endif
