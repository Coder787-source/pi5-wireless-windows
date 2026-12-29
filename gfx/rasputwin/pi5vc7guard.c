/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Lower filter for the display device, so a graphics driver that crashes Windows while it
 * starts cannot do so on every start. */
#include <ntifs.h>
#include <wdf.h>

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AddDevice;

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
    WDFDEVICE device;
    NTSTATUS status = StartAllowed(driver);
    if (!NT_SUCCESS(status)) return status;
    WdfFdoInitSetFilter(init);
    return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddDevice);
    return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
