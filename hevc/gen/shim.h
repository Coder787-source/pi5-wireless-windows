/* SPDX-License-Identifier: GPL-2.0 */
/* Just enough of the kernel to compile hevc_d's command builder in user space. */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/types.h>
#include <linux/v4l2-controls.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int32_t s32; typedef uint64_t dma_addr_t;
#define BIT(n) (1U << (n))
#undef min /* MSVC's stdlib.h has its own */
#undef max
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define clamp(v, lo, hi) min(max(v, lo), hi)
#define DIV_ROUND_UP_POW2(n, d) (((n) + (d) - 1) / (d))
#define ALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define WRITE_ONCE(x, v) ((x) = (v))
#define kzalloc_obj(x) calloc(1, sizeof(x))
#define kmalloc_objs(x, n) calloc((n), sizeof(x))
#define kfree(p) free(p)
#define v4l2_err(dev, ...) fprintf(stderr, __VA_ARGS__)
#define hevc_d_dbg(level, dev, ...) do { } while (0)
#define VC_ADDR(x) ((u32)((x) >> 6))

#define RPI_SPS0 0
#define RPI_SPS1 4
#define RPI_PPS 8
#define RPI_SLICE 12
#define RPI_TILESTART 16
#define RPI_TILEEND 20
#define RPI_SLICESTART 24
#define RPI_MODE 28
#define RPI_QP 48
#define RPI_CONTROL 52
#define RPI_STATUS 56
#define RPI_BFBASE 64
#define RPI_BFNUM 68
#define RPI_BFCONTROL 72
#define RPI_SLICECMDS 96
#define RPI_BEGINTILEEND 100
#define RPI_TRANSFER 104

struct v4l2_device { int unused; };
struct hevc_d_dev { struct v4l2_device v4l2_dev; };
struct hevc_d_hwbuf { size_t size; u8 *ptr; dma_addr_t addr; unsigned long attrs; };
struct hevc_d_hw_irq_ent { int unused; };
struct hevc_d_q_aux;
struct hevc_d_ctx {
    struct hevc_d_dev *dev;
    struct { u32 width, height; } dst_fmt;
    unsigned int colmv_stride, colmv_picsize;
    struct hevc_d_q_aux *aux_free, *aux_ents[32];
};
struct vb2_v4l2_buffer;
struct media_request;
struct hevc_d_run { struct { const struct v4l2_ctrl_hevc_scaling_matrix *scaling_matrix; } h265; };

#define DMA_ATTR_FORCE_CONTIGUOUS 0
#define DMA_ATTR_NO_KERNEL_MAPPING 0
static int hwbuf_alloc(struct hevc_d_dev *dev, struct hevc_d_hwbuf *b, size_t size, unsigned long attrs)
{ (void)dev; (void)attrs; b->size = size; b->ptr = calloc(1, size); b->addr = 0; return b->ptr ? 0 : -ENOMEM; }
static void hwbuf_free(struct hevc_d_dev *dev, struct hevc_d_hwbuf *b) { (void)dev; free(b->ptr); b->ptr = NULL; b->size = 0; }
static int hwbuf_realloc_copy(struct hevc_d_dev *dev, struct hevc_d_hwbuf *b, size_t size)
{
    u8 *p;
    (void)dev;
    if (size <= b->size) return 0;
    p = realloc(b->ptr, size);
    if (!p) return -ENOMEM;
    b->ptr = p; b->size = size;
    return 0;
}
static size_t roundup_pow_of_two(size_t n) { size_t p = 1; while (p < n) p <<= 1; return p; }
