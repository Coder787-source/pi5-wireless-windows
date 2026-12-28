/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Owns ACPI\RPI1000, the Pi 5's GPU as rpi5-uefi describes it, on behalf of vc7km, which
 * runs on the display device. Windows only gives a device its own registers and
 * interrupts, so this keeps them and passes both interrupt lines on to vc7km. */
#include <ntddk.h>
#include <wdf.h>
#include "pi5vc7gpu.h"

#define LINES 2
typedef struct { PI5_GPU_HANDLER Handler; PVOID Context; } LINE;
typedef struct { WDFINTERRUPT Lines[LINES]; WDFWAITLOCK Lock; WDFFILEOBJECT Owner; BOOLEAN Ready; } GPU;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(LINE, LineOf)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(GPU, GpuOf)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
EVT_WDF_INTERRUPT_ISR Isr;
EVT_WDF_FILE_CLEANUP Cleanup;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL Control;
EVT_WDF_DEVICE_D0_ENTRY_POST_INTERRUPTS_ENABLED Started;
EVT_WDF_DEVICE_D0_EXIT_PRE_INTERRUPTS_DISABLED Stopping;

/* An interrupt's lock only exists while the interrupt is connected. */
static void SetReady(WDFDEVICE device, BOOLEAN ready)
{
    GPU *gpu = GpuOf(device);
    (void)WdfWaitLockAcquire(gpu->Lock, NULL);
    gpu->Ready = ready;
    WdfWaitLockRelease(gpu->Lock);
}

_Use_decl_annotations_
NTSTATUS Started(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    SetReady(device, TRUE);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS Stopping(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    SetReady(device, FALSE);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
BOOLEAN Isr(WDFINTERRUPT interrupt, ULONG message)
{
    LINE *line = LineOf(interrupt);
    UNREFERENCED_PARAMETER(message);
    return line->Handler ? line->Handler(line->Context) : FALSE;
}

/* The interrupt lock guarantees that no old handler is still running on return. */
static void Connect(GPU *gpu, PI5_GPU_HANDLER handler, PVOID context)
{
    ULONG i;
    for (i = 0; i < LINES; ++i) {
        LINE *line = LineOf(gpu->Lines[i]);
        if (gpu->Ready) WdfInterruptAcquireLock(gpu->Lines[i]);
        line->Handler = handler; line->Context = context;
        if (gpu->Ready) WdfInterruptReleaseLock(gpu->Lines[i]);
    }
}

_Use_decl_annotations_
void Cleanup(WDFFILEOBJECT file)
{
    GPU *gpu = GpuOf(WdfFileObjectGetDevice(file));
    (void)WdfWaitLockAcquire(gpu->Lock, NULL);
    if (gpu->Owner == file) { Connect(gpu, NULL, NULL); gpu->Owner = NULL; }
    WdfWaitLockRelease(gpu->Lock);
}

_Use_decl_annotations_
void Control(WDFQUEUE queue, WDFREQUEST request, size_t outputLength, size_t inputLength, ULONG code)
{
    GPU *gpu = GpuOf(WdfIoQueueGetDevice(queue));
    WDFFILEOBJECT file = WdfRequestGetFileObject(request);
    PI5_GPU_CONNECT *in;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(outputLength);
    if (code != IOCTL_PI5_GPU_CONNECT || inputLength != sizeof(*in)) {
        WdfRequestComplete(request, STATUS_INVALID_DEVICE_REQUEST); return;
    }
    if (WdfRequestGetRequestorMode(request) != KernelMode || !file) {
        WdfRequestComplete(request, STATUS_ACCESS_DENIED); return;
    }
    status = WdfRequestRetrieveInputBuffer(request, sizeof(*in), (PVOID *)&in, NULL);
    if (NT_SUCCESS(status) && in->Version != PI5_GPU_VERSION) status = STATUS_REVISION_MISMATCH;
    if (NT_SUCCESS(status)) {
        (void)WdfWaitLockAcquire(gpu->Lock, NULL);
        if (in->Handler && !gpu->Ready) status = STATUS_DEVICE_NOT_READY;
        else if (gpu->Owner && gpu->Owner != file) status = STATUS_DEVICE_BUSY;
        else {
            Connect(gpu, in->Handler, in->Context);
            gpu->Owner = in->Handler ? file : NULL;
        }
        WdfWaitLockRelease(gpu->Lock);
    }
    WdfRequestComplete(request, status);
}

_Use_decl_annotations_
NTSTATUS AddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(PI5_GPU_NAME);
    UNICODE_STRING sddl = RTL_CONSTANT_STRING(L"D:P(A;;GA;;;SY)");
    WDF_OBJECT_ATTRIBUTES a;
    WDF_FILEOBJECT_CONFIG files;
    WDF_IO_QUEUE_CONFIG queue;
    WDFDEVICE device;
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    GPU *gpu;
    NTSTATUS status;
    ULONG i;
    UNREFERENCED_PARAMETER(driver);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
    status = WdfDeviceInitAssignName(init, &name);
    if (!NT_SUCCESS(status)) return status;
    status = WdfDeviceInitAssignSDDLString(init, &sddl);
    if (!NT_SUCCESS(status)) return status;
    WDF_FILEOBJECT_CONFIG_INIT(&files, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, Cleanup);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    WdfDeviceInitSetFileObjectConfig(init, &files, &a);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0EntryPostInterruptsEnabled = Started;
    power.EvtDeviceD0ExitPreInterruptsDisabled = Stopping;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, GPU);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &a, &device);
    if (!NT_SUCCESS(status)) return status;
    gpu = GpuOf(device);
    WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = device;
    status = WdfWaitLockCreate(&a, &gpu->Lock);
    for (i = 0; NT_SUCCESS(status) && i < LINES; ++i) {
        WDF_INTERRUPT_CONFIG c;
        WDF_INTERRUPT_CONFIG_INIT(&c, Isr, NULL);
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, LINE);
        status = WdfInterruptCreate(device, &c, &a, &gpu->Lines[i]);
    }
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.PowerManaged = WdfFalse;
    queue.EvtIoDeviceControl = Control;
    return WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddDevice);
    return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
