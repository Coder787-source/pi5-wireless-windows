// SPDX-License-Identifier: GPL-2.0
// Runs one frame through the BCM2712 HEVC decoder. The register programming follows Linux's
// hevc_d (Copyright (C) Raspberry Pi Ltd); the command list is built in user mode.
//
// There is no IOMMU in the way, so every address the hardware sees is chosen here: user mode
// supplies only register values from a fixed list, and offsets into the bitstream.
#include <ntddk.h>
#include <wdf.h>
#include <intrin.h>
#include "pi5hevc_ioctl.h"
#include "decode.h"

#define RPI_BFBASE 64
#define RPI_BFNUM 68
#define RPI_BFCONTROL 72
#define RPI_STATUS 56
#define RPI_PUWBASE 80
#define RPI_PUWSTRIDE 84
#define RPI_COEFFWBASE 88
#define RPI_COEFFWSTRIDE 92
#define RPI_CFBASE 108
#define RPI_CFNUM 112
#define RPI_CFSTATUS 116
#define RPI_PURBASE 0x8000
#define RPI_PURSTRIDE 0x8004
#define RPI_COEFFRBASE 0x8008
#define RPI_COEFFRSTRIDE 0x800C
#define RPI_NUMROWS 0x8010
#define RPI_CONFIG2 0x8014
#define RPI_OUTYBASE 0x8018
#define RPI_OUTYSTRIDE 0x801C
#define RPI_OUTCBASE 0x8020
#define RPI_OUTCSTRIDE 0x8024
#define RPI_FRAMESIZE 0x802C
#define RPI_MVBASE 0x8030
#define RPI_MVSTRIDE 0x8034
#define RPI_COLBASE 0x8038
#define RPI_COLSTRIDE 0x803C
#define RPI_CURRPOC 0x8040
#define RPI_REFYBASE0 0x9000

#define STATUS_PU_FULL 16
#define STATUS_COEFF_FULL 8

#define IRQ_PHASE1 0x01u
#define IRQ_PHASE2 0x10u
#define IRQ_ENABLES 0x44u
#define IRQ_KEEP (~((0xffu << 12) | (1u << 11)))

#define BITS_ALLOC (2 * (SIZE_T)PI5HEVC_MAX_BITSTREAM)
#define WORK_LIMIT (32 * 1024 * 1024)
#define TIMEOUT_US 1000000
#define LARGER(a, b) ((SIZE_T)(a) > (SIZE_T)(b) ? (SIZE_T)(a) : (SIZE_T)(b))

static NTSTATUS Allocate(BUF *buffer, SIZE_T size)
{
    PHYSICAL_ADDRESS low, high, boundary;
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFFLL; /* 36 bits */
    boundary.QuadPart = 0;
    size = ROUND_TO_PAGES(size);
    buffer->Va = MmAllocateContiguousMemorySpecifyCache(size, low, high, boundary, MmWriteCombined);
    if (buffer->Va == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(buffer->Va, size);
    buffer->Pa = (ULONG64)MmGetPhysicalAddress(buffer->Va).QuadPart;
    buffer->Size = size;
    return STATUS_SUCCESS;
}

static VOID Release(BUF *buffer)
{
    if (buffer->Va != NULL) MmFreeContiguousMemorySpecifyCache(buffer->Va, buffer->Size, MmWriteCombined);
    RtlZeroMemory(buffer, sizeof(*buffer));
}

VOID DecodeFree(DECODER *d)
{
    ULONG i;
    d->Width = d->Height = 0;
    /* A wedged decoder may still be writing: leak rather than hand its memory to someone else. */
    if (d->Wedged) return;
    Release(&d->Command);
    Release(&d->Bits);
    Release(&d->Pu);
    Release(&d->Coeff);
    for (i = 0; i < PI5HEVC_SLOTS; ++i) {
        Release(&d->Slot[i].Luma);
        Release(&d->Slot[i].Chroma);
        Release(&d->Slot[i].Mv);
        d->Slot[i].Valid = d->Slot[i].HasMv = FALSE;
    }
}

NTSTATUS DecodeSession(DECODER *d, const PI5HEVC_SESSION_IN *in)
{
    ULONG i, width = in->Width, height = in->Height;
    SIZE_T luma, mv;
    NTSTATUS status;

    if (d->Wedged) return STATUS_DEVICE_NOT_READY;
    if (width < 128 || width > PI5HEVC_MAX_WIDTH || (width & 127) ||
        height < 64 || height > PI5HEVC_MAX_HEIGHT || (height & 7)) return STATUS_INVALID_PARAMETER;
    DecodeFree(d);
    luma = (SIZE_T)width * height;
    mv = (SIZE_T)width * (ALIGN_UP_BY(height, 64) >> 4);
    status = Allocate(&d->Command, PI5HEVC_MAX_COMMANDS * sizeof(ULONG64));
    if (NT_SUCCESS(status)) status = Allocate(&d->Bits, BITS_ALLOC);
    if (NT_SUCCESS(status)) status = Allocate(&d->Pu, LARGER(luma, 2 * 1024 * 1024));
    if (NT_SUCCESS(status)) status = Allocate(&d->Coeff, LARGER(luma * 2, 4 * 1024 * 1024));
    /* The hardware works in blocks of up to 64 rows: leave that much slack. */
    for (i = 0; i < PI5HEVC_SLOTS && NT_SUCCESS(status); ++i) {
        status = Allocate(&d->Slot[i].Luma, luma + (SIZE_T)width * 64);
        if (NT_SUCCESS(status)) status = Allocate(&d->Slot[i].Chroma, luma / 2 + (SIZE_T)width * 32);
        if (NT_SUCCESS(status)) status = Allocate(&d->Slot[i].Mv, mv);
    }
    if (!NT_SUCCESS(status)) {
        DecodeFree(d);
        return status;
    }
    d->Width = width;
    d->Height = height;
    return STATUS_SUCCESS;
}

static VOID Write(DECODER *d, ULONG offset, ULONG value) { WRITE_REGISTER_ULONG((PULONG)(d->Hevc + offset), value); }
static VOID WriteAddress(DECODER *d, ULONG offset, ULONG64 address) { Write(d, offset, (ULONG)(address >> 6)); }
static VOID WriteLength(DECODER *d, ULONG offset, SIZE_T length) { Write(d, offset, (ULONG)((length + 63) >> 6)); }
static ULONG Read(DECODER *d, ULONG offset) { return READ_REGISTER_ULONG((PULONG)(d->Hevc + offset)); }

/* Enables must be set for the status bits to latch; writing a status bit back clears it. */
static VOID ClearInterrupts(DECODER *d)
{
    ULONG value = READ_REGISTER_ULONG((PULONG)d->Intc);
    WRITE_REGISTER_ULONG((PULONG)d->Intc, (value & IRQ_KEEP) | IRQ_ENABLES);
}

/* The interrupt line is left unconnected: poll the latched status instead. */
static BOOLEAN WaitFor(DECODER *d, ULONG bit, unsigned int *microseconds)
{
    LARGE_INTEGER frequency, start = KeQueryPerformanceCounter(&frequency), now, pause;
    ULONG64 elapsed;
    pause.QuadPart = -10000; /* 1 ms */
    for (;;) {
        ULONG value = READ_REGISTER_ULONG((PULONG)d->Intc);
        now = KeQueryPerformanceCounter(NULL);
        elapsed = (ULONG64)(now.QuadPart - start.QuadPart) * 1000000 / (ULONG64)frequency.QuadPart;
        *microseconds = (unsigned int)elapsed;
        if (value & bit) {
            WRITE_REGISTER_ULONG((PULONG)d->Intc, value & IRQ_KEEP);
            return TRUE;
        }
        if (elapsed > TIMEOUT_US) return FALSE;
        if (elapsed < 30000) KeStallExecutionProcessor(5);
        else (VOID)KeDelayExecutionThread(KernelMode, FALSE, &pause);
    }
}

static BOOLEAN AllowedRegister(ULONG r)
{
    static const ULONG single[] = { 0, 4, 8, 12, 16, 20, 24, 28, 48, 52, 56, 64, 68, 72, 96, 100, 104 };
    ULONG i;
    if (r & 3) return FALSE;
    for (i = 0; i < RTL_NUMBER_OF(single); ++i)
        if (r == single[i]) return TRUE;
    /* Probability table, scaling factors, slice messages. None of them holds an address. */
    return (r >= 0x1000 && r < 0x1100) || (r >= 0x2000 && r < 0x3000) || (r >= 0x4000 && r < 0x5000);
}

static NTSTATUS LoadCommands(DECODER *d, const PI5HEVC_DECODE_IN *in, const ULONG64 *commands)
{
    PULONG64 out = (PULONG64)d->Command.Va;
    BOOLEAN haveBase = FALSE;
    ULONG i;
    for (i = 0; i < in->CommandCount; ++i) {
        ULONG r = (ULONG)commands[i], value = (ULONG)(commands[i] >> 32);
        if (!AllowedRegister(r)) return STATUS_INVALID_PARAMETER;
        if (r == RPI_BFBASE) {
            if (value > in->BitstreamBytes / 64) return STATUS_INVALID_PARAMETER;
            value += (ULONG)(d->Bits.Pa >> 6);
            haveBase = TRUE;
        } else if (r == RPI_BFNUM || r == RPI_BFCONTROL) {
            if (!haveBase) return STATUS_INVALID_PARAMETER;
            if (r == RPI_BFNUM && value > in->BitstreamBytes) return STATUS_INVALID_PARAMETER;
        }
        out[i] = r | ((ULONG64)value << 32);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS Grow(BUF *buffer)
{
    SIZE_T size = buffer->Size * 2;
    if (size > (SIZE_T)WORK_LIMIT) return STATUS_INSUFFICIENT_RESOURCES;
    Release(buffer);
    return Allocate(buffer, size);
}

/* Phase 1: entropy decode the bitstream into the two intermediate streams. */
static NTSTATUS Phase1(DECODER *d, const PI5HEVC_DECODE_IN *in, PI5HEVC_DECODE_OUT *out)
{
    ULONG attempt;
    out->Stage = 1;
    for (attempt = 0; attempt < 6; ++attempt) {
        SIZE_T pu, coeff;
        ULONG full;
        NTSTATUS status;

        if (d->Pu.Va == NULL || d->Coeff.Va == NULL) return STATUS_INSUFFICIENT_RESOURCES;
        pu = ALIGN_DOWN_BY(d->Pu.Size / in->HeightInCtbs, 64);
        coeff = ALIGN_DOWN_BY(d->Coeff.Size / in->HeightInCtbs, 64);
        ClearInterrupts(d);
        WriteAddress(d, RPI_PUWBASE, d->Pu.Pa);
        WriteLength(d, RPI_PUWSTRIDE, pu);
        WriteAddress(d, RPI_COEFFWBASE, d->Coeff.Pa);
        WriteLength(d, RPI_COEFFWSTRIDE, coeff);
        Write(d, RPI_CFNUM, in->CommandCount);
        __dsb(_ARM64_BARRIER_SY);
        WriteAddress(d, RPI_CFBASE, d->Command.Pa); /* starts the hardware */

        if (!WaitFor(d, IRQ_PHASE1, &out->Phase1Us)) out->TimedOut = 1;
        out->CfStatus = Read(d, RPI_CFSTATUS);
        out->CfNum = Read(d, RPI_CFNUM);
        out->Status = Read(d, RPI_STATUS);
        if (out->TimedOut) {
            d->Wedged = TRUE;
            return STATUS_IO_TIMEOUT;
        }
        if (out->CfStatus == out->CfNum) return STATUS_SUCCESS;
        full = out->Status & (STATUS_PU_FULL | STATUS_COEFF_FULL);
        if (!full) return STATUS_DEVICE_DATA_ERROR;
        if (full & STATUS_PU_FULL) {
            status = Grow(&d->Pu);
            if (!NT_SUCCESS(status)) return status;
        }
        if (full & STATUS_COEFF_FULL) {
            status = Grow(&d->Coeff);
            if (!NT_SUCCESS(status)) return status;
        }
    }
    return STATUS_DEVICE_DATA_ERROR;
}

/* Phase 2: reconstruct the picture. */
static NTSTATUS Phase2(DECODER *d, const PI5HEVC_DECODE_IN *in, PI5HEVC_DECODE_OUT *out)
{
    SLOT *current = &d->Slot[in->DstSlot];
    SIZE_T lumaStride = (SIZE_T)d->Height * 128, chromaStride = lumaStride / 2;
    SIZE_T mvStride = d->Width; /* a multiple of 128, so of 64 too */
    ULONG64 col = 0;
    ULONG i;

    out->Stage = 2;
    if (in->ColSlot != 0xFFFFFFFF) {
        const SLOT *slot = &d->Slot[in->ColSlot];
        if (!slot->Valid || !slot->HasMv) return STATUS_INVALID_DEVICE_STATE;
        col = slot->Mv.Pa;
    }
    current->Valid = TRUE;
    current->HasMv = in->WriteMv != 0;

    ClearInterrupts(d);
    WriteAddress(d, RPI_PURBASE, d->Pu.Pa);
    WriteLength(d, RPI_PURSTRIDE, ALIGN_DOWN_BY(d->Pu.Size / in->HeightInCtbs, 64));
    WriteAddress(d, RPI_COEFFRBASE, d->Coeff.Pa);
    WriteLength(d, RPI_COEFFRSTRIDE, ALIGN_DOWN_BY(d->Coeff.Size / in->HeightInCtbs, 64));
    WriteAddress(d, RPI_OUTYBASE, current->Luma.Pa);
    WriteLength(d, RPI_OUTYSTRIDE, lumaStride);
    WriteAddress(d, RPI_OUTCBASE, current->Chroma.Pa);
    WriteLength(d, RPI_OUTCSTRIDE, chromaStride);
    for (i = 0; i < 16; ++i) {
        const SLOT *ref = &d->Slot[in->RefSlot[i]];
        if (!ref->Valid) ref = current;
        WriteAddress(d, RPI_REFYBASE0 + i * 16, ref->Luma.Pa);
        WriteLength(d, RPI_REFYBASE0 + i * 16 + 4, lumaStride);
        WriteAddress(d, RPI_REFYBASE0 + i * 16 + 8, ref->Chroma.Pa);
        WriteLength(d, RPI_REFYBASE0 + i * 16 + 12, chromaStride);
    }
    Write(d, RPI_CONFIG2, in->Config2);
    Write(d, RPI_FRAMESIZE, in->FrameSize);
    Write(d, RPI_CURRPOC, in->CurrPoc);
    WriteLength(d, RPI_COLSTRIDE, mvStride);
    WriteAddress(d, RPI_COLBASE, col);
    WriteLength(d, RPI_MVSTRIDE, mvStride);
    WriteAddress(d, RPI_MVBASE, in->WriteMv ? current->Mv.Pa : 0);
    __dsb(_ARM64_BARRIER_SY);
    Write(d, RPI_NUMROWS, in->HeightInCtbs); /* starts the hardware */

    if (!WaitFor(d, IRQ_PHASE2, &out->Phase2Us)) {
        out->TimedOut = 1;
        d->Wedged = TRUE;
        return STATUS_IO_TIMEOUT;
    }
    __dsb(_ARM64_BARRIER_SY);
    return STATUS_SUCCESS;
}

/* Hardware errors are reported in *out with a successful request, so user mode sees them. */
NTSTATUS DecodeFrame(DECODER *d, const VOID *input, SIZE_T length, PI5HEVC_DECODE_OUT *out)
{
    const PI5HEVC_DECODE_IN *in = input;
    const ULONG64 *commands;
    ULONG i, width, height;
    NTSTATUS status;

    if (d->Wedged) return STATUS_DEVICE_NOT_READY;
    if (d->Width == 0) return STATUS_INVALID_DEVICE_STATE;
    if (length < sizeof(*in) || in->CommandCount == 0 || in->CommandCount > PI5HEVC_MAX_COMMANDS ||
        in->BitstreamBytes == 0 || in->BitstreamBytes > PI5HEVC_MAX_BITSTREAM ||
        length != sizeof(*in) + (SIZE_T)in->CommandCount * sizeof(ULONG64) + in->BitstreamBytes)
        return STATUS_INVALID_PARAMETER;
    width = in->FrameSize & 0xFFFF;
    height = in->FrameSize >> 16;
    if (width == 0 || width > d->Width || height == 0 || height > d->Height ||
        in->HeightInCtbs == 0 || in->HeightInCtbs > (d->Height + 15) / 16 ||
        in->DstSlot >= PI5HEVC_SLOTS || (in->ColSlot != 0xFFFFFFFF && in->ColSlot >= PI5HEVC_SLOTS))
        return STATUS_INVALID_PARAMETER;
    for (i = 0; i < 16; ++i)
        if (in->RefSlot[i] >= PI5HEVC_SLOTS) return STATUS_INVALID_PARAMETER;

    commands = (const ULONG64 *)(in + 1);
    status = LoadCommands(d, in, commands);
    if (!NT_SUCCESS(status)) return status;
    RtlCopyMemory(d->Bits.Va, commands + in->CommandCount, in->BitstreamBytes);
    d->Slot[in->DstSlot].Valid = FALSE;

    status = Phase1(d, in, out);
    if (NT_SUCCESS(status)) status = Phase2(d, in, out);
    out->Ok = NT_SUCCESS(status);
    return out->Ok || out->TimedOut || status == STATUS_DEVICE_DATA_ERROR ? STATUS_SUCCESS : status;
}

NTSTATUS DecodeRead(DECODER *d, ULONG slot, PUCHAR output, SIZE_T length)
{
    SIZE_T luma = (SIZE_T)d->Width * d->Height;
    if (d->Wedged) return STATUS_DEVICE_NOT_READY;
    if (d->Width == 0 || slot >= PI5HEVC_SLOTS || !d->Slot[slot].Valid) return STATUS_INVALID_DEVICE_STATE;
    if (length != luma + luma / 2) return STATUS_INVALID_BUFFER_SIZE;
    RtlCopyMemory(output, d->Slot[slot].Luma.Va, luma);
    RtlCopyMemory(output + luma, d->Slot[slot].Chroma.Va, luma / 2);
    return STATUS_SUCCESS;
}
