// SPDX-License-Identifier: GPL-2.0
// First stage of a Windows port of Linux's Raspberry Pi HEVC decoder (hevc_d,
// Copyright (C) Raspberry Pi Ltd): power the block up through the firmware mailbox,
// read its version, put the clock back, and record what happened in
// Services\pi5hevc\Parameters. It does not decode yet.
#include <ntddk.h>
#include <wdf.h>

#define HEVC_CLOCK_ID 11
#define RPI_VERSION 60
#define ARG_IC_ICTRL 0
#define IOMMU2_PHYSICAL 0x1000005100ULL
#define IOCTL_PI5_MAILBOX_PROPERTY CTL_CODE(0x8271UL, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define TAG_GET_CLOCK_STATE 0x00030001
#define TAG_GET_CLOCK_RATE  0x00030002
#define TAG_GET_MAX_RATE    0x00030004
#define TAG_SET_CLOCK_STATE 0x00038001
#define TAG_SET_CLOCK_RATE  0x00038002

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;

static void Record(WDFKEY key, PCWSTR name, ULONG value)
{
    UNICODE_STRING text;
    RtlInitUnicodeString(&text, name);
    (VOID)WdfRegistryAssignULong(key, &text, value);
    DbgPrint("pi5hevc: %ws = 0x%08x\n", name, value);
}

static NTSTATUS Mailbox(ULONG tag, ULONG *data, ULONG words)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK io;
    HANDLE handle;
    PFILE_OBJECT file;
    PDEVICE_OBJECT device;
    KEVENT done;
    PIRP irp;
    ULONG buffer[10] = { 0 };
    ULONG bytes = (words + 6) * sizeof(ULONG), i;
    NTSTATUS status;

    if (words > 3) return STATUS_INVALID_PARAMETER;
    buffer[0] = bytes;
    buffer[2] = tag;
    buffer[3] = words * sizeof(ULONG);
    for (i = 0; i < words; ++i) buffer[5 + i] = data[i];

    RtlInitUnicodeString(&name, L"\\Device\\Pi5Mailbox");
    InitializeObjectAttributes(&attributes, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    status = ZwCreateFile(&handle, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &attributes, &io, NULL, 0,
                          0, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(status)) return status;
    status = ObReferenceObjectByHandle(handle, FILE_READ_DATA | FILE_WRITE_DATA, *IoFileObjectType,
                                       KernelMode, (PVOID *)&file, NULL);
    if (!NT_SUCCESS(status)) { ZwClose(handle); return status; }
    device = IoGetRelatedDeviceObject(file);
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    irp = IoBuildDeviceIoControlRequest(IOCTL_PI5_MAILBOX_PROPERTY, device, buffer, bytes,
                                        buffer, bytes, FALSE, &done, &io);
    if (irp == NULL) status = STATUS_INSUFFICIENT_RESOURCES;
    else {
        IoGetNextIrpStackLocation(irp)->FileObject = file;
        status = IoCallDriver(device, irp);
        if (status == STATUS_PENDING) {
            /* The mailbox driver bounds its own wait; the buffer must outlive the request. */
            (VOID)KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL);
            status = io.Status;
        }
    }
    ObDereferenceObject(file);
    ZwClose(handle);
    if (NT_SUCCESS(status) && buffer[1] != 0x80000000UL) status = STATUS_DEVICE_PROTOCOL_ERROR;
    if (NT_SUCCESS(status))
        for (i = 0; i < words; ++i) data[i] = buffer[5 + i];
    return status;
}

static NTSTATUS Clock(ULONG tag, ULONG value, ULONG words, ULONG *result)
{
    ULONG data[3] = { HEVC_CLOCK_ID, value, 0 };
    NTSTATUS status = Mailbox(tag, data, words);
    if (result != NULL) *result = data[1];
    return status;
}

static ULONG ReadOnce(PHYSICAL_ADDRESS address, SIZE_T length, ULONG offset)
{
    ULONG value = 0xFFFFFFFF;
    PUCHAR base = MmMapIoSpaceEx(address, length, PAGE_READWRITE | PAGE_NOCACHE);
    if (base != NULL) {
        value = READ_REGISTER_ULONG((PULONG)(base + offset));
        MmUnmapIoSpace(base, length);
    }
    return value;
}

_Use_decl_annotations_
NTSTATUS EvtPrepareHardware(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    PCM_PARTIAL_RESOURCE_DESCRIPTOR memory[2] = { NULL, NULL }, descriptor;
    ULONG i, found = 0, touching = 0, stateBefore = 0, rateBefore = 0, maxRate = 0, state = 0, rate = 0;
    WDFKEY key;
    NTSTATUS status;
    UNICODE_STRING touchingName;

    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(raw);
    RtlInitUnicodeString(&touchingName, L"Touching");
    for (i = 0; i < WdfCmResourceListGetCount(translated); ++i) {
        descriptor = WdfCmResourceListGetDescriptor(translated, i);
        if (descriptor->Type == CmResourceTypeMemory && found < 2) memory[found++] = descriptor;
    }
    if (found != 2 || memory[0]->u.Memory.Length < 0x100 || memory[1]->u.Memory.Length < 4)
        return STATUS_DEVICE_CONFIGURATION_ERROR;

    status = WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) return status;
    /* If an earlier start crashed while touching the hardware, stay away from it. */
    if (NT_SUCCESS(WdfRegistryQueryULong(key, &touchingName, &touching)) && touching != 0) {
        Record(key, L"Step", 0xDEAD);
        goto done;
    }

    Record(key, L"Step", 1);
    status = Clock(TAG_GET_CLOCK_STATE, 0, 2, &stateBefore);
    Record(key, L"MailboxStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) goto done;
    Record(key, L"StateBefore", stateBefore);
    status = Clock(TAG_GET_CLOCK_RATE, 0, 2, &rateBefore);
    if (NT_SUCCESS(status)) status = Clock(TAG_GET_MAX_RATE, 0, 2, &maxRate);
    Record(key, L"RateBefore", rateBefore);
    Record(key, L"MaxRate", maxRate);
    if (!NT_SUCCESS(status) || maxRate == 0) goto done;

    Record(key, L"Step", 2);
    status = Clock(TAG_SET_CLOCK_STATE, 1, 2, NULL);
    Record(key, L"SetStateStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) goto done;
    status = Clock(TAG_SET_CLOCK_RATE, maxRate, 3, NULL);
    Record(key, L"SetRateStatus", (ULONG)status);
    if (NT_SUCCESS(status)) status = Clock(TAG_GET_CLOCK_STATE, 0, 2, &state);
    if (NT_SUCCESS(status)) status = Clock(TAG_GET_CLOCK_RATE, 0, 2, &rate);
    Record(key, L"StateOn", state);
    Record(key, L"RateOn", rate);

    /* Bit 0: running. Bit 1: the firmware has no such clock. */
    if (NT_SUCCESS(status) && (state & 3) == 1 && rate != 0) {
        PHYSICAL_ADDRESS iommu;
        Record(key, L"Step", 3);
        Record(key, L"Touching", 1);
        (VOID)ZwFlushKey(WdfRegistryWdmGetHandle(key));
        Record(key, L"Version", ReadOnce(memory[0]->u.Memory.Start, memory[0]->u.Memory.Length, RPI_VERSION));
        Record(key, L"InterruptControl", ReadOnce(memory[1]->u.Memory.Start, memory[1]->u.Memory.Length, ARG_IC_ICTRL));
        iommu.QuadPart = IOMMU2_PHYSICAL;
        Record(key, L"IommuControl", ReadOnce(iommu, 0x80, 0));
        Record(key, L"Touching", 0);
        Record(key, L"Step", 4);
    }

    /* Leave the clock as it was found. */
    (VOID)Clock(TAG_SET_CLOCK_RATE, rateBefore, 3, NULL);
    (VOID)Clock(TAG_SET_CLOCK_STATE, stateBefore & 1, 2, NULL);
done:
    WdfRegistryClose(key);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS EvtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE device;
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
