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
#include "validate.h"

#define RPI_BFBASE 64
#define RPI_BFNUM 68
#define RPI_BFCONTROL 72
#define RPI_PUWBASE 80
#define RPI_PUWSTRIDE 84
#define RPI_COEFFWBASE 88
#define RPI_COEFFWSTRIDE 92
#define RPI_CFBASE 108
#define RPI_CFNUM 112
#define RPI_STATUS 56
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
#define WORK_LIMIT (64 * 1024 * 1024)
#define STRIPES 4 /* pictures are handed back by all four cores */
#define TIMEOUT_US 1000000
#define LARGER(a, b) ((SIZE_T)(a) > (SIZE_T)(b) ? (SIZE_T)(a) : (SIZE_T)(b))

/*
 * The decoder is not cache coherent. Pictures are read by the CPU, so they are mapped cached
 * (reading uncached memory is far too slow for video), and the lines are dropped by hand: once
 * after the first clearing, and again before every read. The CPU never writes them otherwise.
 */
static VOID DropLines(const VOID *address, SIZE_T size)
{
    ULONG_PTR p = (ULONG_PTR)address & ~(ULONG_PTR)63, end = (ULONG_PTR)address + size;
    __dsb(_ARM64_BARRIER_SY);
    for (; p < end; p += 64) __sys(ARM64_SYSINSTR(1, 3, 7, 14, 1), p); /* DC CIVAC */
    __dsb(_ARM64_BARRIER_SY);
}

/*
 * Large contiguous blocks become hard to find once the machine has been running for a while, and
 * a 4K picture needs many of them. So a set is taken while memory is still whole (when the driver
 * starts) and kept: a request is served from a kept block of about the right size, and a block
 * that is let go is kept again instead of being returned to the system.
 */
#define POOL_BLOCKS 64
typedef struct POOLBLOCK { BUF Buffer; BOOLEAN Used; } POOLBLOCK;
static POOLBLOCK PoolBlock[POOL_BLOCKS];
static KSPIN_LOCK PoolLock;
static volatile BOOLEAN PoolReady;

static BOOLEAN PoolTake(BUF *buffer, SIZE_T size, MEMORY_CACHING_TYPE cache, SIZE_T most)
{
    KIRQL irql;
    ULONG i, best = POOL_BLOCKS;
    if (!PoolReady) return FALSE;
    KeAcquireSpinLock(&PoolLock, &irql);
    for (i = 0; i < POOL_BLOCKS; ++i) {
        POOLBLOCK *p = &PoolBlock[i];
        if (p->Buffer.Va == NULL || p->Used || p->Buffer.Cache != cache) continue;
        if (p->Buffer.Size < size || p->Buffer.Size > most) continue;
        if (best == POOL_BLOCKS || p->Buffer.Size < PoolBlock[best].Buffer.Size) best = i;
    }
    if (best != POOL_BLOCKS) {
        PoolBlock[best].Used = TRUE;
        *buffer = PoolBlock[best].Buffer;
    }
    KeReleaseSpinLock(&PoolLock, irql);
    return best != POOL_BLOCKS;
}

static BOOLEAN PoolGive(BUF *buffer)
{
    KIRQL irql;
    ULONG i;
    BOOLEAN found = FALSE;
    if (!PoolReady) return FALSE;
    KeAcquireSpinLock(&PoolLock, &irql);
    for (i = 0; i < POOL_BLOCKS && !found; ++i) {
        if (PoolBlock[i].Buffer.Va == buffer->Va && PoolBlock[i].Used) {
            PoolBlock[i].Used = FALSE;
            found = TRUE;
        }
    }
    KeReleaseSpinLock(&PoolLock, irql);
    return found;
}

static NTSTATUS AllocateRaw(BUF *buffer, SIZE_T size, MEMORY_CACHING_TYPE cache)
{
    PHYSICAL_ADDRESS low, high, boundary;
    low.QuadPart = 0;
    high.QuadPart = 0xFFFFFFFFFLL; /* 36 bits */
    boundary.QuadPart = 0;
    buffer->Va = MmAllocateContiguousMemorySpecifyCache(size, low, high, boundary, cache);
    if (buffer->Va == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    buffer->Cache = cache;
    buffer->Pa = (ULONG64)MmGetPhysicalAddress(buffer->Va).QuadPart;
    buffer->Size = size;
    return STATUS_SUCCESS;
}

static NTSTATUS Allocate(BUF *buffer, SIZE_T size, MEMORY_CACHING_TYPE cache)
{
    size = ROUND_TO_PAGES(size);
    /* A kept block of about the right size first, then fresh memory; if memory is too broken up
     * for that, any kept block that is big enough, even a wasteful one. */
    if (!PoolTake(buffer, size, cache, size + size / 8)) {
        NTSTATUS status = AllocateRaw(buffer, size, cache);
        if (!NT_SUCCESS(status) && !PoolTake(buffer, size, cache, ~(SIZE_T)0)) return status;
    }
    RtlZeroMemory(buffer->Va, buffer->Size);
    if (cache == MmCached) DropLines(buffer->Va, buffer->Size);
    return STATUS_SUCCESS;
}

static VOID Release(BUF *buffer)
{
    if (buffer->Va != NULL && !PoolGive(buffer))
        MmFreeContiguousMemorySpecifyCache(buffer->Va, buffer->Size, buffer->Cache);
    RtlZeroMemory(buffer, sizeof(*buffer));
}

static VOID PoolAdd(SIZE_T size, MEMORY_CACHING_TYPE cache, BOOLEAN *failed)
{
    BUF block = { 0 };
    KIRQL irql;
    ULONG i;
    if (*failed) return;
    size = ROUND_TO_PAGES(size);
    if (!NT_SUCCESS(AllocateRaw(&block, size, cache))) { *failed = TRUE; return; }
    RtlZeroMemory(block.Va, block.Size);
    if (cache == MmCached) DropLines(block.Va, block.Size);
    KeAcquireSpinLock(&PoolLock, &irql);
    for (i = 0; i < POOL_BLOCKS; ++i) {
        if (PoolBlock[i].Buffer.Va == NULL) { PoolBlock[i].Buffer = block; PoolBlock[i].Used = FALSE; break; }
    }
    KeReleaseSpinLock(&PoolLock, irql);
    if (i == POOL_BLOCKS) {
        MmFreeContiguousMemorySpecifyCache(block.Va, block.Size, block.Cache);
        *failed = TRUE;
    }
}

/* Keeps room for a few 4K pictures. Returns how many whole pictures' worth was kept. */
ULONG DecodeReserve(DECODER *d, ULONG slots)
{
    const SIZE_T row = 4096, height = 2176;
    ULONG i, kept = 0;
    BOOLEAN failed = FALSE;
    if (slots == 0 || PoolReady) return 0;
    if (slots > PI5HEVC_SLOTS) slots = PI5HEVC_SLOTS;
    KeInitializeSpinLock(&PoolLock);
    RtlZeroMemory(PoolBlock, sizeof(PoolBlock));
    PoolReady = TRUE;
    /* These two are needed by every session and never given back. */
    if (d->Command.Va == NULL) (VOID)Allocate(&d->Command, PI5HEVC_MAX_COMMANDS * sizeof(ULONG64), MmWriteCombined);
    if (d->Bits.Va == NULL) (VOID)Allocate(&d->Bits, BITS_ALLOC, MmWriteCombined);
    PoolAdd(row * height, MmWriteCombined, &failed);
    PoolAdd(row * height * 2, MmWriteCombined, &failed);
    for (i = 0; i < slots && !failed; ++i) {
        PoolAdd(row * height + row * 64, MmCached, &failed);
        PoolAdd(row * height / 2 + row * 32, MmCached, &failed);
        PoolAdd(row * (height >> 4), MmWriteCombined, &failed);
        if (!failed) ++kept;
    }
    return kept;
}

static VOID PoolFree(VOID)
{
    ULONG i;
    PoolReady = FALSE;
    for (i = 0; i < POOL_BLOCKS; ++i) {
        if (PoolBlock[i].Buffer.Va != NULL && !PoolBlock[i].Used)
            MmFreeContiguousMemorySpecifyCache(PoolBlock[i].Buffer.Va, PoolBlock[i].Buffer.Size, PoolBlock[i].Buffer.Cache);
        RtlZeroMemory(&PoolBlock[i], sizeof(PoolBlock[i]));
    }
}

static VOID SlotsFree(SESSION *session)
{
    ULONG i;
    for (i = 0; i < PI5HEVC_SLOTS; ++i) {
        Release(&session->Slot[i].Luma);
        Release(&session->Slot[i].Chroma);
        Release(&session->Slot[i].Mv);
        session->Slot[i].Valid = session->Slot[i].HasMv = FALSE;
    }
}

VOID DecodeSessionFree(DECODER *d, SESSION *session)
{
    if (session->Width == 0) return;
    session->Width = session->Height = 0;
    InterlockedDecrement(&d->Sessions);
    /* A wedged decoder may still be writing: leak rather than hand its memory to someone else. */
    if (!d->Wedged) SlotsFree(session);
}

VOID DecodeFree(DECODER *d)
{
    if (d->Wedged) return;
    Release(&d->Command);
    Release(&d->Bits);
    Release(&d->Pu);
    Release(&d->Coeff);
    PoolFree();
}

static NTSTATUS Reserve(BUF *buffer, SIZE_T size)
{
    if (buffer->Va != NULL && buffer->Size >= size) return STATUS_SUCCESS;
    Release(buffer);
    return Allocate(buffer, size, MmWriteCombined);
}

NTSTATUS DecodeSession(DECODER *d, SESSION *session, const PI5HEVC_SESSION_IN *in)
{
    ULONG i, width = in->Width, height = in->Height, column = in->BitDepth == 10 ? 96 : 128, row;
    SIZE_T luma, mv, work;
    NTSTATUS status = STATUS_SUCCESS;

    if (d->Wedged) return STATUS_DEVICE_NOT_READY;
    if ((in->BitDepth != 8 && in->BitDepth != 10) ||
        width < column || width > PI5HEVC_MAX_WIDTH + column - 1 || width % column ||
        height < 64 || height > PI5HEVC_MAX_HEIGHT || (height & 7) ||
        in->Slots == 0 || in->Slots > PI5HEVC_SLOTS) return STATUS_INVALID_PARAMETER;
    DecodeSessionFree(d, session);
    if (InterlockedIncrement(&d->Sessions) > PI5HEVC_SESSIONS) {
        InterlockedDecrement(&d->Sessions);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (d->Command.Va == NULL) status = Allocate(&d->Command, PI5HEVC_MAX_COMMANDS * sizeof(ULONG64), MmWriteCombined);
    if (NT_SUCCESS(status) && d->Bits.Va == NULL) status = Allocate(&d->Bits, BITS_ALLOC, MmWriteCombined);
    /* The working buffers grow to suit the largest pictures seen. */
    work = (SIZE_T)width * height;
    if (work < 1024 * 1024) work = 1024 * 1024;
    if (NT_SUCCESS(status)) status = Reserve(&d->Pu, work);
    if (NT_SUCCESS(status)) status = Reserve(&d->Coeff, work * 2);
    row = width / column * 128;
    luma = (SIZE_T)row * height;
    mv = (SIZE_T)ALIGN_UP_BY(width, 64) * (ALIGN_UP_BY(height, 64) >> 4);
    /* The hardware works in blocks of up to 64 rows: leave that much slack. */
    for (i = 0; i < in->Slots && NT_SUCCESS(status); ++i) {
        status = Allocate(&session->Slot[i].Luma, luma + (SIZE_T)row * 64, MmCached);
        if (NT_SUCCESS(status)) status = Allocate(&session->Slot[i].Chroma, luma / 2 + (SIZE_T)row * 32, MmCached);
        if (NT_SUCCESS(status)) status = Allocate(&session->Slot[i].Mv, mv, MmWriteCombined);
    }
    if (!NT_SUCCESS(status)) {
        SlotsFree(session);
        InterlockedDecrement(&d->Sessions);
        return status;
    }
    session->Width = width;
    session->Height = height;
    session->Slots = in->Slots;
    session->Depth = in->BitDepth;
    session->RowBytes = row;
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

static NTSTATUS LoadCommands(DECODER *d, const PI5HEVC_DECODE_IN *in, ULONG depth, const ULONG64 *commands)
{
    PULONG64 out = (PULONG64)d->Command.Va;
    PI5HEVC_GEOMETRY geometry = { 0 };
    BOOLEAN haveBase = FALSE;
    ULONG i;
    geometry.width = in->FrameSize & 0xFFFF;
    geometry.height = in->FrameSize >> 16;
    geometry.depth = depth;
    for (i = 0; i < in->CommandCount; ++i) {
        const ULONG64 command = commands[i]; /* read once: what is checked is what is written */
        ULONG r = (ULONG)command, value = (ULONG)(command >> 32);
        if (!Pi5HevcRegisterOk(&geometry, r, value)) return STATUS_INVALID_PARAMETER;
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
    /* The second phase must agree with the first about the picture. */
    if (!geometry.log2Ctb || (in->Config2 & 0x3FF) != (geometry.depth == 10 ? 0x3AAu : 0x88u) ||
        ((in->Config2 >> 10) & 7) != geometry.log2Ctb ||
        in->HeightInCtbs != (geometry.height + (1u << geometry.log2Ctb) - 1) >> geometry.log2Ctb)
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS Grow(BUF *buffer)
{
    SIZE_T size = buffer->Size * 2;
    if (size > (SIZE_T)WORK_LIMIT) return STATUS_INSUFFICIENT_RESOURCES;
    Release(buffer);
    return Allocate(buffer, size, MmWriteCombined);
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
static NTSTATUS Phase2(DECODER *d, SESSION *session, const PI5HEVC_DECODE_IN *in, PI5HEVC_DECODE_OUT *out)
{
    SLOT *current = &session->Slot[in->DstSlot];
    SIZE_T lumaStride = (SIZE_T)session->Height * 128, chromaStride = lumaStride / 2;
    SIZE_T mvStride = ALIGN_UP_BY(session->Width, 64);
    ULONG64 col = 0;
    ULONG i;

    out->Stage = 2;
    if (in->ColSlot != 0xFFFFFFFF) {
        const SLOT *slot = &session->Slot[in->ColSlot];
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
        const SLOT *ref = &session->Slot[in->RefSlot[i]];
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
NTSTATUS DecodeFrame(DECODER *d, SESSION *session, const VOID *input, SIZE_T length, PI5HEVC_DECODE_OUT *out)
{
    PI5HEVC_DECODE_IN header;
    const ULONG64 *commands;
    ULONG i, width, height;
    NTSTATUS status;

    if (d->Wedged) return STATUS_DEVICE_NOT_READY;
    if (session->Width == 0) return STATUS_INVALID_DEVICE_STATE;
    if (length < sizeof(header)) return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(&header, input, sizeof(header));
    if (header.CommandCount == 0 || header.CommandCount > PI5HEVC_MAX_COMMANDS ||
        header.BitstreamBytes == 0 || header.BitstreamBytes > PI5HEVC_MAX_BITSTREAM ||
        length != sizeof(header) + (SIZE_T)header.CommandCount * sizeof(ULONG64) + header.BitstreamBytes)
        return STATUS_INVALID_PARAMETER;
    width = header.FrameSize & 0xFFFF;
    height = header.FrameSize >> 16;
    if (width == 0 || width > session->Width || height == 0 || height > session->Height ||
        header.DstSlot >= session->Slots || (header.ColSlot != 0xFFFFFFFF && header.ColSlot >= session->Slots))
        return STATUS_INVALID_PARAMETER;
    for (i = 0; i < 16; ++i)
        if (header.RefSlot[i] >= session->Slots) return STATUS_INVALID_PARAMETER;

    commands = (const ULONG64 *)((const UCHAR *)input + sizeof(header));
    status = LoadCommands(d, &header, session->Depth, commands);
    if (!NT_SUCCESS(status)) return status;
    RtlCopyMemory(d->Bits.Va, commands + header.CommandCount, header.BitstreamBytes);
    session->Slot[header.DstSlot].Valid = FALSE;

    status = Phase1(d, &header, out);
    if (NT_SUCCESS(status)) status = Phase2(d, session, &header, out);
    out->Ok = NT_SUCCESS(status);
    return out->Ok || out->TimedOut || status == STATUS_DEVICE_DATA_ERROR ? STATUS_SUCCESS : status;
}

static BOOLEAN Readable(const DECODER *d, const SESSION *session, ULONG slot)
{
    return !d->Wedged && session->Width != 0 && slot < session->Slots && session->Slot[slot].Valid;
}

NTSTATUS DecodeRead(DECODER *d, SESSION *session, ULONG slot, PUCHAR output, SIZE_T length)
{
    SIZE_T luma = (SIZE_T)session->RowBytes * session->Height;
    if (!Readable(d, session, slot)) return STATUS_INVALID_DEVICE_STATE;
    if (length != luma + luma / 2) return STATUS_INVALID_BUFFER_SIZE;
    DropLines(session->Slot[slot].Luma.Va, luma);
    DropLines(session->Slot[slot].Chroma.Va, luma / 2);
    RtlCopyMemory(output, session->Slot[slot].Luma.Va, luma);
    RtlCopyMemory(output + luma, session->Slot[slot].Chroma.Va, luma / 2);
    return STATUS_SUCCESS;
}

/*
 * Rows of a plane kept in columns 128 bytes wide, columnRows rows each, to ordinary rows.
 * It goes down one column at a time, which reads memory in order.
 */
static VOID Linear(PUCHAR out, SIZE_T stride, const UCHAR *in, SIZE_T columnRows,
                   ULONG left, ULONG top, ULONG width, ULONG rows)
{
    ULONG x, y, run;
    for (x = 0; x < width; x += run) {
        ULONG from = left + x;
        const UCHAR *source = in + (SIZE_T)(from / 128) * columnRows * 128 + (SIZE_T)top * 128;
        PUCHAR to = out + x;
        run = 128 - (from & 127);
        if (run > width - x) run = width - x;
        DropLines(source, (SIZE_T)rows * 128);
        source += from & 127;
        for (y = 0; y < rows; ++y, source += 128, to += stride) RtlCopyMemory(to, source, run);
    }
}

/*
 * The same for 10-bit pictures, three samples to a word and 96 to a row of a column, out to
 * P010 (10 bits at the top of 16) or cut down to 8 bits.
 */
static VOID Linear10(PUCHAR out, SIZE_T stride, const UCHAR *in, SIZE_T columnRows,
                     ULONG left, ULONG top, ULONG width, ULONG rows, ULONG depth)
{
    ULONG x, y, i, run;
    for (x = 0; x < width; x += run) {
        ULONG from = left + x, skip = from % 96;
        const UCHAR *source = in + (SIZE_T)(from / 96) * columnRows * 128 + (SIZE_T)top * 128;
        PUCHAR to = out + (SIZE_T)x * (depth > 8 ? 2 : 1);
        run = 96 - skip;
        if (run > width - x) run = width - x;
        DropLines(source, (SIZE_T)rows * 128);
        for (y = 0; y < rows; ++y, source += 128, to += stride) {
            const ULONG *word = (const ULONG *)source;
            if (depth > 8) {
                USHORT sample[96];
                for (i = 0; i < 32; ++i) {
                    const ULONG v = word[i];
                    sample[3 * i] = (USHORT)((v << 6) & 0xFFC0);
                    sample[3 * i + 1] = (USHORT)((v >> 4) & 0xFFC0);
                    sample[3 * i + 2] = (USHORT)((v >> 14) & 0xFFC0);
                }
                RtlCopyMemory(to, sample + skip, (SIZE_T)run * 2);
            } else {
                UCHAR sample[96];
                for (i = 0; i < 32; ++i) {
                    const ULONG v = word[i];
                    sample[3 * i] = (UCHAR)(v >> 2);
                    sample[3 * i + 1] = (UCHAR)(v >> 12);
                    sample[3 * i + 2] = (UCHAR)(v >> 22);
                }
                RtlCopyMemory(to, sample + skip, run);
            }
        }
    }
}

/* A band of the picture, luma and chroma, so that several cores can copy at once. */
typedef struct STRIPE {
    KEVENT Done;
    PIO_WORKITEM Item;
    const SLOT *Slot;
    SIZE_T ColumnRows;
    ULONG SourceDepth;
    PI5HEVC_NV12_IN In;
    PUCHAR Output;
    ULONG First, Rows; /* even */
} STRIPE;

static VOID CopyStripe(STRIPE *s)
{
    PUCHAR luma = s->Output + (SIZE_T)s->First * s->In.Stride;
    PUCHAR chroma = s->Output + (SIZE_T)(s->In.Height + s->First / 2) * s->In.Stride;
    ULONG top = s->In.Top + s->First;
    if (s->SourceDepth == 8) {
        Linear(luma, s->In.Stride, s->Slot->Luma.Va, s->ColumnRows, s->In.Left, top, s->In.Width, s->Rows);
        Linear(chroma, s->In.Stride, s->Slot->Chroma.Va, s->ColumnRows / 2, s->In.Left, top / 2,
               s->In.Width, s->Rows / 2);
    } else {
        Linear10(luma, s->In.Stride, s->Slot->Luma.Va, s->ColumnRows, s->In.Left, top, s->In.Width, s->Rows,
                 s->In.Depth);
        Linear10(chroma, s->In.Stride, s->Slot->Chroma.Va, s->ColumnRows / 2, s->In.Left, top / 2,
                 s->In.Width, s->Rows / 2, s->In.Depth);
    }
}

static IO_WORKITEM_ROUTINE StripeWork;

_Use_decl_annotations_
static VOID StripeWork(PDEVICE_OBJECT device, PVOID context)
{
    STRIPE *stripe = context;
    UNREFERENCED_PARAMETER(device);
    CopyStripe(stripe);
    KeSetEvent(&stripe->Done, IO_NO_INCREMENT, FALSE);
}

NTSTATUS DecodeReadNv12(DECODER *d, SESSION *session, const PI5HEVC_NV12_IN *in, PUCHAR output, SIZE_T length)
{
    STRIPE stripe[STRIPES];
    ULONG i, count = 0, step;

    if (!Readable(d, session, in->Slot)) return STATUS_INVALID_DEVICE_STATE;
    if ((in->Left | in->Top | in->Width | in->Height) & 1) return STATUS_INVALID_PARAMETER;
    if (in->Width == 0 || in->Width > session->Width || in->Left > session->Width - in->Width ||
        in->Height == 0 || in->Height > session->Height || in->Top > session->Height - in->Height ||
        (in->Depth != 8 && (in->Depth != 10 || session->Depth != 10)) ||
        in->Stride < in->Width * (in->Depth > 8 ? 2u : 1u) || in->Stride > 8 * PI5HEVC_MAX_WIDTH ||
        length < (SIZE_T)in->Stride * (in->Height + in->Height / 2))
        return STATUS_INVALID_PARAMETER;

    step = ((in->Height + 2 * STRIPES - 1) / (2 * STRIPES)) * 2;
    for (i = 0; i < STRIPES && i * step < in->Height; ++i, ++count) {
        STRIPE *s = &stripe[i];
        s->Slot = &session->Slot[in->Slot];
        s->ColumnRows = session->Height;
        s->SourceDepth = session->Depth;
        s->In = *in;
        s->Output = output;
        s->First = i * step;
        s->Rows = in->Height - s->First < step ? in->Height - s->First : step;
        s->Item = i ? IoAllocateWorkItem(d->DeviceObject) : NULL;
        if (s->Item != NULL) {
            KeInitializeEvent(&s->Done, NotificationEvent, FALSE);
            IoQueueWorkItem(s->Item, StripeWork, DelayedWorkQueue, s);
        }
    }
    /* The first band, and any that could not be handed out, on this thread. */
    for (i = 0; i < count; ++i)
        if (stripe[i].Item == NULL) CopyStripe(&stripe[i]);
    for (i = 0; i < count; ++i)
        if (stripe[i].Item != NULL) {
            KeWaitForSingleObject(&stripe[i].Done, Executive, KernelMode, FALSE, NULL);
            IoFreeWorkItem(stripe[i].Item);
        }
    return STATUS_SUCCESS;
}
