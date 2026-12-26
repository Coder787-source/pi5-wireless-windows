// SPDX-License-Identifier: MIT
// Read-only status recorder for the NVMe controller in the Pi 5's PCIe slot.
// It samples controller, PCIe and interrupt registers for a while, writes every
// change to \SystemRoot\pi5-peek.txt and then unloads itself. It never writes
// to a device register and never touches the disk's contents.
#include <ntddk.h>
#include <ntstrsafe.h>

#define RC_PHYS    0x1000110000ULL   // BCM2712 PCIe controller 1
#define RC_SIZE    0xA000
#define CFG        0x8000            // window onto the SSD's configuration space
#define MEM32_CPU  0x1B00000000ULL   // CPU view of PCIe address 0xC0000000
#define MEM32_BUS  0xC0000000ULL
#define GICD_PHYS  0x107FFF9000ULL
#define IRQ_ID     251

static HANDLE gFile;
static LARGE_INTEGER gStart, gFreq;

static void P(const char *fmt, ...)
{
    char b[512]; size_t n = 0; va_list a; IO_STATUS_BLOCK io;
    va_start(a, fmt);
    RtlStringCbVPrintfA(b, sizeof b, fmt, a);
    va_end(a);
    RtlStringCbLengthA(b, sizeof b, &n);
    ZwWriteFile(gFile, NULL, NULL, NULL, &io, b, (ULONG)n, NULL, NULL);
}

static ULONG Ms(void)
{
    LARGE_INTEGER t = KeQueryPerformanceCounter(NULL);
    return (ULONG)((t.QuadPart - gStart.QuadPart) * 1000 / gFreq.QuadPart);
}

static ULONG Rd(PUCHAR base, ULONG off) { return READ_REGISTER_ULONG((PULONG)(base + off)); }

static PUCHAR Map(ULONGLONG phys, SIZE_T size)
{
    PHYSICAL_ADDRESS p; p.QuadPart = (LONGLONG)phys;
    return (PUCHAR)MmMapIoSpaceEx(p, size, PAGE_READONLY | PAGE_NOCACHE);
}

static NTSTATUS PhysCopy(PVOID to, ULONGLONG phys, SIZE_T size)
{
    MM_COPY_ADDRESS s; SIZE_T done = 0; NTSTATUS st;
    s.PhysicalAddress.QuadPart = (LONGLONG)phys;
    st = MmCopyMemory(to, s, size, MM_COPY_MEMORY_PHYSICAL, &done);
    return (NT_SUCCESS(st) && done != size) ? STATUS_PARTIAL_COPY : st;
}

typedef struct { ULONG cmd, cc, csts, intms, aqa, asqL, asqH, acqL, acqH, gEn, gPend, gAct, cqSum, sqSum, link; } STATE;

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\SystemRoot\\pi5-peek.txt");
    OBJECT_ATTRIBUTES oa; IO_STATUS_BLOCK io; NTSTATUS st;
    PUCHAR rc = NULL, gic = NULL, bar = NULL; PULONG q = NULL;
    ULONG i, n, lines = 0; ULONGLONG barBus, barCpu; STATE last, s;
    static const ULONG misc[] = { 0x4008, 0x400C, 0x4010, 0x4034, 0x4038, 0x40A4, 0x40AC, 0x40B0, 0x40B4, 0x40B8,
        0x4064, 0x4068, 0x4070, 0x4080, 0x4084, 0x4304, 0x4400, 0x440C, 0x9000 };
    UNREFERENCED_PARAMETER(drv); UNREFERENCED_PARAMETER(reg);

    gStart = KeQueryPerformanceCounter(&gFreq);
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&gFile, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ, FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) return st;
    P("==== pi5peek v1 ====\r\n");

    q = ExAllocatePool2(POOL_FLAG_NON_PAGED, 512, 'keeP');
    rc = Map(RC_PHYS, RC_SIZE); gic = Map(GICD_PHYS, 0x1000);
    if (!q || !rc || !gic) { P("map failed %p %p %p\r\n", q, rc, gic); goto out; }

    P("root port config\r\n");
    for (i = 0; i < 0x100; i += 16) P("  %03x: %08x %08x %08x %08x\r\n", i, Rd(rc, i), Rd(rc, i + 4), Rd(rc, i + 8), Rd(rc, i + 12));
    P("controller registers\r\n");
    for (i = 0; i < ARRAYSIZE(misc); i++) P("  %04x: %08x\r\n", misc[i], Rd(rc, misc[i]));
    if (!(Rd(rc, 0x4068) & 0x20)) { P("PCIe link is down\r\n"); goto out; }
    P("SSD config\r\n");
    for (i = 0; i < 0x100; i += 16) P("  %03x: %08x %08x %08x %08x\r\n", i, Rd(rc, CFG + i), Rd(rc, CFG + i + 4), Rd(rc, CFG + i + 8), Rd(rc, CFG + i + 12));
    n = IRQ_ID / 32;
    P("GIC ctlr %x group %08x en %08x pend %08x act %08x prio %08x target %08x cfg %08x (irq %u)\r\n", Rd(gic, 0), Rd(gic, 0x80 + n * 4),
        Rd(gic, 0x100 + n * 4), Rd(gic, 0x200 + n * 4), Rd(gic, 0x300 + n * 4), Rd(gic, 0x400 + (IRQ_ID & ~3u)),
        Rd(gic, 0x800 + (IRQ_ID & ~3u)), Rd(gic, 0xC00 + (IRQ_ID / 16) * 4), IRQ_ID);
    P("GIC irq 261 for comparison: en %08x prio %08x target %08x cfg %08x\r\n", Rd(gic, 0x120), Rd(gic, 0x504), Rd(gic, 0x904), Rd(gic, 0xC40));

    barBus = ((ULONGLONG)Rd(rc, CFG + 0x14) << 32) | (Rd(rc, CFG + 0x10) & ~0xFu);
    P("BAR0 bus address %I64x\r\n", barBus);
    if (barBus < MEM32_BUS || barBus >= 0x100000000ULL) { P("unexpected BAR\r\n"); goto out; }
    barCpu = barBus - MEM32_BUS + MEM32_CPU;
    bar = Map(barCpu, 0x1000);
    if (!bar) { P("BAR map failed\r\n"); goto out; }
    P("NVMe CAP %08x%08x VS %08x\r\n", Rd(bar, 4), Rd(bar, 0), Rd(bar, 8));

    RtlFillMemory(&last, sizeof last, 0xEE);
    while (Ms() < 25000 && lines < 400) {
        LARGE_INTEGER d; ULONGLONG asq, acq; BOOLEAN on;
        RtlZeroMemory(&s, sizeof s);
        s.cmd = Rd(rc, CFG + 4); s.link = Rd(rc, 0x4068);
        s.gEn = (Rd(gic, 0x100 + n * 4) >> (IRQ_ID & 31)) & 1;
        s.gPend = (Rd(gic, 0x200 + n * 4) >> (IRQ_ID & 31)) & 1;
        s.gAct = (Rd(gic, 0x300 + n * 4) >> (IRQ_ID & 31)) & 1;
        on = s.cmd != 0xFFFFFFFF && (s.cmd & 2) != 0;
        if (on) {
            s.intms = Rd(bar, 0x0C); s.cc = Rd(bar, 0x14); s.csts = Rd(bar, 0x1C); s.aqa = Rd(bar, 0x24);
            s.asqL = Rd(bar, 0x28); s.asqH = Rd(bar, 0x2C); s.acqL = Rd(bar, 0x30); s.acqH = Rd(bar, 0x34);
        }
        asq = ((ULONGLONG)s.asqH << 32) | (s.asqL & ~0xFFFu); acq = ((ULONGLONG)s.acqH << 32) | (s.acqL & ~0xFFFu);
        if (on && (s.cc & 1) && acq && asq && s.acqL != 0xFFFFFFFF) {
            if (NT_SUCCESS(PhysCopy(q, acq, 512))) for (i = 0; i < 128; i++) s.cqSum = s.cqSum * 31 + q[i];
            if (NT_SUCCESS(PhysCopy(q, asq, 512))) for (i = 0; i < 128; i++) s.sqSum = s.sqSum * 31 + q[i];
        }
        if (RtlCompareMemory(&s, &last, sizeof s) != sizeof s) {
            P("%6u ms cmd/sts %08x link %02x CC %08x CSTS %08x INTM %08x AQA %08x ASQ %08x%08x ACQ %08x%08x irq en%u pend%u act%u\r\n", Ms(), s.cmd, s.link & 0xFF,
                s.cc, s.csts, s.intms, s.aqa, s.asqH, s.asqL, s.acqH, s.acqL, s.gEn, s.gPend, s.gAct);
            if (s.sqSum != last.sqSum && asq && NT_SUCCESS(PhysCopy(q, asq, 512)))
                for (i = 0; i < 8; i++) if (q[i * 16]) P("          SQ%u op %02x cid %04x nsid %x prp1 %08x%08x cdw10 %08x cdw11 %08x\r\n", i, q[i * 16] & 0xFF, q[i * 16] >> 16,
                    q[i * 16 + 1], q[i * 16 + 7], q[i * 16 + 6], q[i * 16 + 10], q[i * 16 + 11]);
            if (s.cqSum != last.cqSum && acq && NT_SUCCESS(PhysCopy(q, acq, 512)))
                for (i = 0; i < 16; i++) if (q[i * 4 + 3] || q[i * 4 + 2]) P("          CQ%u dw0 %08x sqhd %04x cid %04x phase %u status %04x\r\n", i, q[i * 4], q[i * 4 + 2] & 0xFFFF,
                    q[i * 4 + 3] & 0xFFFF, (q[i * 4 + 3] >> 16) & 1, q[i * 4 + 3] >> 17);
            last = s; lines++;
        }
        d.QuadPart = -10000LL * 2;
        KeDelayExecutionThread(KernelMode, FALSE, &d);
    }
    P("==== end after %u ms ====\r\n", Ms());
out:
    if (bar) MmUnmapIoSpace(bar, 0x1000);
    if (gic) MmUnmapIoSpace(gic, 0x1000);
    if (rc) MmUnmapIoSpace(rc, RC_SIZE);
    if (q) ExFreePoolWithTag(q, 'keeP');
    ZwClose(gFile);
    return STATUS_CANCELLED;   // finished: do not stay loaded
}
