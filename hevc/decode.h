/* SPDX-License-Identifier: GPL-2.0 */
#ifndef PI5HEVC_DECODE_H
#define PI5HEVC_DECODE_H

typedef struct BUF { PUCHAR Va; ULONG64 Pa; SIZE_T Size; } BUF;
typedef struct SLOT { BUF Luma, Chroma, Mv; BOOLEAN Valid, HasMv; } SLOT;

typedef struct DECODER {
    PUCHAR Hevc, Intc; /* mapped registers */
    SIZE_T HevcLength, IntcLength;
    ULONG Width, Height; /* 0: no session */
    BUF Command, Bits, Pu, Coeff;
    SLOT Slot[PI5HEVC_SLOTS];
    BOOLEAN Wedged; /* the hardware stopped answering: its buffers must stay allocated */
} DECODER;

NTSTATUS DecodeSession(DECODER *decoder, const PI5HEVC_SESSION_IN *in);
NTSTATUS DecodeFrame(DECODER *decoder, const VOID *input, SIZE_T length, PI5HEVC_DECODE_OUT *out);
NTSTATUS DecodeRead(DECODER *decoder, ULONG slot, PUCHAR output, SIZE_T length);
VOID DecodeFree(DECODER *decoder);

#endif
