/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Compiled into vc7km for rpi5-uefi, where the GPU is a separate device from the display.
 * Its registers are mapped here and its interrupts arrive through pi5vc7gpu.sys. */
#include "vc7km.h"
#include "pi5vc7gpu.h"

BOOLEAN Vc7Node0HandleCoreInterruptLocked(PVC7_DEVICE_EXTENSION Ext, PBOOLEAN OutQueueDpc);
BOOLEAN Vc7Node0HandleHubInterruptLocked(PVC7_DEVICE_EXTENSION Ext, PBOOLEAN OutQueueDpc);

static HANDLE g_Gpu;
static PVC7_DEVICE_EXTENSION g_Ext;
static volatile LONG g_Busy;

/* The display's interrupt also polls the GPU. Its handlers were written for a single
 * interrupt lock; two lines on two devices need this one. They only touch registers and
 * atomics, so running them above every device interrupt is short and safe. */
static KIRQL Pi5Lock(VOID)
{
    KIRQL old;
    KeRaiseIrql(HIGH_LEVEL, &old);
    while (InterlockedCompareExchange(&g_Busy, 1L, 0L) != 0L) YieldProcessor();
    return old;
}

static VOID Pi5Unlock(KIRQL Old)
{
    (VOID)InterlockedExchange(&g_Busy, 0L);
    KeLowerIrql(Old);
}

_Use_decl_annotations_
BOOLEAN
Vc7Node0HandleCoreInterrupt(PVC7_DEVICE_EXTENSION Ext, PBOOLEAN OutQueueDpc)
{
    KIRQL old = Pi5Lock();
    BOOLEAN handled = Vc7Node0HandleCoreInterruptLocked(Ext, OutQueueDpc);
    Pi5Unlock(old);
    return handled;
}

_Use_decl_annotations_
BOOLEAN
Vc7Node0HandleHubInterrupt(PVC7_DEVICE_EXTENSION Ext, PBOOLEAN OutQueueDpc)
{
    KIRQL old = Pi5Lock();
    BOOLEAN handled = Vc7Node0HandleHubInterruptLocked(Ext, OutQueueDpc);
    Pi5Unlock(old);
    return handled;
}

/* The GPU part of Vc7InterruptRoutine. */
static BOOLEAN Pi5GpuInterrupt(PVOID Context)
{
    PVC7_DEVICE_EXTENSION ext = (PVC7_DEVICE_EXTENSION)Context;
    BOOLEAN core, hub, coreDpc = FALSE, hubDpc = FALSE;
    if (!ext->Started || !ext->FullWddmMode || !ext->Node0Ready) return FALSE;
    core = Vc7Node0HandleCoreInterrupt(ext, &coreDpc);
    hub  = Vc7Node0HandleHubInterrupt(ext, &hubDpc);
    if (core || hub) (VOID)InterlockedIncrement64(&ext->IsrCount);
    if (coreDpc || hubDpc) {
        if (InterlockedCompareExchange(&ext->InDxgkDpc, 0L, 0L) != 0L) {
            (VOID)InterlockedExchange(&ext->DeferNode0Kick, 1L);
            if (InterlockedCompareExchange(&ext->InDxgkDpc, 0L, 0L) == 0L &&
                InterlockedExchange(&ext->DeferNode0Kick, 0L) != 0L) {
                (VOID)KeInsertQueueDpc(&ext->Node0Dpc, NULL, NULL);
            }
        } else {
            (VOID)KeInsertQueueDpc(&ext->Node0Dpc, NULL, NULL);
        }
    }
    return core || hub;
}

/* vc7km's register order, found by address because rpi5-uefi lists them differently. */
ULONG Pi5MmioSlot(ULONGLONG Address)
{
    static const ULONGLONG base[] = {
        0x107c580000ULL, 0x107c500000ULL, 0x107c501000ULL, 0x107c502000ULL, 0x107c410000ULL,
        0x107c411000ULL, 0x107c700000ULL, 0x107c720000ULL, 0x107d510600ULL, 0x107d508380ULL,
        0x107c701400ULL, 0x107c701000ULL, 0x107c701d00ULL, 0x107c702000ULL, 0x107c703800ULL,
        0x107c704000ULL, 0x107c700100ULL, 0x107d510800ULL, 0x107d508200ULL, 0x107c706400ULL,
        0x107c706000ULL, 0x107c706d00ULL, 0x107c707000ULL, 0x107c708800ULL, 0x107c709000ULL,
        0x107c700180ULL, 0x107d511000ULL, 0x107d508280ULL
    };
    ULONG i;
    C_ASSERT(RTL_NUMBER_OF(base) == Vc7MmioV3dHub);
    for (i = 0; i < RTL_NUMBER_OF(base); ++i) if (base[i] == Address) return i;
    return (ULONG)Vc7MmioCount;
}

VOID Pi5GpuDetach(VOID)
{
    HANDLE gpu = InterlockedExchangePointer(&g_Gpu, NULL);
    PVC7_DEVICE_EXTENSION ext = g_Ext;
    /* Silence the GPU first: an interrupt nobody answers would repeat forever. */
    if (gpu != NULL && ext != NULL && InterlockedCompareExchange(&ext->V3dMmioActive, 0, 0) != 0) {
        if (ext->Mmio[Vc7MmioV3dHub].Virt != NULL) Vc7MmioWrite32(ext, Vc7MmioV3dHub, V3D_HUB_INT_MSK_SET, 0xFFFFFFFFUL);
        if (ext->Mmio[Vc7MmioV3dCore0].Virt != NULL) Vc7MmioWrite32(ext, Vc7MmioV3dCore0, V3D_CTL_INT_MSK_SET, 0xFFFFFFFFUL);
        KeMemoryBarrier();
    }
    if (gpu != NULL) (VOID)ZwClose(gpu); /* Disconnects, and waits for a running handler. */
}

/* Maps the GPU and connects its interrupts, once every display block was found. The
 * video decoder's two blocks stay unmapped: nothing turns its clock on. */
NTSTATUS Pi5GpuAttach(PVC7_DEVICE_EXTENSION Ext)
{
    static const struct { ULONG Slot; ULONGLONG Base; ULONG Length; } gpu[] = {
        { Vc7MmioV3dHub, 0x1002000000ULL, 0x4000UL }, { Vc7MmioV3dCore0, 0x1002008000ULL, 0x6000UL },
        { Vc7MmioV3dSms, 0x1002030800ULL, 0x700UL }
    };
    UNICODE_STRING name = RTL_CONSTANT_STRING(PI5_GPU_NAME);
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    PI5_GPU_CONNECT connect = { PI5_GPU_VERSION, 0, Pi5GpuInterrupt, Ext };
    HANDLE handle;
    NTSTATUS status;
    ULONG i;

    for (i = 0; i < (ULONG)Vc7MmioV3dHub; ++i) if (Ext->Mmio[i].Virt == NULL) return STATUS_DEVICE_CONFIGURATION_ERROR;
    Pi5GpuDetach();
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwCreateFile(&handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &attributes, &io, NULL, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status)) return status;
    for (i = 0; i < RTL_NUMBER_OF(gpu); ++i) {
        PHYSICAL_ADDRESS phys;
        phys.QuadPart = (LONGLONG)gpu[i].Base;
        Ext->Mmio[gpu[i].Slot].Phys   = phys;
        Ext->Mmio[gpu[i].Slot].Length = gpu[i].Length;
        Ext->Mmio[gpu[i].Slot].Virt   = MmMapIoSpaceEx(phys, gpu[i].Length, PAGE_READWRITE | PAGE_NOCACHE);
        if (Ext->Mmio[gpu[i].Slot].Virt == NULL) { (VOID)ZwClose(handle); return STATUS_INSUFFICIENT_RESOURCES; }
    }
    status = ZwDeviceIoControlFile(handle, NULL, NULL, NULL, &io, IOCTL_PI5_GPU_CONNECT,
                                   &connect, sizeof(connect), NULL, 0);
    if (!NT_SUCCESS(status)) { (VOID)ZwClose(handle); return status; }
    g_Gpu = handle;
    g_Ext = Ext;
    return STATUS_SUCCESS;
}
