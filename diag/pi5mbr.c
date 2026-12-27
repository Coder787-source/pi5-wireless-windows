// SPDX-License-Identifier: MIT
// Disk lower filter for the Pi 5's NVMe SSD. Trim (UNMAP) requests are answered
// without reaching the drive, and sector 0 (the protective
// MBR the Pi's boot loader needs) is read-only: a one-sector write to it is
// completed without reaching the drive, and who tried is recorded under
// Services\pi5mbr. Every other request, and every other disk, passes through.
#include <ntddk.h>
#include <srb.h>
#include <scsi.h>
#include <srbhelper.h>
#include <aux_klib.h>
#include <ntstrsafe.h>

#define TAG 'rbmP'
#define FRAMES 20
#define SLOTS 8

NTKERNELAPI PCHAR PsGetProcessImageFileName(PEPROCESS Process);

typedef struct {
    PDEVICE_OBJECT Lower;
    IO_REMOVE_LOCK Lock;
    BOOLEAN Guard;
} EXT, *PEXT;

typedef struct {
    WORK_QUEUE_ITEM Work;
    LARGE_INTEGER Time;
    ULONG Op, Blocks, Length, NonZero, Blocked, Frames;
    UCHAR Head[16];
    CHAR Process[16];
    PVOID Stack[FRAMES];
} EVENT_REC, *PEVENT_REC;

static WCHAR gKey[260];
static volatile LONG gCount;
static volatile LONG gUnmaps, gAttached;

static VOID Number(PCWSTR Name, ULONG Value)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gKey, Name, REG_DWORD, &Value, sizeof(Value));
}

static WORKER_THREAD_ROUTINE Record;
_Use_decl_annotations_
static VOID Record(PVOID Context)
{
    PEVENT_REC e = Context;
    PAUX_MODULE_EXTENDED_INFO m = NULL;
    ULONG size = 0, n = 0, i, j;
    PWCHAR text = ExAllocatePool2(POOL_FLAG_PAGED, 4096, TAG);
    WCHAR name[16];
    LONG slot = InterlockedIncrement(&gCount);
    ULONG total = (ULONG)slot;

    if (NT_SUCCESS(AuxKlibInitialize()) &&
        NT_SUCCESS(AuxKlibQueryModuleInformation(&size, sizeof(*m), NULL)) && size) {
        m = ExAllocatePool2(POOL_FLAG_PAGED, size, TAG);
        if (m && NT_SUCCESS(AuxKlibQueryModuleInformation(&size, sizeof(*m), m))) n = size / sizeof(*m);
    }
    if (text) {
        size_t left = 4096;
        PWCHAR p = text;
        LARGE_INTEGER t;
        TIME_FIELDS f;

        ExSystemTimeToLocalTime(&e->Time, &t);
        RtlTimeToTimeFields(&t, &f);
        RtlStringCbPrintfExW(p, left, &p, &left, 0,
            L"%02d:%02d:%02d op=%02x blocks=%u len=%u nonzero=%u blocked=%u proc=%S head=",
            f.Hour, f.Minute, f.Second, e->Op, e->Blocks, e->Length, e->NonZero, e->Blocked, e->Process);
        for (i = 0; i < sizeof(e->Head); i++) RtlStringCbPrintfExW(p, left, &p, &left, 0, L"%02x", e->Head[i]);
        for (i = 0; i < e->Frames; i++) {
            PUCHAR a = e->Stack[i];
            for (j = 0; j < n; j++) {
                PUCHAR b = m[j].BasicInfo.ImageBase;
                if (a >= b && a < b + m[j].ImageSize) break;
            }
            if (j < n)
                RtlStringCbPrintfExW(p, left, &p, &left, 0, L" %S+%x",
                    (PCHAR)m[j].FullPathName + m[j].FileNameOffset, (ULONG)(a - (PUCHAR)m[j].BasicInfo.ImageBase));
            else
                RtlStringCbPrintfExW(p, left, &p, &left, 0, L" %p", a);
        }
        RtlStringCbPrintfW(name, sizeof(name), L"Event%u", (total - 1) % SLOTS);
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gKey, name, REG_SZ, text,
                              (ULONG)((p - text + 1) * sizeof(WCHAR)));
        ExFreePoolWithTag(text, TAG);
    }
    Number(L"EventCount", total);
    Number(L"UnmapCount", (ULONG)gUnmaps);
    if (m) ExFreePoolWithTag(m, TAG);
    ExFreePoolWithTag(e, TAG);
}

static VOID Queue(PEVENT_REC e)
{
    KeQuerySystemTimePrecise(&e->Time);
    RtlStringCbCopyA(e->Process, sizeof(e->Process), PsGetProcessImageFileName(PsGetCurrentProcess()));
    e->Frames = RtlCaptureStackBackTrace(1, FRAMES, e->Stack, NULL);
#pragma warning(suppress: 4996)
    ExInitializeWorkItem(&e->Work, Record, e);
#pragma warning(suppress: 4996)
    ExQueueWorkItem(&e->Work, DelayedWorkQueue);
}

// A trim request: record the first few and any that names sector 0. The drive
// never sees it; trim is only a hint, so reporting success loses nothing.
static VOID Trim(PIRP Irp, ULONG Length)
{
    PUCHAR data = NULL;
    ULONG i, j, ranges = 0, first = 0, firstBlocks = 0, zero = 0;
    ULONGLONG lba;
    ULONG count;
    LONG n = InterlockedIncrement(&gUnmaps);
    PEVENT_REC e;

    if (Irp->MdlAddress != NULL)
        data = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
    if (data != NULL && Length > MmGetMdlByteCount(Irp->MdlAddress)) Length = MmGetMdlByteCount(Irp->MdlAddress);
    for (i = 8; data != NULL && i + 16 <= Length; i += 16, ranges++) {
        lba = 0; count = 0;
        for (j = 0; j < 8; j++) lba = (lba << 8) | data[i + j];
        for (j = 8; j < 12; j++) count = (count << 8) | data[i + j];
        if (ranges == 0) { first = lba > MAXULONG ? MAXULONG : (ULONG)lba; firstBlocks = count; }
        if (lba == 0 && count != 0) zero++;
    }
    if (n > 4 && zero == 0 && (n & 63) != 0) return;
    e = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*e), TAG);
    if (e == NULL) return;
    e->Op = SCSIOP_UNMAP; e->Blocks = firstBlocks; e->Length = first; e->NonZero = zero;
    e->Blocked = ranges;
    Queue(e);
}

// TRUE when the request must not go down: a trim, or a write of exactly sector 0.
static BOOLEAN Inspect(PIRP Irp, PIO_STACK_LOCATION s)
{
    PSTORAGE_REQUEST_BLOCK_HEADER srb = (PSTORAGE_REQUEST_BLOCK_HEADER)s->Parameters.Scsi.Srb;
    PCDB cdb;
    ULONGLONG lba = 1;
    ULONG blocks = 0, len, i, nz = 0;
    UCHAR op;
    PUCHAR data = NULL;
    BOOLEAN block;
    PEVENT_REC e;

    // Internal device controls share this major code; theirs is not a pointer.
    if ((PVOID)srb < MmSystemRangeStart || SrbGetSrbFunction(srb) != SRB_FUNCTION_EXECUTE_SCSI) return FALSE;
    cdb = SrbGetCdb(srb);
    if (cdb == NULL) return FALSE;
    op = cdb->CDB6GENERIC.OperationCode;
    if (op == SCSIOP_UNMAP) {
        len = SrbGetDataTransferLength(srb);
        Trim(Irp, len);
        SrbSetSrbStatus(srb, SRB_STATUS_SUCCESS);
        SrbSetScsiStatus(srb, SCSISTAT_GOOD);
        Irp->IoStatus.Information = len;
        return TRUE;
    }
    if (op == SCSIOP_WRITE || op == SCSIOP_WRITE_VERIFY) {
        lba = ((ULONG)cdb->CDB10.LogicalBlockByte0 << 24) | ((ULONG)cdb->CDB10.LogicalBlockByte1 << 16) |
              ((ULONG)cdb->CDB10.LogicalBlockByte2 << 8) | cdb->CDB10.LogicalBlockByte3;
        blocks = ((ULONG)cdb->CDB10.TransferBlocksMsb << 8) | cdb->CDB10.TransferBlocksLsb;
    } else if (op == SCSIOP_WRITE16) {
        REVERSE_BYTES_QUAD(&lba, cdb->CDB16.LogicalBlock);
        REVERSE_BYTES(&blocks, cdb->CDB16.TransferLength);
    }
    if (lba != 0 || blocks == 0) return FALSE;

    len = SrbGetDataTransferLength(srb);
    // The data is only looked at when it is already mapped or comes with an MDL.
    if (Irp->MdlAddress != NULL)
        data = MmGetSystemAddressForMdlSafe(Irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
    block = (blocks == 1);

    e = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*e), TAG);
    if (e != NULL) {
        if (data != NULL && len >= 512) {
            for (i = 0; i < 512; i++) if (data[i]) nz++;
            RtlCopyMemory(e->Head, data + 0x1BE, sizeof(e->Head));
        } else nz = MAXULONG;
        e->Op = op; e->Blocks = blocks; e->Length = len; e->NonZero = nz; e->Blocked = block;
        Queue(e);
    }
    if (block) {
        SrbSetSrbStatus(srb, SRB_STATUS_SUCCESS);
        SrbSetScsiStatus(srb, SCSISTAT_GOOD);
        Irp->IoStatus.Information = len;
    }
    return block;
}

static DRIVER_DISPATCH Pass;
_Use_decl_annotations_
static NTSTATUS Pass(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PEXT x = Dev->DeviceExtension;
    NTSTATUS st = IoAcquireRemoveLock(&x->Lock, Irp);

    if (!NT_SUCCESS(st)) {
        Irp->IoStatus.Status = st;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    st = IoCallDriver(x->Lower, Irp);
    IoReleaseRemoveLock(&x->Lock, Irp);
    return st;
}

static DRIVER_DISPATCH Scsi;
_Use_decl_annotations_
static NTSTATUS Scsi(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PEXT x = Dev->DeviceExtension;

    if (x->Guard && Inspect(Irp, IoGetCurrentIrpStackLocation(Irp))) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(Irp, IO_DISK_INCREMENT);
        return STATUS_SUCCESS;
    }
    return Pass(Dev, Irp);
}

static IO_COMPLETION_ROUTINE Started;
_Use_decl_annotations_
static NTSTATUS Started(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Context)
{
    UNREFERENCED_PARAMETER(Dev);
    if (Irp->PendingReturned) KeSetEvent(Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static DRIVER_DISPATCH Pnp;
_Use_decl_annotations_
static NTSTATUS Pnp(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PEXT x = Dev->DeviceExtension;
    UCHAR minor = IoGetCurrentIrpStackLocation(Irp)->MinorFunction;
    NTSTATUS st;
    KEVENT ev;

    if (minor != IRP_MN_START_DEVICE && minor != IRP_MN_REMOVE_DEVICE &&
        minor != IRP_MN_DEVICE_USAGE_NOTIFICATION) return Pass(Dev, Irp);

    st = IoAcquireRemoveLock(&x->Lock, Irp);
    if (!NT_SUCCESS(st)) {
        Irp->IoStatus.Status = st;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    }
    if (minor == IRP_MN_REMOVE_DEVICE) {
        IoReleaseRemoveLockAndWait(&x->Lock, Irp);
        IoSkipCurrentIrpStackLocation(Irp);
        st = IoCallDriver(x->Lower, Irp);
        IoDetachDevice(x->Lower);
        IoDeleteDevice(Dev);
        return st;
    }
    // Start and paging-path changes: take over the lower device's flags after it.
    if (minor == IRP_MN_DEVICE_USAGE_NOTIFICATION &&
        (Dev->AttachedDevice == NULL || !(Dev->AttachedDevice->Flags & DO_POWER_PAGABLE)))
        Dev->Flags &= ~DO_POWER_PAGABLE;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, Started, &ev, TRUE, TRUE, TRUE);
    st = IoCallDriver(x->Lower, Irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = Irp->IoStatus.Status;
    }
    if (minor == IRP_MN_START_DEVICE && x->Guard) {
        // Proof for an offline reader that the filter is really on this drive.
        LARGE_INTEGER now;
        KeQuerySystemTimePrecise(&now);
        Number(L"Version", 3);
        Number(L"Attached", (ULONG)InterlockedIncrement(&gAttached));
        RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gKey, L"AttachedAt", REG_QWORD, &now.QuadPart, sizeof(now));
    }
    if (minor == IRP_MN_START_DEVICE && NT_SUCCESS(st) &&
        (x->Lower->Characteristics & FILE_REMOVABLE_MEDIA))
        Dev->Characteristics |= FILE_REMOVABLE_MEDIA;
    if (minor == IRP_MN_DEVICE_USAGE_NOTIFICATION && !(x->Lower->Flags & DO_POWER_PAGABLE))
        Dev->Flags &= ~DO_POWER_PAGABLE;
    IoReleaseRemoveLock(&x->Lock, Irp);
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static DRIVER_ADD_DEVICE Add;
_Use_decl_annotations_
static NTSTATUS Add(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT d;
    PEXT x;
    PWCHAR id = NULL;
    ULONG room = 4096;
    UNICODE_STRING have, want = RTL_CONSTANT_STRING(L"SCSI\\DISKNVME");
    ULONG got = 0;
    NTSTATUS st = IoCreateDevice(Drv, sizeof(EXT), NULL, FILE_DEVICE_DISK, FILE_DEVICE_SECURE_OPEN, FALSE, &d);

    // Never stand in the way of the disk: on any failure just stay out.
    if (!NT_SUCCESS(st)) return STATUS_SUCCESS;
    x = d->DeviceExtension;
    RtlZeroMemory(x, sizeof(*x));
    IoInitializeRemoveLock(&x->Lock, TAG, 0, 0);
    // Only NVMe drives: SCSI\\DiskNVMe____<model>. USB sticks and mounted images differ.
    // The list of hardware IDs runs to several hundred characters, and a buffer
    // that is too small gets nothing back at all.
    id = ExAllocatePool2(POOL_FLAG_PAGED, room, TAG);
    if (id != NULL) {
        st = IoGetDeviceProperty(Pdo, DevicePropertyHardwareID, room - sizeof(WCHAR), id, &got);
        if (NT_SUCCESS(st)) {
            RtlInitUnicodeString(&have, id);
            x->Guard = RtlPrefixUnicodeString(&want, &have, TRUE);
        }
        ExFreePoolWithTag(id, TAG);
    }
    x->Lower = IoAttachDeviceToDeviceStack(d, Pdo);
    if (x->Lower == NULL) { IoDeleteDevice(d); return STATUS_SUCCESS; }
    d->DeviceType = x->Lower->DeviceType;
    d->Characteristics = x->Lower->Characteristics;
    d->AlignmentRequirement = x->Lower->AlignmentRequirement;
    d->Flags |= x->Lower->Flags & (DO_BUFFERED_IO | DO_DIRECT_IO | DO_POWER_PAGABLE | DO_POWER_INRUSH);
    d->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;
_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    ULONG i;

    if (Reg->Length < sizeof(gKey) - sizeof(WCHAR)) RtlCopyMemory(gKey, Reg->Buffer, Reg->Length);
    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = Pass;
    Drv->MajorFunction[IRP_MJ_SCSI] = Scsi;
    Drv->MajorFunction[IRP_MJ_PNP] = Pnp;
    Drv->DriverExtension->AddDevice = Add;
    return STATUS_SUCCESS;
}
