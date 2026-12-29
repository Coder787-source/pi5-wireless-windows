/* SPDX-License-Identifier: GPL-2.0 */
/* Turns an H.265 Annex B stream into decoder jobs and pictures in output order. */
#pragma once
#include <stddef.h>

typedef struct H265DEC H265DEC;

typedef struct H265_FORMAT {
    unsigned int width, height;               /* buffers: multiples of 128 (96 if 10-bit) and 8 */
    unsigned int bit_depth;                   /* 8 or 10 */
    unsigned int slots;                       /* pictures that must be held at once */
    unsigned int picture_width, picture_height, left, top; /* the part to show */
} H265_FORMAT;

/* All return 0 on success. */
typedef struct H265DEC_CALLBACKS {
    /* A new sequence: everything from the old one has been output. */
    int (*format)(void *context, const H265_FORMAT *format);
    /* job: PI5HEVC_DECODE_IN followed by its commands and bitstream. */
    int (*decode)(void *context, const void *job, size_t bytes);
    /* Take the picture in this slot now: the next decode may overwrite it. */
    int (*output)(void *context, unsigned int slot, long long time);
} H265DEC_CALLBACKS;

H265DEC *h265dec_new(const H265DEC_CALLBACKS *callbacks, void *context);
void h265dec_free(H265DEC *d);
/* Feed whole pictures: every picture that starts in data must also end in it. */
int h265dec_decode(H265DEC *d, const unsigned char *data, size_t size, long long time);
/* Output everything still held (end of stream). */
int h265dec_drain(H265DEC *d);
/* Drop everything held and wait for a picture that can be started from (a seek). */
void h265dec_flush(H265DEC *d);
