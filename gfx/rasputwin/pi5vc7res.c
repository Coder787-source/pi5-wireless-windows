/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Lower filter for ACPI\RPI1001. RasPutWin's vc7km expects one device that owns the
 * display, GPU and video registers in a fixed order; rpi5-uefi describes them as
 * separate devices. This adds the GPU's registers and interrupts to the display device
 * and puts everything in vc7km's order. The original GPU device (ACPI\RPI1000) must be
 * disabled so the two never share the hardware. */
#include <ntifs.h>
#include <wdf.h>

#define CONFIG_PRIORITY_BOOT 1u /* LCPRI_BOOTCONFIG */

typedef struct { ULONGLONG Base; ULONG Length; BOOLEAN Added; } BLOCK;
typedef struct { ULONG Vector; BOOLEAN Added; } LINE;

static const BLOCK Blocks[] = {
    {0x107c580000, 0x1a000, FALSE}, {0x107c500000, 0x28, FALSE}, {0x107c501000, 0x20, FALSE},
    {0x107c502000, 0x30, FALSE}, {0x107c410000, 0x100, FALSE}, {0x107c411000, 0x100, FALSE},
    {0x107c700000, 0x10, FALSE}, {0x107c720000, 0x100, FALSE}, {0x107d510600, 0x30, FALSE},
    {0x107d508380, 0x10, FALSE},
    {0x107c701400, 0x300, FALSE}, {0x107c701000, 0x200, FALSE}, {0x107c701d00, 0x300, FALSE},
    {0x107c702000, 0x80, FALSE}, {0x107c703800, 0x200, FALSE}, {0x107c704000, 0x800, FALSE},
    {0x107c700100, 0x80, FALSE}, {0x107d510800, 0x100, FALSE}, {0x107d508200, 0x58, FALSE},
    {0x107c706400, 0x300, FALSE}, {0x107c706000, 0x200, FALSE}, {0x107c706d00, 0x300, FALSE},
    {0x107c707000, 0x80, FALSE}, {0x107c708800, 0x200, FALSE}, {0x107c709000, 0x800, FALSE},
    {0x107c700180, 0x80, FALSE}, {0x107d511000, 0x100, FALSE}, {0x107d508280, 0x58, FALSE},
    {0x1002000000, 0x4000, TRUE}, {0x1002008000, 0x6000, TRUE}, {0x1002030800, 0x700, TRUE},
    {0x1000800000, 0x10000, TRUE}, {0x1000840000, 0x1000, TRUE}
};
static const LINE Lines[] = {
    {129, FALSE}, {133, FALSE}, {142, FALSE}, {271, FALSE}, {274, FALSE},
    {282, TRUE}, {281, TRUE}
};

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
EVT_WDF_DEVICE_FILTER_RESOURCE_REQUIREMENTS AddResources;
EVT_WDF_DEVICE_REMOVE_ADDED_RESOURCES RemoveResources;

static NTSTATUS Rebuild(WDFIORESLIST list)
{
    IO_RESOURCE_DESCRIPTOR memory = {0}, line = {0}, d;
    BOOLEAN haveMemory = FALSE, haveLine = FALSE;
    ULONG i, count = WdfIoResourceListGetCount(list);
    NTSTATUS status;
    for (i = 0; i < count; ++i) {
        PIO_RESOURCE_DESCRIPTOR p = WdfIoResourceListGetDescriptor(list, i);
        if (!haveMemory && p->Type == CmResourceTypeMemory) { memory = *p; haveMemory = TRUE; }
        if (!haveLine && p->Type == CmResourceTypeInterrupt) { line = *p; haveLine = TRUE; }
    }
    if (!haveMemory || !haveLine) return STATUS_DEVICE_CONFIGURATION_ERROR;
    while (count) WdfIoResourceListRemove(list, --count);
    /* Marked as the firmware's own configuration: the registers added here are already
     * reserved for the disabled GPU device, and only such a request may use them. */
    RtlZeroMemory(&d, sizeof(d));
    d.Type = CmResourceTypeConfigData;
    d.u.ConfigData.Priority = CONFIG_PRIORITY_BOOT;
    status = WdfIoResourceListAppendDescriptor(list, &d);
    if (!NT_SUCCESS(status)) return status;
    for (i = 0; i < RTL_NUMBER_OF(Blocks); ++i) {
        d = memory;
        d.Option = 0;
        d.u.Memory.Length = Blocks[i].Length;
        d.u.Memory.Alignment = 1;
        d.u.Memory.MinimumAddress.QuadPart = (LONGLONG)Blocks[i].Base;
        d.u.Memory.MaximumAddress.QuadPart = (LONGLONG)(Blocks[i].Base + Blocks[i].Length - 1);
        status = WdfIoResourceListAppendDescriptor(list, &d);
        if (!NT_SUCCESS(status)) return status;
    }
    for (i = 0; i < RTL_NUMBER_OF(Lines); ++i) {
        d = line;
        d.Option = 0;
        d.u.Interrupt.MinimumVector = d.u.Interrupt.MaximumVector = Lines[i].Vector;
        status = WdfIoResourceListAppendDescriptor(list, &d);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS AddResources(WDFDEVICE device, WDFIORESREQLIST requirements)
{
    ULONG i, count = WdfIoResourceRequirementsListGetCount(requirements);
    NTSTATUS status = count ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
    UNREFERENCED_PARAMETER(device);
    for (i = 0; NT_SUCCESS(status) && i < count; ++i)
        status = Rebuild(WdfIoResourceRequirementsListGetIoResList(requirements, i));
    return status;
}

/* The bus driver must only see what it offered. */
_Use_decl_annotations_
NTSTATUS RemoveResources(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    ULONG i, j, count = WdfCmResourceListGetCount(raw);
    UNREFERENCED_PARAMETER(device);
    for (i = count; i--;) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR p = WdfCmResourceListGetDescriptor(raw, i);
        BOOLEAN added = FALSE;
        if (p->Type == CmResourceTypeMemory) {
            for (j = 0; j < RTL_NUMBER_OF(Blocks); ++j)
                added |= Blocks[j].Added && (ULONGLONG)p->u.Memory.Start.QuadPart == Blocks[j].Base;
        } else if (p->Type == CmResourceTypeInterrupt) {
            for (j = 0; j < RTL_NUMBER_OF(Lines); ++j)
                added |= Lines[j].Added && p->u.Interrupt.Vector == Lines[j].Vector;
        }
        if (added) {
            WdfCmResourceListRemove(raw, i);
            WdfCmResourceListRemove(translated, i);
        }
    }
    return STATUS_SUCCESS;
}

/* Counts starts that were never reported as working. After three, the device is left
 * without a driver and Windows shows its basic display instead of crashing on every
 * start. Install-Graphics.ps1 clears the count, or sets the top bit to stop counting. */
static NTSTATUS StartAllowed(WDFDRIVER driver)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"Trip");
    WDFKEY key;
    ULONG trip = 0;
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(driver, KEY_READ | KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status)) return status;
    (void)WdfRegistryQueryULong(key, &name, &trip);
    if (!(trip & 0x80000000u)) {
        if (trip >= 3) {
            status = STATUS_DEVICE_HARDWARE_ERROR;
        } else {
            status = WdfRegistryAssignULong(key, &name, trip + 1);
            if (NT_SUCCESS(status)) status = ZwFlushKey(WdfRegistryWdmGetHandle(key));
        }
    }
    WdfRegistryClose(key);
    return status;
}

_Use_decl_annotations_
NTSTATUS AddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_FDO_EVENT_CALLBACKS callbacks;
    WDFDEVICE device;
    NTSTATUS status = StartAllowed(driver);
    if (!NT_SUCCESS(status)) return status;
    WdfFdoInitSetFilter(init);
    WDF_FDO_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDeviceFilterAddResourceRequirements = AddResources;
    callbacks.EvtDeviceRemoveAddedResources = RemoveResources;
    WdfFdoInitSetEventCallbacks(init, &callbacks);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddDevice);
    return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
