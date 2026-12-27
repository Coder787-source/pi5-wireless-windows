// BCM2712 (C1) HDMI audio: MAI FIFO fed by a cyclic DMA of IEC958 subframes. See NOTICE.txt.
#pragma once

#define RING_FRAMES   3072u                 // 64 ms; a multiple of the 192-frame IEC958 block
#define RING_BYTES    (RING_FRAMES * 8u)    // two 32-bit subframes per frame
#define DMA_ALLOC     (RING_BYTES + 4096u)
#define LEAD_FRAMES   384u                  // 8 ms written ahead of the DMA engine
#define SERVICE_KEY   L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\pi5hdmiaudio"

static void RegSet(PCWSTR name, ULONG value, bool flush = false)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(SERVICE_KEY), n;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &oa))) return;
    RtlInitUnicodeString(&n, name);
    ZwSetValueKey(key, &n, 0, REG_DWORD, &value, sizeof(value));
    if (flush) ZwFlushKey(key);
    ZwClose(key);
}

static ULONG RegGet(PCWSTR name, ULONG fallback)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(SERVICE_KEY), n;
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    ULONG length, value = fallback;
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &oa))) return fallback;
    RtlInitUnicodeString(&n, name);
    if (NT_SUCCESS(ZwQueryValueKey(key, &n, KeyValuePartialInformation, info, sizeof(buffer), &length)) &&
        info->Type == REG_DWORD && info->DataLength == sizeof(ULONG))
        value = *(ULONG UNALIGNED *)info->Data;
    ZwClose(key);
    return value;
}

struct ControlBlock { ULONG ti, src, dst, len, hi, next, pad[2]; };

struct HdmiHw {
    volatile UCHAR *core, *ram, *hd, *dma;
    ULONG hdBase, dreq, frameReg, pixelKHz, timingKey;
    PUCHAR mem;
    PHYSICAL_ADDRESS memPa;
    volatile ULONG *ring;

    static ULONG R(volatile UCHAR *b, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(b + o)); }
    static void W(volatile UCHAR *b, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(b + o), v); }

    static volatile UCHAR *Map(ULONG64 pa, SIZE_T size)
    {
        PHYSICAL_ADDRESS a;
        a.QuadPart = (LONGLONG)pa;
        return (volatile UCHAR *)MmMapIoSpaceEx(a, size, PAGE_READWRITE | PAGE_NOCACHE);
    }

    // Static bits of one subframe: IEC 60958 channel status and the block-start preamble.
    static ULONG Frame(ULONG index)
    {
        static const UCHAR status[24] = { 0x04, 0x44, 0x00, 0x02, 0xD2 };
        ULONG channel = index & 1, n = (index / 2) % 192;
        ULONG bit = (status[n >> 3] >> (n & 7)) & 1;
        if (n == 20 + channel) bit = 1;                 // channel number: left 1, right 2
        return (bit << 30) | ((n == 0 && channel == 0) ? 0x8u : 0u);
    }

    NTSTATUS Open()
    {
        ULONG port = RegGet(L"HdmiPort", 1);            // 0 or 1; the second connector by default
        ULONG64 coreBase = port ? 0x107C706400ull : 0x107C701400ull;
        ULONG64 ramBase = port ? 0x107C708800ull : 0x107C703800ull;
        hdBase = port ? 0x30 : 0x10;                    // MAI_CTL within the shared HD block
        frameReg = port ? 0x64 : 0x60;
        dreq = port ? 17 : 10;

        core = Map(coreBase, 0x300);
        ram = Map(ramBase, 0x200);
        hd = Map(0x107C720000ull, 0x100);
        volatile UCHAR *engine = Map(0x1000010000ull, 0x600);
        if (!core || !ram || !hd || !engine) return STATUS_INSUFFICIENT_RESOURCES;

        // Take the first idle legacy DMA channel.
        for (ULONG i = 0; i < 6 && !dma; i++)
            if (!(R(engine, i * 0x100) & 1)) { dma = engine + i * 0x100; RegSet(L"DmaChannel", i); }
        if (!dma) return STATUS_DEVICE_BUSY;

        PHYSICAL_ADDRESS low, high, boundary;
        low.QuadPart = 0;
        high.QuadPart = 0xFFFFFFFFll;
        boundary.QuadPart = 0;
        mem = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(DMA_ALLOC, low, high, boundary, MmNonCached);
        if (!mem) return STATUS_INSUFFICIENT_RESOURCES;
        memPa = MmGetPhysicalAddress(mem);
        ring = (volatile ULONG *)mem;
        Silence();

        volatile ControlBlock *cb = (volatile ControlBlock *)(mem + RING_BYTES);
        ULONG cbPa = memPa.LowPart + RING_BYTES;
        for (ULONG i = 0; i < 2; i++) {
            cb[i].ti = 0xF348 | (dreq << 16);
            cb[i].src = memPa.LowPart + i * (RING_BYTES / 2);
            cb[i].dst = 0x7C720000u + hdBase + 0x0C;    // MAI_DATA
            cb[i].len = RING_BYTES / 2;
            cb[i].hi = 0x10u << 8;                      // destination is at 0x10_7C72_00xx
            cb[i].next = (cbPa + (1 - i) * (ULONG)sizeof(ControlBlock)) >> 5;
            cb[i].pad[0] = cb[i].pad[1] = 0;
        }
        RegSet(L"Hotplug", R(core, 0x1C8));
        MeasurePixelClock();
        return STATUS_SUCCESS;
    }

    void Close()
    {
        if (dma && mem) Stop();
        if (mem) { MmFreeContiguousMemorySpecifyCache(mem, DMA_ALLOC, MmNonCached); mem = NULL; }
    }

    void Silence() { for (ULONG i = 0; i < RING_FRAMES * 2; i++) ring[i] = Frame(i); }

    void Put(ULONG frame, SHORT left, SHORT right)
    {
        ring[frame * 2] = Frame(frame * 2) | ((ULONG)(USHORT)left << 12);
        ring[frame * 2 + 1] = Frame(frame * 2 + 1) | ((ULONG)(USHORT)right << 12);
    }

    ULONG DmaFrame()
    {
        ULONG frame = (R(dma, 0x0C) - memPa.LowPart) / 8;
        return frame < RING_FRAMES ? frame : 0;
    }

    // The clock regeneration value depends on the video mode Windows is using.
    void MeasurePixelClock()
    {
        ULONG ha = R(core, 0xEC), hb = R(core, 0xF0), va = R(core, 0xF4), vb = R(core, 0xF8);
        ULONG key = ha ^ (va << 1) ^ (hb << 2) ^ (vb << 3);
        if (pixelKHz && key == timingKey) return;
        timingKey = key;
        ULONG forced = RegGet(L"PixelClockKHz", 0);
        if (forced) { pixelKHz = forced; return; }
        pixelKHz = 148500;                              // 1080p60 if nothing can be measured
        ULONG htotal = (ha & 0x3FFF) + ((ha >> 16) & 0x1FFF) + ((hb >> 16) & 0x7FF) + (hb & 0x7FF);
        ULONG vtotal = (va & 0x1FFF) + ((va >> 16) & 0x7F) + ((va >> 24) & 0x1F) + (vb & 0x3FFF);
        if (htotal < 500 || vtotal < 300) return;

        LARGE_INTEGER freq, start, now;
        start = KeQueryPerformanceCounter(&freq);
        ULONG first = R(hd, frameReg), from = first;
        while (from == first) {                         // align to a frame edge
            from = R(hd, frameReg);
            now = KeQueryPerformanceCounter(NULL);
            if (now.QuadPart - start.QuadPart > freq.QuadPart / 5) return;
            KeStallExecutionProcessor(20);
        }
        start = KeQueryPerformanceCounter(NULL);
        ULONG to = from, seen = from;
        do {
            KeStallExecutionProcessor(20);
            to = R(hd, frameReg);
            now = KeQueryPerformanceCounter(NULL);
            if (to != seen) seen = to;
            if (now.QuadPart - start.QuadPart > freq.QuadPart) return;
        } while (to - from < 12);

        ULONG64 khz = (ULONG64)htotal * vtotal * (to - from) * (ULONG64)freq.QuadPart /
                      (ULONG64)(now.QuadPart - start.QuadPart) / 1000;
        static const ULONG known[] = { 25175, 27000, 40000, 54000, 65000, 74250, 108000, 148500,
                                       154000, 162000, 241500, 268500, 297000, 533250, 594000 };
        pixelKHz = (ULONG)khz;
        for (ULONG i = 0; i < ARRAYSIZE(known); i++) {
            ULONG64 d = khz > known[i] ? khz - known[i] : known[i] - khz;
            if (d * 200 < known[i]) pixelKHz = known[i];
        }
        RegSet(L"MeasuredKHz", (ULONG)khz);
    }

    void Start()
    {
        MeasurePixelClock();
        RegSet(L"PixelKHz", pixelKHz);
        W(hd, hdBase, 0x8207);                          // reset, flush, clear errors

        // Audio infoframe (packet 4): 2 channels, everything else "as in the stream".
        ULONG packets = R(core, 0xC4) | (1u << 16);
        W(core, 0xC4, packets & ~(1u << 4));
        for (ULONG i = 0; i < 2000 && (R(core, 0xCC) & (1u << 4)); i++) KeStallExecutionProcessor(50);
        static const ULONG info[9] = { 0x000A0184, 0x00000170 };
        for (ULONG i = 0; i < 9; i++) W(ram, 4 * 36 + i * 4, info[i]);
        W(core, 0xC4, packets | (1u << 4));

        W(core, 0xA8, 0x0C000003);                      // MAI_CONFIG
        W(core, 0xC0, 0x21002003);                      // audio packet config
        W(core, 0xA4, 0x00000010);                      // channel map
        W(hd, hdBase + 0x08, 0x00020900);               // PCM, 48 kHz
        W(hd, hdBase + 0x04, 0x10101C1C);               // FIFO thresholds
        W(hd, hdBase + 0x10, 0x0008CA00);               // 108 MHz / 2250 = 48 kHz
        W(core, 0xD0, 0x01000000 | 6144);               // N, external CTS
        W(core, 0xD4, pixelKHz);                        // CTS
        W(core, 0xD8, pixelKHz);
        W(hd, hdBase, 0xB12E);                          // enable, 2 channels, hardware parity

        KeMemoryBarrier();
        W(dma, 0x00, 0x80000000);
        KeStallExecutionProcessor(10);
        W(dma, 0x04, (memPa.LowPart + RING_BYTES) >> 5);
        W(dma, 0x00, 0x20A50007);
    }

    void Stop()
    {
        RegSet(L"DmaCs", R(dma, 0x00));
        RegSet(L"MaiCtl", R(hd, hdBase));
        W(dma, 0x1C, 0);
        W(dma, 0x00, R(dma, 0x00) | 0x40000001);        // abort
        KeStallExecutionProcessor(50);
        W(dma, 0x00, 0x80000000);
        W(hd, hdBase, 0x8006);
        W(hd, hdBase, 0x0001);
    }
};
