// I/O manager: opening files, file objects, Nt file services, completion ports (spec/stock/11 §4-6).
#include <io/io.h>
#include <core/core.h>
#include <runtime/runtime.h>
#include <diagnostics/diagnostics.h>
#include <hardware/ide/ide.h>

namespace xk::io {

// Carried through the object manager from IoCreateFile to ParseDevice.
struct OPEN_PACKET {
    CSHORT Type;
    CSHORT Size;
    PFILE_OBJECT FileObject;
    NTSTATUS FinalStatus;
    ULONG_PTR Information;
    ULONG ParseCheck;
    PFILE_OBJECT RelatedFileObject;
    LARGE_INTEGER AllocationSize;
    ULONG CreateOptions;
    USHORT FileAttributes;
    USHORT ShareAccess;
    ULONG Options;
    ULONG Disposition;
    ACCESS_MASK DesiredAccess;
};
constexpr ULONG OPEN_PACKET_PATTERN = 0xBEAA0251;

// --- File object locking (synchronous file objects serialise their I/O)

static void AcquireFileObjectLock(PFILE_OBJECT f) {
    if (__atomic_add_fetch(&f->LockCount, 1, __ATOMIC_SEQ_CST) != 0)
        core::WaitForObject(&f->Lock);
}

static void ReleaseFileObjectLock(PFILE_OBJECT f) {
    if (__atomic_sub_fetch(&f->LockCount, 1, __ATOMIC_SEQ_CST) >= 0)
        core::SignalEvent(&f->Lock);
}

static PIRP AllocateIrpMustSucceed(CCHAR StackSize) {
    for (;;) {
        PIRP irp = IoAllocateIrp(StackSize);
        if (irp)
            return irp;
        core::SleepMilliseconds(10);
    }
}

// --- Mounting

static NTSTATUS MountDevice(PDEVICE_OBJECT dev, bool allowRaw) {
    // The tray has opened since the disc was mounted (the SMC's tray event): that volume is the old disc's, dismounted so this open mounts the disc in the
    // drive now. Without it a disc put in while the dashboard ran was read through the last disc's file system (a console, 2026-12-10).
    if (dev == hardware::ide::DvdDeviceObject && hardware::ide::DvdMediaChanged) {
        hardware::ide::DvdMediaChanged = false;
        if (dev->MountedOrSelfDevice)
            IoDismountVolume(dev);
    }
    core::WaitForObject(&dev->DeviceLock);
    NTSTATUS status = STATUS_SUCCESS;
    if (!dev->MountedOrSelfDevice) {
        IO_MOUNT_ROUTINE fs = dev->DeviceType == FILE_DEVICE_CD_ROM ? RegisteredFileSystems.CdRom : RegisteredFileSystems.Disk;
        status = (dev->Flags & DO_RAW_MOUNT_ONLY) || !fs ? STATUS_UNRECOGNIZED_VOLUME : fs(dev);
        // Not after a mount that lacked memory: the raw volume would stay, and hide the files from every later open.
        if (!NT_SUCCESS(status) && status != STATUS_INSUFFICIENT_RESOURCES && allowRaw && RegisteredFileSystems.Raw)
            status = RegisteredFileSystems.Raw(dev);
    }
    core::SignalEvent(&dev->DeviceLock);
    return status;
}

// --- Access rights

// The generic rights (GENERIC_READ, _WRITE, _EXECUTE, _ALL) mapped to the file object's specific rights.
static ACCESS_MASK MapGenericAccess(ACCESS_MASK a) {
    if (a & GENERIC_READ)
        a |= 0x120089; // FILE_GENERIC_READ
    if (a & GENERIC_WRITE)
        a |= 0x120116; // FILE_GENERIC_WRITE
    if (a & 0x20000000)
        a |= 0x1200A0; // GENERIC_EXECUTE -> FILE_GENERIC_EXECUTE
    if (a & 0x10000000)
        a |= 0x1F01FF; // GENERIC_ALL -> FILE_ALL_ACCESS
    return a & 0x0FFFFFFF;
}

// --- Parse procedures

NTSTATUS NTAPI ParseDevice(PVOID ParseObject, POBJECT_TYPE ObjectType, ULONG Attributes, POBJECT_STRING CompleteName, POBJECT_STRING RemainingName,
                           PVOID Context, PVOID *Object) {
    *Object = nullptr;
    auto op = (OPEN_PACKET *)Context;
    auto dev = (PDEVICE_OBJECT)ParseObject;
    if (!op) {
        // Referencing a device by name.
        if (RemainingName->Length)
            return STATUS_OBJECT_TYPE_MISMATCH;
        ObfReferenceObject(dev);
        *Object = dev;
        return STATUS_SUCCESS;
    }
    if (op->Type != 8 || op->Size != sizeof(OPEN_PACKET))
        return STATUS_OBJECT_TYPE_MISMATCH;
    if (op->RelatedFileObject)
        dev = op->RelatedFileObject->DeviceObject;

    NTSTATUS status;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (dev->DeletePending || (dev->Flags & DO_DEVICE_INITIALIZING))
        status = STATUS_NO_SUCH_DEVICE;
    else if ((dev->Flags & DO_EXCLUSIVE) && dev->ReferenceCount && !op->RelatedFileObject)
        status = STATUS_ACCESS_DENIED;
    else
        status = STATUS_SUCCESS;
    if (!NT_SUCCESS(status)) {
        KfLowerIrql(old);
        op->FinalStatus = status;
        return status;
    }
    PDEVICE_OBJECT vol;
    while (!(vol = dev->MountedOrSelfDevice)) {
        KfLowerIrql(old);
        status = MountDevice(dev, !RemainingName->Length && !op->RelatedFileObject);
        if (!NT_SUCCESS(status)) {
            op->FinalStatus = status;
            return status;
        }
        old = KeRaiseIrqlToDpcLevel();
    }
    vol->ReferenceCount++;
    KfLowerIrql(old);

    op->DesiredAccess = MapGenericAccess(op->DesiredAccess);
    PIRP irp = IoAllocateIrp(vol->StackSize);
    if (!irp) {
        DereferenceDevice(vol);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    irp->Tail.Overlay.Thread = KeGetCurrentThread();
    irp->Flags = IRP_CREATE_OPERATION | IRP_SYNCHRONOUS_API | IRP_DEFER_IO_COMPLETION;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_CREATE;
    stack->Flags = (UCHAR)op->Options;
    if (!(Attributes & OBJ_CASE_INSENSITIVE))
        stack->Flags |= SL_CASE_SENSITIVE;
    irp->Overlay.AllocationSize = op->AllocationSize;
    stack->Parameters.Create.DesiredAccess = op->DesiredAccess;
    stack->Parameters.Create.Options = (op->Disposition << 24) | (op->CreateOptions & 0xFFFFFF);
    stack->Parameters.Create.FileAttributes = op->FileAttributes;
    stack->Parameters.Create.ShareAccess = op->ShareAccess;
    stack->Parameters.Create.RemainingName = RemainingName;
    IO_STATUS_BLOCK iosb;
    irp->UserIosb = &iosb;

    PFILE_OBJECT fo;
    OBJECT_ATTRIBUTES fattrs = {nullptr, nullptr, Attributes};
    status = ObCreateObject(&IoFileObjectType, &fattrs, sizeof(FILE_OBJECT), (PVOID *)&fo);
    if (!NT_SUCCESS(status)) {
        IoFreeIrp(irp);
        DereferenceDevice(vol);
        op->FinalStatus = status;
        return status;
    }
    memset(fo, 0, sizeof(*fo));
    fo->Type = 5;
    fo->RelatedFileObject = op->RelatedFileObject;
    if (op->CreateOptions & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)) {
        fo->Flags = FO_SYNCHRONOUS_IO | ((op->CreateOptions & FILE_SYNCHRONOUS_IO_ALERT) ? FO_ALERTABLE_IO : 0);
        fo->LockCount = -1;
        KeInitializeEvent(&fo->Lock, SynchronizationEvent, FALSE);
    }
    if (op->CreateOptions & FILE_NO_INTERMEDIATE_BUFFERING)
        fo->Flags |= FO_NO_INTERMEDIATE_BUFFERING;
    if (op->CreateOptions & FILE_SEQUENTIAL_ONLY)
        fo->Flags |= FO_SEQUENTIAL_ONLY;
    if (op->CreateOptions & FILE_RANDOM_ACCESS)
        fo->Flags |= FO_RANDOM_ACCESS;
    fo->DeviceObject = vol;
    KeInitializeEvent(&fo->Event, NotificationEvent, FALSE);
    irp->Tail.Overlay.OriginalFileObject = fo;
    stack->FileObject = fo;
    op->FileObject = fo;

    QueueThreadIrp(irp);
    status = IofCallDriver(vol, irp);
    if (status == STATUS_PENDING) {
        core::WaitForObject(&fo->Event);
        status = iosb.Status;
    } else {
        // Deferred completion of a create: nothing is reported through APCs.
        KIRQL o = KfRaiseIrql(APC_LEVEL);
        iosb = irp->IoStatus;
        status = iosb.Status;
        fo->Event.Header.SignalState = 1;
        RemoveEntryList(&irp->ThreadListEntry);
        IoFreeIrp(irp);
        KfLowerIrql(o);
    }
    op->Information = iosb.Information;
    op->FinalStatus = status;
    if (!NT_SUCCESS(status)) {
        fo->DeviceObject = nullptr; // the driver never saw a successful create: no CLOSE
        ObfDereferenceObject(fo);
        op->FileObject = nullptr;
        DereferenceDevice(vol);
        return status;
    }
    op->ParseCheck = OPEN_PACKET_PATTERN;
    ObfReferenceObject(fo); // the packet's reference, dropped by IoCreateFile
    *Object = fo;
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI ParseFile(PVOID ParseObject, POBJECT_TYPE ObjectType, ULONG Attributes, POBJECT_STRING CompleteName, POBJECT_STRING RemainingName, PVOID Context,
                         PVOID *Object) {
    auto op = (OPEN_PACKET *)Context;
    *Object = nullptr;
    if (!op || op->Type != 8 || op->Size != sizeof(OPEN_PACKET))
        return STATUS_OBJECT_TYPE_MISMATCH;
    auto fo = (PFILE_OBJECT)ParseObject;
    op->RelatedFileObject = fo;
    return ParseDevice(fo->DeviceObject, ObjectType, Attributes, CompleteName, RemainingName, Context, Object);
}

// --- Close / delete

static void SendCloseIrp(PFILE_OBJECT fo, UCHAR major) {
    PDEVICE_OBJECT vol = fo->DeviceObject;
    fo->Event.Header.SignalState = 0;
    PIRP irp = AllocateIrpMustSucceed(vol->StackSize);
    KEVENT event;
    KeInitializeEvent(&event, SynchronizationEvent, FALSE);
    irp->Tail.Overlay.OriginalFileObject = fo;
    irp->Tail.Overlay.Thread = KeGetCurrentThread();
    irp->UserIosb = &irp->IoStatus;
    irp->UserEvent = &event;
    irp->Flags = IRP_CLOSE_OPERATION | IRP_SYNCHRONOUS_API;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = major;
    stack->FileObject = fo;
    QueueThreadIrp(irp);
    if (IofCallDriver(vol, irp) == STATUS_PENDING)
        core::WaitForObject(&event);
    KIRQL old = KfRaiseIrql(APC_LEVEL);
    RemoveEntryList(&irp->ThreadListEntry);
    KfLowerIrql(old);
    IoFreeIrp(irp);
}

void NTAPI CloseFileObject(PVOID Object, ULONG SystemHandleCount) {
    auto fo = (PFILE_OBJECT)Object;
    if (SystemHandleCount != 1 || !fo->DeviceObject)
        return;
    fo->Flags |= FO_HANDLE_CREATED;
    bool sync = fo->Flags & FO_SYNCHRONOUS_IO;
    if (sync)
        AcquireFileObjectLock(fo);
    SendCloseIrp(fo, IRP_MJ_CLEANUP);
    if (sync)
        ReleaseFileObjectLock(fo);
}

void NTAPI DeleteFileObject(PVOID Object) {
    auto fo = (PFILE_OBJECT)Object;
    PDEVICE_OBJECT vol = fo->DeviceObject;
    if (!vol)
        return;
    if (!(fo->Flags & FO_HANDLE_CREATED))
        CloseFileObject(fo, 1);
    SendCloseIrp(fo, IRP_MJ_CLOSE);
    if (fo->CompletionContext) {
        ObfDereferenceObject(fo->CompletionContext->Port);
        ExFreePool(fo->CompletionContext);
    }
    DereferenceDevice(vol);
}

// --- Opening

XBAPI NTSTATUS NTAPI IoCreateFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock,
                                  PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess, ULONG Disposition, ULONG CreateOptions,
                                  ULONG Options) {
    if (Options & IO_CHECK_CREATE_PARAMETERS) {
        bool bad = (FileAttributes & 0xFFFF8048) || (ShareAccess & ~7u) || Disposition > FILE_OVERWRITE_IF || (CreateOptions & 0xFF000000) ||
                   ((CreateOptions & 0x30) && !(DesiredAccess & SYNCHRONIZE)) || ((CreateOptions & FILE_DELETE_ON_CLOSE) && !(DesiredAccess & DELETE)) ||
                   (CreateOptions & 0x30) == 0x30 || ((CreateOptions & FILE_DIRECTORY_FILE) && !(CreateOptions & FILE_NON_DIRECTORY_FILE) &&
                   ((CreateOptions & 0xFF5F8ECC) || (Disposition != FILE_CREATE && Disposition != FILE_OPEN && Disposition != FILE_OPEN_IF))) ||
                   ((CreateOptions & 0x100) && (CreateOptions & 0x100000)) || ((CreateOptions & FILE_NO_INTERMEDIATE_BUFFERING) &&
                   (DesiredAccess & FILE_APPEND_DATA));
        if (bad)
            return STATUS_INVALID_PARAMETER;
    }
    OPEN_PACKET op = {};
    op.Type = 8;
    op.Size = sizeof(OPEN_PACKET);
    if (AllocationSize)
        op.AllocationSize = *AllocationSize;
    op.CreateOptions = CreateOptions;
    op.FileAttributes = (USHORT)FileAttributes;
    op.ShareAccess = (USHORT)ShareAccess;
    op.Options = Options;
    op.Disposition = Disposition;
    op.DesiredAccess = DesiredAccess;

    HANDLE handle;
    NTSTATUS status = ObOpenObjectByName(ObjectAttributes, nullptr, &op, &handle);
    bool parsed = op.ParseCheck == OPEN_PACKET_PATTERN;
    if (NT_SUCCESS(status) && !parsed) {
        NtClose(handle); // the name did not lead to a device
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    if (!NT_SUCCESS(status)) {
        if (!NT_SUCCESS(op.FinalStatus)) {
            if (((ULONG)op.FinalStatus & 0xC0000000) == 0x80000000) { // warnings are still reported
                IoStatusBlock->Status = op.FinalStatus;
                IoStatusBlock->Information = op.Information;
            }
        } else if (op.FileObject && parsed) {
            ObfDereferenceObject(op.FileObject); // opened, but no handle could be created
        }
        return status;
    }
    op.FileObject->Flags |= FO_HANDLE_CREATED;
    *FileHandle = handle;
    IoStatusBlock->Status = op.FinalStatus;
    IoStatusBlock->Information = op.Information;
    ObfDereferenceObject(op.FileObject);
    return op.FinalStatus;
}

// Debug (serial builds): opens that fail, with the name, so a title's error screen names the file it missed.
static NTSTATUS LogFailedOpen(NTSTATUS Status, POBJECT_ATTRIBUTES ObjectAttributes, ULONG Disposition, ULONG Options) {
#if XK_DEBUG_SERIAL
    // Not found, already there and no disc are what probing for a file gets (dashboards look for many): not logged.
    if (!NT_SUCCESS(Status) && Status != (NTSTATUS)0xC0000034 && Status != (NTSTATUS)0xC000003A && Status != (NTSTATUS)0xC0000035 &&
        Status != (NTSTATUS)0xC0000013 && ObjectAttributes && ObjectAttributes->ObjectName) {
        POBJECT_STRING name = ObjectAttributes->ObjectName;
        XK_SERIAL("io: open %.*s (disposition %lu, options %08lx) failed %08lx\n", (int)name->Length, name->Buffer, Disposition, Options, (ULONG)Status);
    }
#endif
    return Status;
}

XBAPI NTSTATUS NTAPI NtCreateFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock,
                                  PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions) {
    NTSTATUS status = IoCreateFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, AllocationSize, FileAttributes, ShareAccess, CreateDisposition,
                                   CreateOptions, 0);
    return LogFailedOpen(status, ObjectAttributes, CreateDisposition, CreateOptions);
}

XBAPI NTSTATUS NTAPI NtOpenFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock,
                                ULONG ShareAccess, ULONG OpenOptions) {
    NTSTATUS status = IoCreateFile(FileHandle, DesiredAccess, ObjectAttributes, IoStatusBlock, nullptr, 0, ShareAccess, FILE_OPEN, OpenOptions, 0);
    return LogFailedOpen(status, ObjectAttributes, FILE_OPEN, OpenOptions);
}

// --- Common service plumbing (spec/stock/11 §5)

struct IOP_REQUEST {
    PFILE_OBJECT File;
    PDEVICE_OBJECT Device;
    PKEVENT Event; // referenced user event
    bool Synchronous;
};

static NTSTATUS BeginRequest(HANDLE FileHandle, HANDLE EventHandle, IOP_REQUEST *r) {
    r->Event = nullptr;
    NTSTATUS status = ObReferenceObjectByHandle(FileHandle, &IoFileObjectType, (PVOID *)&r->File);
    if (!NT_SUCCESS(status))
        return status;
    r->Device = r->File->DeviceObject;
    if (EventHandle) {
        status = ObReferenceObjectByHandle(EventHandle, &ExEventObjectType, (PVOID *)&r->Event);
        if (!NT_SUCCESS(status)) {
            ObfDereferenceObject(r->File);
            return status;
        }
        KeResetEvent(r->Event);
    }
    r->Synchronous = r->File->Flags & FO_SYNCHRONOUS_IO;
    if (r->Synchronous)
        AcquireFileObjectLock(r->File);
    return STATUS_SUCCESS;
}

static NTSTATUS AbortRequest(IOP_REQUEST *r, NTSTATUS status) {
    if (r->Event)
        ObfDereferenceObject(r->Event);
    if (r->Synchronous)
        ReleaseFileObjectLock(r->File);
    ObfDereferenceObject(r->File);
    return status;
}

static PIRP AllocateRequestIrp(IOP_REQUEST *r, PIO_STATUS_BLOCK iosb, PIO_APC_ROUTINE apc, PVOID apcContext, UCHAR major) {
    r->File->Event.Header.SignalState = 0;
    PIRP irp = IoAllocateIrp(r->Device->StackSize);
    if (!irp)
        return nullptr;
    irp->Tail.Overlay.OriginalFileObject = r->File;
    irp->Tail.Overlay.Thread = KeGetCurrentThread();
    irp->UserEvent = r->Event;
    irp->UserIosb = iosb;
    irp->Overlay.AsynchronousParameters.UserApcRoutine = apc;
    irp->Overlay.AsynchronousParameters.UserApcContext = apcContext;
    irp->Flags = IRP_DEFER_IO_COMPLETION;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = major;
    stack->FileObject = r->File;
    return irp;
}

// A deferred request that its driver did not leave pending is completed here; any other is completed by the driver's IofCompleteRequest, through the APC.
// Whether it is deferred is read before the driver gets it: afterwards the request may be gone. The wait is never alertable, whatever ALERTABLE_IO says
// (spec/stock/11 §5).
static NTSTATUS SynchronousServiceTail(IOP_REQUEST *r, PIRP irp) {
    QueueThreadIrp(irp);
    bool deferred = irp->Flags & IRP_DEFER_IO_COMPLETION;
    NTSTATUS status = IofCallDriver(r->Device, irp);
    if (deferred && status != STATUS_PENDING)
        CompleteRequestInline(irp, r->File);
    if (r->Synchronous) {
        if (status == STATUS_PENDING) {
            KeWaitForSingleObject(&r->File->Event, Executive, KernelMode, FALSE, nullptr);
            status = r->File->FinalStatus;
        }
        ReleaseFileObjectLock(r->File);
    }
    return status;
}

static NTSTATUS ReadWrite(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer,
                          ULONG Length, PLARGE_INTEGER ByteOffset, PFILE_SEGMENT_ELEMENT Segments, UCHAR major) {
    PFILE_OBJECT f;
    NTSTATUS status = ObReferenceObjectByHandle(FileHandle, &IoFileObjectType, (PVOID *)&f);
    if (!NT_SUCCESS(status))
        return status;
    bool write = major == IRP_MJ_WRITE;
    if (!(write ? f->WriteAccess : f->ReadAccess)) {
        ObfDereferenceObject(f);
        return STATUS_ACCESS_DENIED;
    }
    if (f->CompletionContext && ApcRoutine) {
        ObfDereferenceObject(f);
        return STATUS_INVALID_PARAMETER;
    }
    LARGE_INTEGER offset;
    offset.QuadPart = 0;
    bool haveOffset = ByteOffset != nullptr;
    if (haveOffset)
        offset = *ByteOffset;
    if (!(f->Flags & FO_SYNCHRONOUS_IO) && !haveOffset) {
        ObfDereferenceObject(f);
        return STATUS_INVALID_PARAMETER;
    }
    ObfDereferenceObject(f); // re-referenced below with the event
    IOP_REQUEST r;
    status = BeginRequest(FileHandle, Event, &r);
    if (!NT_SUCCESS(status))
        return status;
    if (r.Synchronous &&
        (!haveOffset || (offset.HighPart == -1 && offset.LowPart == FILE_USE_FILE_POINTER_POSITION_LOW)))
        offset = r.File->CurrentByteOffset;
    bool writeToEnd = write && offset.HighPart == -1 && offset.LowPart == 0xFFFFFFFF;
    if (offset.HighPart < 0 && !writeToEnd)
        return AbortRequest(&r, STATUS_INVALID_PARAMETER);
    PIRP irp = AllocateRequestIrp(&r, IoStatusBlock, ApcRoutine, ApcContext, major);
    if (!irp)
        return AbortRequest(&r, STATUS_INSUFFICIENT_RESOURCES);
    irp->UserBuffer = Buffer;
    irp->SegmentArray = Segments;
    if (!Segments && (r.Device->Flags & DO_DIRECT_IO) && Length)
        LockUserBuffer(irp, Length);
    // Non-cached: files opened without intermediate buffering, and every scatter/gather transfer (spec/stock/04b).
    irp->Flags |= (write ? IRP_WRITE_OPERATION : IRP_READ_OPERATION) | (((r.File->Flags & FO_NO_INTERMEDIATE_BUFFERING) || Segments) ? IRP_NOCACHE : 0);
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->Parameters.Read.Length = Length;
    stack->Parameters.Read.BufferOffset = 0;
    stack->Parameters.Read.ByteOffset = offset;
#if XK_DEBUG_SERIAL
    PDEVICE_OBJECT device = r.Device;
    status = SynchronousServiceTail(&r, irp);
    if (!NT_SUCCESS(status) && status != STATUS_END_OF_FILE) {
        XK_SERIAL("io: %s of %lx bytes at %lx on device type %u failed %08lx\n", write ? "write" : "read", Length, offset.LowPart, (unsigned)device->DeviceType,
                  (ULONG)status);
    }
    return status;
#else
    return SynchronousServiceTail(&r, irp);
#endif
}

XBAPI NTSTATUS NTAPI NtReadFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer,
                                ULONG Length, PLARGE_INTEGER ByteOffset) {
    return ReadWrite(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, Buffer, Length, ByteOffset, nullptr, IRP_MJ_READ);
}

XBAPI NTSTATUS NTAPI NtWriteFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer,
                                 ULONG Length, PLARGE_INTEGER ByteOffset) {
    return ReadWrite(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, Buffer, Length, ByteOffset, nullptr, IRP_MJ_WRITE);
}

XBAPI NTSTATUS NTAPI NtReadFileScatter(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
                                       PFILE_SEGMENT_ELEMENT SegmentArray, ULONG Length, PLARGE_INTEGER ByteOffset) {
    return ReadWrite(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, nullptr, Length, ByteOffset, SegmentArray, IRP_MJ_READ);
}

XBAPI NTSTATUS NTAPI NtWriteFileGather(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
                                       PFILE_SEGMENT_ELEMENT SegmentArray, ULONG Length, PLARGE_INTEGER ByteOffset) {
    return ReadWrite(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, nullptr, Length, ByteOffset, SegmentArray, IRP_MJ_WRITE);
}

static NTSTATUS ControlFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, ULONG Code,
                            PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer, ULONG OutputBufferLength, UCHAR major) {
    IOP_REQUEST r;
    NTSTATUS status = BeginRequest(FileHandle, Event, &r);
    if (!NT_SUCCESS(status))
        return status;
    if (r.File->CompletionContext && ApcRoutine)
        return AbortRequest(&r, STATUS_INVALID_PARAMETER);
    PIRP irp = AllocateRequestIrp(&r, IoStatusBlock, ApcRoutine, ApcContext, major);
    if (!irp)
        return AbortRequest(&r, STATUS_INSUFFICIENT_RESOURCES);
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->Parameters.DeviceIoControl.OutputBufferLength = OutputBufferLength;
    stack->Parameters.DeviceIoControl.InputBuffer = InputBuffer;
    stack->Parameters.DeviceIoControl.InputBufferLength = InputBufferLength;
    stack->Parameters.DeviceIoControl.IoControlCode = Code;
    irp->UserBuffer = OutputBuffer;
    if (major == IRP_MJ_DEVICE_CONTROL)
        irp->Flags &= ~IRP_DEFER_IO_COMPLETION; // only NtFsControlFile defers (spec/stock/11 §5)
    ULONG method = Code & 3;
    if ((method == 1 || method == 2) && OutputBuffer && OutputBufferLength)
        LockUserBuffer(irp, OutputBufferLength);
    return SynchronousServiceTail(&r, irp);
}

XBAPI NTSTATUS NTAPI NtDeviceIoControlFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
                                           ULONG IoControlCode, PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer, ULONG OutputBufferLength) {
    return ControlFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, IoControlCode, InputBuffer, InputBufferLength, OutputBuffer,
                       OutputBufferLength, IRP_MJ_DEVICE_CONTROL);
}

XBAPI NTSTATUS NTAPI NtFsControlFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
                                     ULONG FsControlCode, PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer, ULONG OutputBufferLength) {
    return ControlFile(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, FsControlCode, InputBuffer, InputBufferLength, OutputBuffer,
                       OutputBufferLength, IRP_MJ_FILE_SYSTEM_CONTROL);
}

XBAPI NTSTATUS NTAPI NtQueryDirectoryFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
                                          PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS FileInformationClass, POBJECT_STRING FileName,
                                          BOOLEAN RestartScan) {
    if (FileInformationClass != FileDirectoryInformation && FileInformationClass != FileFullDirectoryInformation &&
        FileInformationClass != FileBothDirectoryInformation && FileInformationClass != FileNamesInformation)
        return STATUS_INVALID_INFO_CLASS;
    IOP_REQUEST r;
    NTSTATUS status = BeginRequest(FileHandle, Event, &r);
    if (!NT_SUCCESS(status))
        return status;
    if (r.File->CompletionContext && ApcRoutine)
        return AbortRequest(&r, STATUS_INVALID_PARAMETER);
    PIRP irp = AllocateRequestIrp(&r, IoStatusBlock, ApcRoutine, ApcContext, IRP_MJ_DIRECTORY_CONTROL);
    if (!irp)
        return AbortRequest(&r, STATUS_INSUFFICIENT_RESOURCES);
    irp->UserBuffer = FileInformation;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->MinorFunction = 1; // IRP_MN_QUERY_DIRECTORY
    stack->Flags = (UCHAR)((RestartScan ? SL_RESTART_SCAN : 0) | SL_RETURN_SINGLE_ENTRY);
    stack->Parameters.QueryDirectory.Length = Length;
    stack->Parameters.QueryDirectory.FileName = FileName;
    stack->Parameters.QueryDirectory.FileInformationClass = FileInformationClass;
    return SynchronousServiceTail(&r, irp);
}

// --- Information classes (minimum lengths from the reference tables; 0 = not supported)

static const UCHAR QueryOperationLength[FileMaximumInformation] = {
    0, 0, 0, 0, 40, 24, 8, 4, 0, 8, 0, 0, 0, 0, 8, 0, 4, 4, 104, 0, 0, 8, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 56, 8,
    0};
static const UCHAR SetOperationLength[FileMaximumInformation] = {
    0, 0, 0, 0, 40, 0, 0, 0, 0, 0, 16, 16, 0, 1, 8, 0, 4, 0, 0, 8, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 16, 0, 0, 0, 0,
    0};
static bool SetNeedsWriteAccess(ULONG c) {
    return c == FileAllocationInformation || c == FileEndOfFileInformation || c == FileMoveClusterInformation;
}

static ULONG FileMode(PFILE_OBJECT f) {
    ULONG mode = 0;
    if (f->Flags & FO_SEQUENTIAL_ONLY)
        mode |= FILE_SEQUENTIAL_ONLY;
    if (f->Flags & FO_NO_INTERMEDIATE_BUFFERING)
        mode |= FILE_NO_INTERMEDIATE_BUFFERING;
    if (f->Flags & FO_SYNCHRONOUS_IO)
        mode |= (f->Flags & FO_ALERTABLE_IO) ? FILE_SYNCHRONOUS_IO_ALERT : FILE_SYNCHRONOUS_IO_NONALERT;
    return mode;
}

// Query/set through an IRP. Asynchronous file objects still behave synchronously: wait on a local event.
static NTSTATUS InformationIrp(IOP_REQUEST *r, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, ULONG Class, UCHAR major,
                               PFILE_OBJECT Target = nullptr) {
    KEVENT event;
    IO_STATUS_BLOCK localIosb;
    PIRP irp = AllocateRequestIrp(r, IoStatusBlock, nullptr, nullptr, major);
    if (!irp)
        return AbortRequest(r, STATUS_INSUFFICIENT_RESOURCES);
    if (!r->Synchronous) {
        KeInitializeEvent(&event, NotificationEvent, FALSE);
        irp->UserEvent = &event;
        irp->UserIosb = &localIosb;
        irp->Flags |= IRP_SYNCHRONOUS_API;
    }
    irp->UserBuffer = Buffer;
    PIO_STACK_LOCATION stack = IoGetNextIrpStackLocation(irp);
    stack->Parameters.QueryFile.Length = Length;
    stack->Parameters.QueryFile.FileInformationClass = (FILE_INFORMATION_CLASS)Class;
    if (major == IRP_MJ_SET_INFORMATION)
        stack->Parameters.SetFile.FileObject = Target;
    QueueThreadIrp(irp);
    NTSTATUS status = IofCallDriver(r->Device, irp);
    if (status == STATUS_PENDING) {
        if (!r->Synchronous) {
            core::WaitForObject(&event);
            *IoStatusBlock = localIosb;
            return localIosb.Status;
        }
        core::WaitForObject(&r->File->Event);
        status = r->File->FinalStatus;
    } else {
        if (!r->Synchronous)
            irp->UserEvent = nullptr; // nothing to wake: completing inline
        irp->UserIosb = IoStatusBlock;
        CompleteRequestInline(irp, r->File);
    }
    if (r->Synchronous)
        ReleaseFileObjectLock(r->File);
    return status;
}

XBAPI NTSTATUS NTAPI NtQueryInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock, PVOID FileInformation, ULONG Length,
                                            FILE_INFORMATION_CLASS FileInformationClass) {
    ULONG c = FileInformationClass;
    if (c >= FileMaximumInformation || !QueryOperationLength[c])
        return STATUS_INVALID_INFO_CLASS;
    if (Length < QueryOperationLength[c])
        return STATUS_INFO_LENGTH_MISMATCH;
    IOP_REQUEST r;
    NTSTATUS status = BeginRequest(FileHandle, nullptr, &r);
    if (!NT_SUCCESS(status))
        return status;
    if (c == FilePositionInformation && r.Synchronous) {
        ((FILE_POSITION_INFORMATION *)FileInformation)->CurrentByteOffset = r.File->CurrentByteOffset;
        IoStatusBlock->Status = STATUS_SUCCESS;
        IoStatusBlock->Information = sizeof(FILE_POSITION_INFORMATION);
        return AbortRequest(&r, STATUS_SUCCESS);
    }
    if (c == FileModeInformation || c == FileAlignmentInformation) {
        *(PULONG)FileInformation = c == FileModeInformation ? FileMode(r.File) : r.Device->AlignmentRequirement;
        IoStatusBlock->Status = STATUS_SUCCESS;
        IoStatusBlock->Information = sizeof(ULONG);
        return AbortRequest(&r, STATUS_SUCCESS);
    }
    return InformationIrp(&r, IoStatusBlock, FileInformation, Length, c, IRP_MJ_QUERY_INFORMATION);
}

XBAPI NTSTATUS NTAPI NtSetInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock, PVOID FileInformation, ULONG Length,
                                          FILE_INFORMATION_CLASS FileInformationClass) {
    ULONG c = FileInformationClass;
    if (c >= FileMaximumInformation || !SetOperationLength[c])
        return STATUS_INVALID_INFO_CLASS;
    if (Length < SetOperationLength[c])
        return STATUS_INFO_LENGTH_MISMATCH;
    if ((c == FilePositionInformation || c == FileAllocationInformation || c == FileEndOfFileInformation) && ((PLARGE_INTEGER)FileInformation)->HighPart < 0)
        return STATUS_INVALID_PARAMETER;
    IOP_REQUEST r;
    NTSTATUS status = BeginRequest(FileHandle, nullptr, &r);
    if (!NT_SUCCESS(status))
        return status;
    if (SetNeedsWriteAccess(c) && !r.File->WriteAccess)
        return AbortRequest(&r, STATUS_ACCESS_DENIED);
    PFILE_OBJECT f = r.File;
    auto done = [&](NTSTATUS s) {
        if (NT_SUCCESS(s)) {
            IoStatusBlock->Status = s;
            IoStatusBlock->Information = 0;
        }
        return AbortRequest(&r, s);
    };
    if (c == FilePositionInformation && r.Synchronous) {
        LARGE_INTEGER pos = ((FILE_POSITION_INFORMATION *)FileInformation)->CurrentByteOffset;
        // Unbuffered files may only seek to sector-aligned positions.
        if ((f->Flags & FO_NO_INTERMEDIATE_BUFFERING) && r.Device->SectorSize && (pos.LowPart & (r.Device->SectorSize - 1)))
            return done(STATUS_INVALID_PARAMETER);
        f->CurrentByteOffset = pos;
        return done(STATUS_SUCCESS);
    }
    if (c == FileModeInformation) {
        ULONG mode = *(PULONG)FileInformation;
        bool syncMode = mode & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT);
        if ((mode & ~(FILE_WRITE_THROUGH | FILE_SEQUENTIAL_ONLY | FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)) || syncMode != r.Synchronous ||
                      (mode & 0x30) == 0x30)
            return done(STATUS_INVALID_PARAMETER);
        f->Flags = (UCHAR)((f->Flags & ~FO_SEQUENTIAL_ONLY) | ((mode & FILE_SEQUENTIAL_ONLY) ? FO_SEQUENTIAL_ONLY : 0));
        if (r.Synchronous) {
            f->Flags = (UCHAR)((f->Flags & ~FO_ALERTABLE_IO) | ((mode & FILE_SYNCHRONOUS_IO_ALERT) ? FO_ALERTABLE_IO : 0));
        }
        return done(STATUS_SUCCESS);
    }
    if (c == FileCompletionInformation) {
        if (f->CompletionContext || r.Synchronous)
            return done(STATUS_INVALID_PARAMETER);
        auto info = (FILE_COMPLETION_INFORMATION *)FileInformation;
        PVOID port;
        status = ObReferenceObjectByHandle(info->Port, &IoCompletionObjectType, &port);
        if (!NT_SUCCESS(status))
            return done(status);
        auto ctx = (PIO_COMPLETION_CONTEXT)ExAllocatePoolWithTag(sizeof(IO_COMPLETION_CONTEXT), 'cCoI');
        if (!ctx) {
            ObfDereferenceObject(port);
            return done(STATUS_INSUFFICIENT_RESOURCES);
        }
        ctx->Port = port;
        ctx->Key = info->Key;
        PIO_COMPLETION_CONTEXT expected = nullptr;
        if (__atomic_compare_exchange_n(&f->CompletionContext, &expected, ctx, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            return done(STATUS_SUCCESS);
        ExFreePool(ctx);
        ObfDereferenceObject(port);
        return done(STATUS_INVALID_PARAMETER);
    }
    // Rename to a full path ("\\...") or relative to RootDirectory: the target's directory is opened first (IO_OPEN_TARGET_DIRECTORY), must be on the same
    // volume, and goes to the file system with the request; the handle is closed afterwards. A plain name renames in place (resolved in the FSD).
    HANDLE targetHandle = nullptr;
    PFILE_OBJECT target = nullptr;
    if (c == FileRenameInformation) {
        auto info = (FILE_RENAME_INFORMATION *)FileInformation;
        if ((info->FileName.Length && info->FileName.Buffer[0] == '\\') || info->RootDirectory) {
            OBJECT_ATTRIBUTES oa = {info->RootDirectory, &info->FileName, OBJ_CASE_INSENSITIVE};
            IO_STATUS_BLOCK iosb;
            status = IoCreateFile(&targetHandle, SYNCHRONIZE | FILE_WRITE_DATA, &oa, &iosb, nullptr, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                  FILE_OPEN_FOR_BACKUP_INTENT, IO_NO_PARAMETER_CHECKING | IO_OPEN_TARGET_DIRECTORY | IO_FORCE_ACCESS_CHECK);
            if (!NT_SUCCESS(status))
                return AbortRequest(&r, status);
            status = ObReferenceObjectByHandle(targetHandle, &IoFileObjectType, (PVOID *)&target);
            if (NT_SUCCESS(status)) {
                ObfDereferenceObject(target); // the handle keeps it
                if (target->DeviceObject != f->DeviceObject)
                    status = STATUS_NOT_SAME_DEVICE;
            }
            if (!NT_SUCCESS(status)) {
                NtClose(targetHandle);
                return AbortRequest(&r, status);
            }
        }
    }
    status = InformationIrp(&r, IoStatusBlock, FileInformation, Length, c, IRP_MJ_SET_INFORMATION, target);
    if (targetHandle)
        NtClose(targetHandle);
    return status;
}

XBAPI NTSTATUS NTAPI NtQueryVolumeInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock, PVOID FsInformation, ULONG Length,
                                                  FS_INFORMATION_CLASS FsInformationClass) {
    if (FsInformationClass <= 0 || FsInformationClass >= FileFsMaximumInformation)
        return STATUS_INVALID_INFO_CLASS;
    IOP_REQUEST r;
    NTSTATUS status = BeginRequest(FileHandle, nullptr, &r);
    if (!NT_SUCCESS(status))
        return status;
    return InformationIrp(&r, IoStatusBlock, FsInformation, Length, FsInformationClass, IRP_MJ_QUERY_VOLUME_INFORMATION);
}

XBAPI NTSTATUS NTAPI NtFlushBuffersFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock) {
    IOP_REQUEST r;
    NTSTATUS status = BeginRequest(FileHandle, nullptr, &r);
    if (!NT_SUCCESS(status))
        return status;
    // No access is asked of the handle, as on the stock kernel (its answers to the conformance title): a flush through a handle opened for reading,
    // a folder's or the volume's succeeds; a disc file's driver refuses it.
    return InformationIrp(&r, IoStatusBlock, nullptr, 0, 0, IRP_MJ_FLUSH_BUFFERS);
}

// Kernel-mode queries on a referenced file object.
static NTSTATUS QueryObject(PFILE_OBJECT FileObject, ULONG Class, ULONG Length, PVOID Buffer, PULONG Returned, UCHAR major) {
    ObfReferenceObject(FileObject);
    IOP_REQUEST r = {FileObject, FileObject->DeviceObject, nullptr, (FileObject->Flags & FO_SYNCHRONOUS_IO) != 0};
    if (r.Synchronous)
        AcquireFileObjectLock(FileObject);
    IO_STATUS_BLOCK iosb;
    iosb.Information = 0;
    NTSTATUS status = InformationIrp(&r, &iosb, Buffer, Length, Class, major);
    if (Returned)
        *Returned = iosb.Information;
    return status;
}

XBAPI NTSTATUS NTAPI IoQueryFileInformation(PFILE_OBJECT FileObject, FILE_INFORMATION_CLASS FileInformationClass, ULONG Length, PVOID FileInformation,
                                            PULONG ReturnedLength) {
    return QueryObject(FileObject, FileInformationClass, Length, FileInformation, ReturnedLength, IRP_MJ_QUERY_INFORMATION);
}

XBAPI NTSTATUS NTAPI IoQueryVolumeInformation(PFILE_OBJECT FileObject, FS_INFORMATION_CLASS FsInformationClass, ULONG Length, PVOID FsInformation,
                                              PULONG ReturnedLength) {
    return QueryObject(FileObject, FsInformationClass, Length, FsInformation, ReturnedLength, IRP_MJ_QUERY_VOLUME_INFORMATION);
}

XBAPI NTSTATUS NTAPI NtDeleteFile(POBJECT_ATTRIBUTES ObjectAttributes) {
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status = IoCreateFile(&h, DELETE, ObjectAttributes, &iosb, nullptr, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN,
                                   FILE_SYNCHRONOUS_IO_NONALERT, 0);
    if (!NT_SUCCESS(status))
        return status;
    FILE_DISPOSITION_INFORMATION d = {TRUE};
    status = NtSetInformationFile(h, &iosb, &d, sizeof(d), FileDispositionInformation);
    NtClose(h);
    return status;
}

XBAPI NTSTATUS NTAPI NtQueryFullAttributesFile(POBJECT_ATTRIBUTES ObjectAttributes, PFILE_NETWORK_OPEN_INFORMATION FileInformation) {
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status = IoCreateFile(&h, FILE_READ_ATTRIBUTES, ObjectAttributes, &iosb, nullptr, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, 0);
    if (!NT_SUCCESS(status))
        return status;
    status = NtQueryInformationFile(h, &iosb, FileInformation, sizeof(*FileInformation), FileNetworkOpenInformation);
    NtClose(h);
    return status;
}

// --- Completion ports (spec/stock/11 §6)

struct IO_MINI_COMPLETION_PACKET {
    LIST_ENTRY ListEntry;
    ULONG PacketType; // 1 (an IRP has 0 at the same offset)
    PVOID KeyContext;
    PVOID ApcContext;
    NTSTATUS IoStatus;
    ULONG_PTR IoStatusInformation;
};
static_assert(sizeof(IO_MINI_COMPLETION_PACKET) == 0x1C);

static void FreeCompletionEntry(PLIST_ENTRY e) {
    auto mini = CONTAINING_RECORD(e, IO_MINI_COMPLETION_PACKET, ListEntry);
    if (mini->PacketType)
        ExFreePool(mini);
    else
        IoFreeIrp(CONTAINING_RECORD(e, IRP, Tail.Overlay.ListEntry));
}

void NTAPI DeleteIoCompletion(PVOID Object) {
    PLIST_ENTRY head = KeRundownQueue((PKQUEUE)Object);
    if (!head)
        return;
    PLIST_ENTRY e = head;
    do {
        PLIST_ENTRY next = e->Flink;
        FreeCompletionEntry(e);
        e = next;
    } while (e != head);
}

XBAPI NTSTATUS NTAPI NtCreateIoCompletion(PHANDLE IoCompletionHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, ULONG Count) {
    PKQUEUE q;
    NTSTATUS status = ObCreateObject(&IoCompletionObjectType, ObjectAttributes, sizeof(KQUEUE), (PVOID *)&q);
    if (!NT_SUCCESS(status))
        return status;
    KeInitializeQueue(q, Count);
    return ObInsertObject(q, ObjectAttributes, 0, IoCompletionHandle);
}

XBAPI NTSTATUS NTAPI IoSetIoCompletion(PVOID IoCompletion, PVOID KeyContext, PVOID ApcContext, NTSTATUS IoStatus, ULONG_PTR IoStatusInformation) {
    auto p = (IO_MINI_COMPLETION_PACKET *)ExAllocatePoolWithTag(sizeof(IO_MINI_COMPLETION_PACKET), ' pcI');
    if (!p)
        return STATUS_INSUFFICIENT_RESOURCES;
    p->PacketType = 1;
    p->KeyContext = KeyContext;
    p->ApcContext = ApcContext;
    p->IoStatus = IoStatus;
    p->IoStatusInformation = IoStatusInformation;
    KeInsertQueue((PKQUEUE)IoCompletion, &p->ListEntry);
    return STATUS_SUCCESS;
}

XBAPI NTSTATUS NTAPI NtSetIoCompletion(HANDLE IoCompletionHandle, PVOID KeyContext, PVOID ApcContext, NTSTATUS IoStatus, ULONG_PTR IoStatusInformation) {
    PVOID q;
    NTSTATUS status = ObReferenceObjectByHandle(IoCompletionHandle, &IoCompletionObjectType, &q);
    if (!NT_SUCCESS(status))
        return status;
    status = IoSetIoCompletion(q, KeyContext, ApcContext, IoStatus, IoStatusInformation);
    ObfDereferenceObject(q);
    return status;
}

XBAPI NTSTATUS NTAPI NtRemoveIoCompletion(HANDLE IoCompletionHandle, PVOID *KeyContext, PVOID *ApcContext, PIO_STATUS_BLOCK IoStatusBlock,
                                          PLARGE_INTEGER Timeout) {
    PVOID q;
    NTSTATUS status = ObReferenceObjectByHandle(IoCompletionHandle, &IoCompletionObjectType, &q);
    if (!NT_SUCCESS(status))
        return status;
    PLIST_ENTRY e = KeRemoveQueue((PKQUEUE)q, KernelMode, Timeout);
    if ((ULONG)e == (ULONG)STATUS_TIMEOUT || (ULONG)e == (ULONG)STATUS_USER_APC) {
        status = (NTSTATUS)(ULONG)e;
    } else {
        auto mini = CONTAINING_RECORD(e, IO_MINI_COMPLETION_PACKET, ListEntry);
        if (mini->PacketType) {
            *KeyContext = mini->KeyContext;
            *ApcContext = mini->ApcContext;
            IoStatusBlock->Status = mini->IoStatus;
            IoStatusBlock->Information = mini->IoStatusInformation;
            ExFreePool(mini);
        } else {
            PIRP irp = CONTAINING_RECORD(e, IRP, Tail.Overlay.ListEntry);
            *KeyContext = irp->Tail.CompletionKey;
            *ApcContext = irp->Overlay.AsynchronousParameters.UserApcContext;
            *IoStatusBlock = irp->IoStatus;
            IoFreeIrp(irp);
        }
        status = STATUS_SUCCESS;
    }
    ObfDereferenceObject(q);
    return status;
}

struct IO_COMPLETION_BASIC_INFORMATION {
    LONG Depth;
};

XBAPI NTSTATUS NTAPI NtQueryIoCompletion(HANDLE IoCompletionHandle, IO_COMPLETION_BASIC_INFORMATION *Information) {
    PKQUEUE q;
    NTSTATUS status = ObReferenceObjectByHandle(IoCompletionHandle, &IoCompletionObjectType, (PVOID *)&q);
    if (!NT_SUCCESS(status))
        return status;
    Information->Depth = q->Header.SignalState;
    ObfDereferenceObject(q);
    return STATUS_SUCCESS;
}

// Converts the I/O status to a Win32 error for XAPI completion routines (ordinal 232).
XBAPI void NTAPI NtUserIoApcDispatcher(PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, ULONG Reserved) {
    ULONG error = 0, bytes = 0;
    if (((ULONG)IoStatusBlock->Status & 0xC0000000) == 0xC0000000)
        error = RtlNtStatusToDosError(IoStatusBlock->Status);
    else
        bytes = IoStatusBlock->Information;
    ((void(NTAPI *)(ULONG, ULONG, PIO_STATUS_BLOCK))ApcContext)(error, bytes, IoStatusBlock);
}

// --- OXOS's own files, by path (io.h)

NTSTATUS CreateFile(const char *Path, ACCESS_MASK Access, ULONG Share, ULONG Disposition, ULONG Options, HANDLE *File, ULONGLONG Size) {
    OBJECT_STRING name = objects::ObjectName(Path);
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER allocation;
    allocation.QuadPart = (LONGLONG)Size;
    ULONG fileAttributes = Options & FILE_DIRECTORY_FILE ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    return NtCreateFile(File, Access | SYNCHRONIZE, &attributes, &iosb, Size ? &allocation : nullptr, fileAttributes, Share, Disposition,
                        Options | FILE_SYNCHRONOUS_IO_NONALERT);
}

NTSTATUS OpenFile(const char *Path, ACCESS_MASK Access, ULONG Share, ULONG Options, HANDLE *File) {
    return CreateFile(Path, Access, Share, FILE_OPEN, Options, File);
}

NTSTATUS DeleteFile(const char *Path) {
    OBJECT_STRING name = objects::ObjectName(Path);
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    return NtDeleteFile(&attributes);
}

NTSTATUS RenameFile(HANDLE File, const char *NewName, bool Replace) {
    FILE_RENAME_INFORMATION rename = {Replace, nullptr, objects::ObjectName(NewName)};
    IO_STATUS_BLOCK iosb;
    return NtSetInformationFile(File, &iosb, &rename, sizeof(rename), FileRenameInformation);
}

bool PathExists(const char *Path) {
    HANDLE file;
    if (!NT_SUCCESS(OpenFile(Path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, &file)))
        return false;
    NtClose(file);
    return true;
}

} // namespace xk::io
