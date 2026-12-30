/* SPDX-License-Identifier: GPL-2.0 */
#ifndef PI5HEVC_DECODE_H
#define PI5HEVC_DECODE_H

typedef struct BUF { PUCHAR Va; ULONG64 Pa; SIZE_T Size; MEMORY_CACHING_TYPE Cache; } BUF;
typedef struct SLOT { BUF Luma, Chroma, Mv; BOOLEAN Valid, HasMv; } SLOT;

/* One per device: the hardware and the scratch memory only one picture uses at a time. */
typedef struct DECODER {
    PUCHAR Hevc, Intc; /* mapped registers */
    SIZE_T HevcLength, IntcLength;
    BUF Command, Bits, Pu, Coeff;
    PDEVICE_OBJECT DeviceObject; /* for work items */
    LONG volatile Sessions;
    BOOLEAN ClockStale; /* switch the clock on before the next picture */
    BOOLEAN Wedged;     /* the hardware stopped answering: its memory must stay allocated */
} DECODER;

/* One per open handle: its pictures. */
typedef struct SESSION {
    ULONG Width, Height; /* 0: none */
    ULONG Slots;         /* the first this many have buffers */
    ULONG Depth;         /* 8 or 10 bits */
    ULONG RowBytes;      /* 128 for each column */
    SLOT Slot[PI5HEVC_SLOTS];
} SESSION;

NTSTATUS DecodeSession(DECODER *decoder, SESSION *session, const PI5HEVC_SESSION_IN *in);
NTSTATUS DecodeFrame(DECODER *decoder, SESSION *session, const VOID *input, SIZE_T length, PI5HEVC_DECODE_OUT *out);
NTSTATUS DecodeRead(DECODER *decoder, SESSION *session, ULONG slot, PUCHAR output, SIZE_T length);
NTSTATUS DecodeReadNv12(DECODER *decoder, SESSION *session, const PI5HEVC_NV12_IN *in, PUCHAR output, SIZE_T length);
VOID DecodeSessionFree(DECODER *decoder, SESSION *session);
VOID DecodeFree(DECODER *decoder);
ULONG DecodeReserve(DECODER *decoder, ULONG slots);

#endif
