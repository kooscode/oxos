// IDE hard disk: identification, partition devices, DMA transfers, IOCTLs (spec/stock/04 §2, §4, §5), 48-bit addressing for disks over 128 GiB
// (spec/oxos_internal/04_lba48.md).
#include <storage/storage.h>
#include <user_interface/user_interface.h>
#include <diagnostics/diagnostics.h>
#include <arch/arch.h>
#include <hardware/chipset/chipset.h>
#include <runtime/runtime.h>
#include <crypto/crypto.h>
#include <titles/titles.h>
#include <hardware/ide/ide.h>
#include <storage/storage.h>

// The disk's exported variables (spec/stock/04 §4): outside the namespace, with the names titles import. What the cold boot's IDENTIFY found is kept across
// quick reboots, which send the disk no command (spec/stock/29 §3).
XK_PERSIST static char DiskModel[40], DiskSerial[20]; // the IDENTIFY strings HalDiskModelNumber and HalDiskSerialNumber name
ULONG HalDiskCachePartitionCount = 3;                 // X, Y, Z
STRING HalDiskModelNumber = {0, sizeof(DiskModel), DiskModel};
STRING HalDiskSerialNumber = {0, sizeof(DiskSerial), DiskSerial};

namespace xk::hardware::ide {

XK_PERSIST ULONGLONG DiskLengthInSectors;
XK_PERSIST BOOLEAN DiskSupportsLba48, DiskSecurityUnlocked;
XK_PERSIST volatile USHORT DiskSecurityWord; // IDENTIFY word 128, for diagnostics

void DiskModelLine(char *Line, ULONG Size) {
    ULONG n = HalDiskModelNumber.Length;
    while (n && HalDiskModelNumber.Buffer[n - 1] == ' ')
        n--;
    if (n)
        snprintf(Line, Size, "Disk: %.*s", (int)(n > 39 ? 39 : n), HalDiskModelNumber.Buffer);
    else
        Line[0] = 0;
}

static PDEVICE_OBJECT DiskPartitionTable[IDE_MAX_PARTITIONS];

struct IDE_DISK_DEVICE {
    IDE_DISK_EXTENSION Extension;
    UCHAR Kind;
};

// On an exFAT disk (disk_layout.cpp), Partition1-6 are folders of the exFAT volume (the file system mounts them through FolderOfPartition), and Partition0's
// retail reserved area (bytes 0-0x7FFFF: refurb record, cache database) lives at disk sectors 1024-2047, before the volume or in its
// unused space before its FAT.
constexpr LONGLONG IDE_RESERVED_LENGTH = 0x80000, IDE_RESERVED_AT = 1024 * 512;
static const char *const DiskFolders[] = {nullptr, "E", "C", "X", "Y", "Z", "F"}; // folder of Partition1-6

constexpr ULONG IDE_MAX_TRANSFER = 0x20000;

static UCHAR DiskKind(PDEVICE_OBJECT dev) {
    return ((IDE_DISK_DEVICE *)dev->DeviceExtension)->Kind;
}

static NTSTATUS NTAPI DiskCreateClose(PDEVICE_OBJECT, PIRP Irp) {
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IofCompleteRequest(Irp, 0);
    return STATUS_SUCCESS;
}

static PIDE_DISK_EXTENSION DiskExtension(PDEVICE_OBJECT dev) {
    return (PIDE_DISK_EXTENSION)dev->DeviceExtension;
}

// READ/WRITE: sector-aligned, inside the partition. The stack location is rewritten for the transfer: Read.ByteOffset.QuadPart = absolute LBA, Read.CacheBuffer
// = current buffer address.
static NTSTATUS NTAPI DiskReadWrite(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PPARTITION_INFORMATION part = &DiskExtension(DeviceObject)->PartitionInformation;
    ULONG len = s->Parameters.Read.Length;
    LONGLONG offset = s->Parameters.Read.ByteOffset.QuadPart;
    PUCHAR buffer = (PUCHAR)Irp->UserBuffer + s->Parameters.Read.BufferOffset;
    UCHAR kind = DiskKind(DeviceObject);
    // Partition0 on an exFAT disk: the reserved area only.
    bool remap = storage::DiskHasEXFATLayout && kind == IDE_KIND_PARTITION;
    // Writes refused on a foreign disk, and after a format or a partition delete until the next boot (the old partitions' file systems would write into the new
    // layout); the whole-disk device writes the new layout.
    bool foreignWrite = (storage::DiskHasForeignLayout || storage::DiskReformatted) && s->MajorFunction == IRP_MJ_WRITE && kind != IDE_KIND_PHYSICAL;
    if (kind == IDE_KIND_FOLDER || (remap && offset + len > IDE_RESERVED_LENGTH) || foreignWrite) {
        Irp->IoStatus.Status = kind == IDE_KIND_FOLDER ? STATUS_INVALID_DEVICE_REQUEST
                               : foreignWrite          ? (NTSTATUS)0xC00000A2 // STATUS_MEDIA_WRITE_PROTECTED
                                                       : STATUS_INVALID_PARAMETER;
        Irp->IoStatus.Information = 0;
        NTSTATUS status = Irp->IoStatus.Status;
        IofCompleteRequest(Irp, 0);
        return status;
    }
    if (remap)
        offset += IDE_RESERVED_AT;
    if (((ULONG)buffer & 1) || (len & 0x1FF) || (offset & 0x1FF) || offset < 0 ||
        offset + len > (remap ? (LONGLONG)DiskLengthInSectors << 9 : part->PartitionLength.QuadPart) || Irp->SegmentArray) {
        Irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        Irp->IoStatus.Information = 0;
        IofCompleteRequest(Irp, 0);
        return STATUS_INVALID_PARAMETER;
    }
    Irp->IoStatus.Information = len;
    if (!len) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IofCompleteRequest(Irp, 0);
        return STATUS_SUCCESS;
    }
    s->Parameters.Read.ByteOffset.QuadPart = (part->StartingOffset.QuadPart + offset) >> 9;
    s->Parameters.Read.CacheBuffer = buffer;
    IoMarkIrpPending(Irp);
    StartIdePacket(DeviceObject, Irp);
    return STATUS_PENDING;
}

static void DiskCompleteIrp(PIRP Irp, NTSTATUS Status) {
    XK_MARK(NT_SUCCESS(Status) ? "mark: disk IRP done" : "mark: disk IRP failed");
    Irp->IoStatus.Status = Status;
    if (!NT_SUCCESS(Status))
        Irp->IoStatus.Information = 0;
    IofCompleteRequest(Irp, 1 /*IO_DISK_INCREMENT*/);
    StartNextIdePacket();
}

#if XK_BOOT_SELFTEST
volatile ULONG KiTestForceDiskTimeouts; // the next chunks to take as not ready
#endif

// Program the next chunk of the current IRP (DISPATCH_LEVEL).
static void DiskStartTransfer(PIRP Irp) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    ULONG chunk = s->Parameters.Read.Length < IDE_MAX_TRANSFER ? s->Parameters.Read.Length : IDE_MAX_TRANSFER;
    ULONGLONG lba = s->Parameters.Read.ByteOffset.QuadPart;
    ULONG count = chunk >> 9;
    bool read = s->MajorFunction == IRP_MJ_READ;
    // The 28-bit commands address sectors up to 0x0FFFFFFF; a chunk that reaches past it uses the EXT forms.
    bool ext = DiskSupportsLba48 && lba + count > 0x0FFFFFFF;
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    KIRQL old = KfRaiseIrql(ch->InterruptIrql);
    // A disk not ready within 100 ms has timed out, as in the reference (spec/stock/29 §2, §4): the channel is reset, and the chunk tried again once the
    // devices are back, up to the retry limit.
    bool ready = WaitForIdeStatus(IDE_STATUS_BSY | IDE_STATUS_DRDY, IDE_STATUS_DRDY, 100000);
#if XK_BOOT_SELFTEST
    if (KiTestForceDiskTimeouts) {
        KiTestForceDiskTimeouts = KiTestForceDiskTimeouts - 1;
        ready = false;
    }
#endif
    if (!ready) {
        KfLowerIrql(old);
        StartIdeReset(false);
        return;
    }
    if (!ProgramIdeDma(s->Parameters.Read.CacheBuffer, chunk)) {
        KfLowerIrql(old);
        DiskCompleteIrp(Irp, STATUS_IO_DEVICE_ERROR);
        return;
    }
    if (ext) { // each register takes the high byte first, then the low byte
        outb(IDE_DRIVE, 0xE0);
        outb(IDE_COUNT, (UCHAR)(count >> 8)); // 256 sectors = 0x0100 (0 would mean 65536)
        outb(IDE_LBA0, (UCHAR)(lba >> 24));
        outb(IDE_LBA1, (UCHAR)(lba >> 32));
        outb(IDE_LBA2, (UCHAR)(lba >> 40));
        outb(IDE_COUNT, (UCHAR)count);
        outb(IDE_LBA0, (UCHAR)lba);
        outb(IDE_LBA1, (UCHAR)(lba >> 8));
        outb(IDE_LBA2, (UCHAR)(lba >> 16));
        outb(IDE_COMMAND, read ? 0x25 : 0x35); // READ DMA EXT / WRITE DMA EXT
    } else {
        outb(IDE_DRIVE, 0xE0 | ((lba >> 24) & 0x0F));
        outb(IDE_LBA0, (UCHAR)lba);
        outb(IDE_LBA1, (UCHAR)(lba >> 8));
        outb(IDE_LBA2, (UCHAR)(lba >> 16));
        outb(IDE_COUNT, (UCHAR)count); // 0 = 256 sectors
        outb(IDE_COMMAND, read ? 0xC8 : 0xCA); // READ DMA / WRITE DMA
    }
    ch->ExpectingBusMasterInterrupt = TRUE;
    ch->Timeout = 10;
    outb(IDE_BM_COMMAND, read ? 0x09 : 0x01);
    XK_MARK("mark: disk DMA started");
    KfLowerIrql(old);
}

static void NTAPI DiskFinishIo() {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    PIRP irp = ch->CurrentIrp;
    if (!irp)
        return;
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    UCHAR bm, ata = IdeCompletionStatus(&bm);
    if ((ata & (IDE_STATUS_ERR | IDE_STATUS_DF)) || (bm & 2)) {
        if (ch->IoRetries++ < ch->MaximumIoRetries) {
            DiskStartTransfer(irp);
            return;
        }
        DiskCompleteIrp(irp, STATUS_IO_DEVICE_ERROR);
        return;
    }
    ULONG chunk = s->Parameters.Read.Length < IDE_MAX_TRANSFER ? s->Parameters.Read.Length : IDE_MAX_TRANSFER;
    s->Parameters.Read.Length -= chunk;
    if (s->Parameters.Read.Length) {
        s->Parameters.Read.CacheBuffer = (PUCHAR)s->Parameters.Read.CacheBuffer + chunk;
        s->Parameters.Read.ByteOffset.QuadPart += chunk >> 9;
        ch->IoRetries = 0;
        DiskStartTransfer(irp);
        return;
    }
    DiskCompleteIrp(irp, STATUS_SUCCESS);
}

// A chunk that did not interrupt within its time (spec/stock/29 §4): the channel is reset, and the chunk tried again once the devices are back.
static void NTAPI DiskTimeout() {
    StartIdeReset(false);
}

static void DiskPassThrough(PIRP Irp);

// FLUSH CACHE, started from the request queue like every other command, so it never meets a command in flight and waits its turn behind the queued ones
// (it used to be skipped, and reported done, whenever the channel was busy). The command is short: polled, 2 s at most, its error reported.
static void DiskFlushCache(PIRP Irp) {
    KIRQL old = KfRaiseIrql(IdexChannelObject.InterruptIrql);
    outb(IDE_DRIVE, 0xE0);
    outb(IDE_COMMAND, 0xE7);
    bool done = WaitForIdeStatus(IDE_STATUS_BSY, 0, 2000000) && !(inb(IDE_STATUS) & IDE_STATUS_ERR);
    KfLowerIrql(old);
    Irp->IoStatus.Status = done ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
    Irp->IoStatus.Information = 0;
    IofCompleteRequest(Irp, 1);
    StartNextIdePacket();
}

static void NTAPI DiskStartIo(PDEVICE_OBJECT, PIRP Irp) {
    if (IoGetCurrentIrpStackLocation(Irp)->MajorFunction == IRP_MJ_FLUSH_BUFFERS)
        return DiskFlushCache(Irp);
    if (IoGetCurrentIrpStackLocation(Irp)->MajorFunction == IRP_MJ_DEVICE_CONTROL)
        return DiskPassThrough(Irp);
    IdexChannelObject.FinishIoRoutine = DiskFinishIo;
    IdexChannelObject.TimeoutExpiredRoutine = DiskTimeout;
    DiskStartTransfer(Irp);
}

static NTSTATUS CompleteIrpWith(PIRP Irp, NTSTATUS Status, ULONG Information) {
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IofCompleteRequest(Irp, 0);
    return Status;
}

// oz_paulb's LBA48 patch answers this request with the address of its partition table in kernel memory (spec/oxos_internal/45 §10): dashboards read the
// table through it, and take a kernel that refuses it for one without a table, guessing F: and G: from the disk's size.
constexpr ULONG IOCTL_DISK_PARTITION_TABLE_ADDRESS = 0xCAFEBABE;

static PUCHAR BuildDiskPartitionTable();

static NTSTATUS NTAPI DiskDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    ULONG outLen = s->Parameters.DeviceIoControl.OutputBufferLength;
    switch (s->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_DISK_GET_DRIVE_GEOMETRY: {
        if (outLen < sizeof(DISK_GEOMETRY))
            return CompleteIrpWith(Irp, STATUS_BUFFER_TOO_SMALL_IO, 0);
        auto g = (PDISK_GEOMETRY)Irp->UserBuffer;
        g->Cylinders.QuadPart = DiskLengthInSectors;
        g->MediaType = 12; // FixedMedia
        g->TracksPerCylinder = 1;
        g->SectorsPerTrack = 1;
        g->BytesPerSector = 512;
        return CompleteIrpWith(Irp, STATUS_SUCCESS, sizeof(DISK_GEOMETRY));
    }
    case IOCTL_DISK_GET_PARTITION_INFO:
        if (outLen < sizeof(PARTITION_INFORMATION))
            return CompleteIrpWith(Irp, STATUS_BUFFER_TOO_SMALL_IO, 0);
        *(PPARTITION_INFORMATION)Irp->UserBuffer = DiskExtension(DeviceObject)->PartitionInformation;
        return CompleteIrpWith(Irp, STATUS_SUCCESS, sizeof(PARTITION_INFORMATION));
    case IOCTL_DISK_VERIFY: {
        struct VERIFY_INFORMATION {
            LARGE_INTEGER StartingOffset;
            ULONG Length;
        };
        if (s->Parameters.DeviceIoControl.InputBufferLength < sizeof(VERIFY_INFORMATION))
            return CompleteIrpWith(Irp, STATUS_INFO_LENGTH_MISMATCH, 0);
        auto v = (VERIFY_INFORMATION *)s->Parameters.DeviceIoControl.InputBuffer;
        PPARTITION_INFORMATION p = &DiskExtension(DeviceObject)->PartitionInformation;
        bool inside = v->StartingOffset.QuadPart >= 0 && v->StartingOffset.QuadPart + v->Length <= p->PartitionLength.QuadPart;
        return CompleteIrpWith(Irp, inside ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER, 0);
    }
    case IOCTL_IDE_PASS_THROUGH: {
        // The buffer is used in place: input and output must be the same ATA_PASS_THROUGH (16 bytes or more).
        if (Irp->UserBuffer != s->Parameters.DeviceIoControl.InputBuffer || outLen < sizeof(ATA_PASS_THROUGH) ||
            s->Parameters.DeviceIoControl.InputBufferLength < sizeof(ATA_PASS_THROUGH))
            return CompleteIrpWith(Irp, STATUS_INVALID_PARAMETER, 0);
        IoMarkIrpPending(Irp);
        IdexChannelObject.StartPacketRoutine(DeviceObject, Irp);
        return STATUS_PENDING;
    }
    case IOCTL_DISK_PARTITION_TABLE_ADDRESS: {
        // Sub-command 0 only (the first input dword; no input reads as 0), into seven dwords or more.
        auto in = (PULONG)s->Parameters.DeviceIoControl.InputBuffer;
        if (outLen < 7 * sizeof(ULONG) || (s->Parameters.DeviceIoControl.InputBufferLength >= sizeof(ULONG) && in[0] != 0))
            return CompleteIrpWith(Irp, STATUS_INVALID_PARAMETER, 0);
        PUCHAR table = BuildDiskPartitionTable();
        if (!table)
            return CompleteIrpWith(Irp, STATUS_INSUFFICIENT_RESOURCES, 0);
        auto out = (PULONG)Irp->UserBuffer;
        memset(out, 0, 7 * sizeof(ULONG));
        out[0] = 0xCAFEBABE;
        out[1] = 0xBABEFACE;
        out[2] = 3;            // the patch's version
        out[3] = (ULONG)table; // the base the table's offset (dword 6: 0) is added to
        return CompleteIrpWith(Irp, STATUS_SUCCESS, 7 * sizeof(ULONG));
    }
    default:
        return CompleteIrpWith(Irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

// IDE pass-through (spec/stock/04 §5): the task file is written as given (the drive select is ours), PIO data follows in the direction HostSendsData says, and
// the returned registers are copied back. The command itself may fail (status ERR): the IRP still succeeds. Ours polls at the channel IRQL, up to 10 s like the
// reference timeout.
static NTSTATUS DiskExecutePassThrough(ATA_PASS_THROUGH *p) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    KIRQL old = KfRaiseIrql(ch->InterruptIrql);
    NTSTATUS status = STATUS_SUCCESS;
    outb(IDE_DRIVE, 0xA0);
    if (!WaitForIdeStatus(IDE_STATUS_BSY, 0, 1000000)) {
        status = STATUS_IO_TIMEOUT; // the request's caller resets the channel (DiskPassThrough)
    } else {
        outb(IDE_FEATURES, p->IdeReg.bFeaturesReg);
        outb(IDE_COUNT, p->IdeReg.bSectorCountReg);
        outb(IDE_LBA0, p->IdeReg.bSectorNumberReg);
        outb(IDE_LBA1, p->IdeReg.bCylLowReg);
        outb(IDE_LBA2, p->IdeReg.bCylHighReg);
        outb(IDE_COMMAND, p->IdeReg.bCommandReg);
        KeStallExecutionProcessor(1);
        auto data = (PUCHAR)p->DataBuffer;
        ULONG size = p->DataBufferSize;
        if (size && p->IdeReg.bHostSendsData) {
            if (WaitForIdeStatus(IDE_STATUS_BSY | IDE_STATUS_DRQ, IDE_STATUS_DRQ, 10000000)) {
                for (ULONG i = 0; i + 1 < size; i += 2)
                    outw(IDE_DATA, (USHORT)(data[i] | data[i + 1] << 8));
                if (size & 1)
                    outb(IDE_DATA, data[size - 1]);
            }
        } else if (size && WaitForIdeStatus(IDE_STATUS_BSY, 0, 10000000) && (inb(IDE_ALT_STATUS) & IDE_STATUS_DRQ)) {
            for (ULONG i = 0; i + 1 < size; i += 2) {
                USHORT w = inw(IDE_DATA);
                data[i] = (UCHAR)w, data[i + 1] = (UCHAR)(w >> 8);
            }
            if (size & 1)
                data[size - 1] = inb(IDE_DATA);
        }
        WaitForIdeStatus(IDE_STATUS_BSY, 0, 10000000);
        p->IdeReg.bCommandReg = inb(IDE_STATUS); // the returned status
        p->IdeReg.bFeaturesReg = inb(IDE_ERROR);
        p->IdeReg.bSectorCountReg = inb(IDE_COUNT);
        p->IdeReg.bSectorNumberReg = inb(IDE_LBA0);
        p->IdeReg.bCylLowReg = inb(IDE_LBA1);
        p->IdeReg.bCylHighReg = inb(IDE_LBA2);
    }
    KfLowerIrql(old);
    return status;
}

// A disk that stays busy before the command is reset, and the command sent again once it is back (spec/stock/29 §4).
static void DiskPassThrough(PIRP Irp) {
    NTSTATUS status = DiskExecutePassThrough((ATA_PASS_THROUGH *)Irp->UserBuffer);
    if (status == STATUS_IO_TIMEOUT)
        return StartIdeReset(false);
    Irp->IoStatus.Information = IoGetCurrentIrpStackLocation(Irp)->Parameters.DeviceIoControl.OutputBufferLength;
    Irp->IoStatus.Status = status;
    IofCompleteRequest(Irp, 1);
    StartNextIdePacket();
}

static NTSTATUS NTAPI DiskFlush(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    IoMarkIrpPending(Irp);
    StartIdePacket(DeviceObject, Irp); // DiskFlushCache, in its turn
    return STATUS_PENDING;
}

PDEVICE_OBJECT WholeDiskDevice() {
    return DiskPartitionTable[0];
}

DRIVER_OBJECT DiskDriverObject = {
    DiskStartIo,
    nullptr,
    nullptr,
    {DiskCreateClose, DiskCreateClose, DiskReadWrite, DiskReadWrite, IoInvalidDeviceRequest, IoInvalidDeviceRequest, DiskFlush, IoInvalidDeviceRequest,
     IoInvalidDeviceRequest, IoInvalidDeviceRequest, DiskDeviceControl, IoInvalidDeviceRequest, IoInvalidDeviceRequest, IoInvalidDeviceRequest}};

// --- Partition devices

NTSTATUS CreateDiskDevice(ULONG Number, LONGLONG Start, LONGLONG Length, PDEVICE_OBJECT *Out, UCHAR Kind) {
    PDEVICE_OBJECT dev;
    NTSTATUS status = IoCreateDevice(&DiskDriverObject, sizeof(IDE_DISK_DEVICE), nullptr, FILE_DEVICE_DISK, FALSE, &dev);
    if (!NT_SUCCESS(status))
        return status;
    dev->Flags |= 0x44;
    dev->AlignmentRequirement = 1;
    dev->SectorSize = 512;
    PIDE_DISK_EXTENSION ext = DiskExtension(dev);
    ext->DeviceObject = dev;
    ext->PartitionInformation.StartingOffset.QuadPart = Start;
    ext->PartitionInformation.PartitionLength.QuadPart = Length;
    ext->PartitionInformation.HiddenSectors = (ULONG)(Start >> 9);
    ext->PartitionInformation.PartitionNumber = Number;
    ((IDE_DISK_DEVICE *)ext)->Kind = Kind;
    if (Number == 0)
        dev->Flags |= DO_RAW_MOUNT_ONLY; // the whole disk never carries a file system
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    *Out = dev;
    return STATUS_SUCCESS;
}

// The folder partitions of an exFAT disk report the retail places and sizes (F: after E:, the whole volume), so partition queries look as on a retail disk
// (spec §6 of the storage spec).
static void DiskFolderGeometry(ULONG Number, LONGLONG *Start, LONGLONG *Length) {
    static const ULONG starts[] = {0, 0x55F400, 0x465400, 0x400, 0x177400, 0x2EE400, 0xEE8AB0};
    *Start = (LONGLONG)starts[Number] << 9;
    switch (Number) {
    case 1: *Length = 0x1312D6000LL; break;
    case 2: *Length = 0x1F400000; break;
    case 3: case 4: case 5: *Length = 0x2EE00000; break;
    default: *Length = DiskExtension(storage::EXFATVolumeDevice)->PartitionInformation.PartitionLength.QuadPart;
    }
}

static PUCHAR DiskPartitionTableCopy; // the table handed to titles (IOCTL_DISK_PARTITION_TABLE_ADDRESS): pool memory, allocated at the first request

// The partitions this boot has, as a PARTINFO table (spec/evox/03 §3): the magic, then 14 entries of a name, the in-use flag, the first sector and the sector
// count (32 bits each, a larger count capped). An exFAT disk's folder partitions go in with the retail places they report.
static PUCHAR BuildDiskPartitionTable() {
    constexpr ULONG TABLE_SIZE = 0x30 + 14 * 0x20;
    if (!DiskPartitionTableCopy)
        DiskPartitionTableCopy = (PUCHAR)ExAllocatePoolWithTag(TABLE_SIZE, 'xedI');
    PUCHAR table = DiskPartitionTableCopy;
    if (!table)
        return nullptr;
    storage::DetectDiskLayout();
    memset(table, 0, TABLE_SIZE);
    memcpy(table, "****PARTINFO****", 16);
    for (ULONG number = 1; number <= 14; number++) {
        ULONGLONG start, length;
        if (storage::DiskHasEXFATLayout) {
            if (number > 6)
                break;
            LONGLONG startBytes, lengthBytes;
            DiskFolderGeometry(number, &startBytes, &lengthBytes);
            start = (ULONGLONG)startBytes >> 9;
            length = (ULONGLONG)lengthBytes >> 9;
        } else {
            start = storage::DiskPartitions[number].Start;
            length = storage::DiskPartitions[number].Length;
        }
        if (!length)
            continue;
        PUCHAR entry = table + 0x30 + 0x20 * (number - 1);
        char name[17];
        int nameLength = snprintf(name, sizeof(name), "XBOX %s %c", number == 1 ? "DATA" : number == 2 ? "SHELL" : number <= 5 ? "CACHE" : "EXTRA",
                                  "ECXYZFGHIJKLMN"[number - 1]);
        memset(entry, ' ', 16);
        memcpy(entry, name, (ULONG)nameLength);
        *(PULONG)(entry + 0x10) = 0x80000000;
        *(PULONG)(entry + 0x14) = (ULONG)start;
        *(PULONG)(entry + 0x18) = length > 0xFFFFFFFF ? 0xFFFFFFFF : (ULONG)length;
    }
    return table;
}

// Partition N of an exFAT disk is a folder of the volume: its name, or nullptr for any other device.
PCSZ FolderOfPartition(PDEVICE_OBJECT Device) {
    if (Device->DriverObject != &DiskDriverObject || DiskKind(Device) != IDE_KIND_FOLDER)
        return nullptr;
    return DiskFolders[DiskExtension(Device)->PartitionInformation.PartitionNumber];
}

static NTSTATUS DiskCreatePartitionDevice(ULONG Number) {
    PDEVICE_OBJECT dev;
    if (storage::DiskHasEXFATLayout) {
        if (Number < 1 || Number > 6)
            return STATUS_OBJECT_NAME_NOT_FOUND;
        LONGLONG start, length;
        DiskFolderGeometry(Number, &start, &length);
        NTSTATUS status = CreateDiskDevice(Number, start, length, &dev, IDE_KIND_FOLDER);
        if (!NT_SUCCESS(status))
            return status;
        PDEVICE_OBJECT expected = nullptr;
        if (!__atomic_compare_exchange_n(&DiskPartitionTable[Number], &expected, dev, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            IoDeleteDevice(dev);
        return STATUS_SUCCESS;
    }
    if (Number < 1 || Number > 14 || !storage::DiskPartitions[Number].Length)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    const IDE_PARTITION &p = storage::DiskPartitions[Number];
    NTSTATUS status = CreateDiskDevice(Number, (LONGLONG)(p.Start << 9), (LONGLONG)(p.Length << 9), &dev);
    if (!NT_SUCCESS(status))
        return status;
    PDEVICE_OBJECT expected = nullptr;
    if (__atomic_compare_exchange_n(&DiskPartitionTable[Number], &expected, dev, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        return STATUS_SUCCESS;
    IoDeleteDevice(dev); // somebody else created it first
    return STATUS_SUCCESS;
}

// \Device\Harddisk0 parses "PartitionN[\rest]" and hands the rest to the partition device.
static NTSTATUS NTAPI DiskParseDirectory(PVOID ParseObject, POBJECT_TYPE ObjectType, ULONG Attributes, POBJECT_STRING CompleteName,
                                         POBJECT_STRING RemainingName, PVOID Context, PVOID *Object) {
    *Object = nullptr;
    if (!RemainingName->Length)
        return STATUS_ACCESS_DENIED;
    const char *p = RemainingName->Buffer, *end = p + RemainingName->Length;
    if (*p != '\\')
        return STATUS_OBJECT_NAME_INVALID;
    const char *element = ++p;
    while (p < end && *p != '\\')
        p++;
    OBJECT_STRING rest = {(USHORT)(end - p), (USHORT)(end - p), (PCHAR)p};
    ULONG len = (ULONG)(p - element), number = 0;
    bool ok = len > 9 && strncasecmp(element, "partition", 9) == 0;
    for (ULONG i = 9; ok && i < len; i++) {
        ok = isdigit(element[i]);
        number = number * 10 + (element[i] - '0');
    }
    if (!ok || number >= IDE_MAX_PARTITIONS)
        return rest.Length ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
    storage::DetectDiskLayout();
    while (!DiskPartitionTable[number]) {
        NTSTATUS status = DiskCreatePartitionDevice(number);
        if (status == STATUS_OBJECT_NAME_NOT_FOUND)
            return rest.Length ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
        if (!NT_SUCCESS(status))
            return status;
    }
    return io::ParseDevice(DiskPartitionTable[number], ObjectType, Attributes, CompleteName, &rest, Context, Object);
}

static OBJECT_TYPE DiskDirectoryObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, nullptr, DiskParseDirectory, nullptr, 'xedI'};

// --- Initialisation (PIO commands, polled)

volatile UCHAR DiskLastStatus; // diagnostics: the disk's status register when its start-up wait ended

// The string's length: its buffer without the trailing spaces IDENTIFY pads it with.
static void SetIdentifyStringLength(STRING *s) {
    ULONG n = s->MaximumLength;
    while (n && s->Buffer[n - 1] == ' ')
        n--;
    s->Length = (USHORT)n;
}

// The drive password: HMAC-SHA1(XboxHDKey, model, serial) over the trimmed IDENTIFY strings, zero-padded to 32.
void ComputeDiskPassword(PUCHAR Password) {
    XcHMAC(XboxHDKey, 16, (PUCHAR)HalDiskModelNumber.Buffer, HalDiskModelNumber.Length, (PUCHAR)HalDiskSerialNumber.Buffer, HalDiskSerialNumber.Length,
           Password);
}

// --- The cold boot's disk start-up: boot-only (spec/oxos_internal/18 §2). A quick reboot sends the disk no command (InitDisk).
#pragma code_seg(".xkb")

static bool DiskCommand(UCHAR command, UCHAR features, UCHAR count) {
    outb(IDE_DRIVE, 0xE0);
    if (!WaitForIdeStatus(IDE_STATUS_BSY, 0, 1000000))
        return false;
    outb(IDE_FEATURES, features);
    outb(IDE_COUNT, count);
    outb(IDE_COMMAND, command);
    KeStallExecutionProcessor(1);
    return WaitForIdeStatus(IDE_STATUS_BSY, 0, 5000000) && !(inb(IDE_ALT_STATUS) & IDE_STATUS_ERR);
}

static void CopyIdentifyString(const USHORT *words, ULONG count, char *out, STRING *s) {
    for (ULONG i = 0; i < count; i++) {
        out[2 * i] = (char)(words[i] >> 8);
        out[2 * i + 1] = (char)words[i];
    }
    SetIdentifyStringLength(s);
}

// SECURITY UNLOCK (0xF2, user password) with the pass-through code (the reference sends the IOCTL to Partition0; ours runs on the boot thread, which cannot own
// IRPs), then IDENTIFY again and INITIALIZE DEVICE PARAMETERS (16 heads, 63 sectors). Failures: fatal error 6 (unlock, except on manufacturing units) or 8 (the
// follow-up commands).
[[gnu::noinline]] static void DiskUnlock(const UCHAR *Password) {
    UCHAR block[512]; // on the boot stack: a static buffer would cost a resident image page (spec/stock/09 §7)
    memset(block, 0, sizeof(block));
    memcpy(block + 2, Password, 32);
    ATA_PASS_THROUGH p = {};
    p.IdeReg.bCommandReg = 0xF2;
    p.IdeReg.bHostSendsData = TRUE;
    p.DataBufferSize = sizeof(block);
    p.DataBuffer = block;
    NTSTATUS status = DiskExecutePassThrough(&p);
    if (NT_SUCCESS(status) && !(p.IdeReg.bCommandReg & IDE_STATUS_ERR))
        DiskSecurityUnlocked = TRUE;
    else if (!(titles::ConsoleGameRegion & 0x80000000))
        user_interface::ShowFatalError(6);
    KIRQL old = KfRaiseIrql(IdexChannelObject.InterruptIrql);
    bool ok = DiskCommand(0xEC, 0, 0) || (inb(IDE_ALT_STATUS) & IDE_STATUS_DRQ);
    if (ok) {
        for (ULONG i = 0; i < 256; i++)
            inw(IDE_DATA);
        outb(IDE_DRIVE, 0xAF);
        ok = WaitForIdeStatus(IDE_STATUS_BSY, 0, 1000000);
        if (ok) {
            outb(IDE_COUNT, 0x3F);
            outb(IDE_COMMAND, 0x91);
            KeStallExecutionProcessor(1);
            ok = WaitForIdeStatus(IDE_STATUS_BSY, 0, 5000000) && !(inb(IDE_ALT_STATUS) & IDE_STATUS_ERR);
        }
    }
    KfLowerIrql(old);
    if (!ok)
        user_interface::ShowFatalError(8);
}

// End of disk init (cold boot, retail units): count the power cycle in the refurb record (on the disk, so it runs on a system thread: the title launcher calls
// it).
void CountDiskPowerCycle() {
    if (titles::ConsoleGameRegion & 0x80000000)
        return;
    // Only on a disk known to be ours: exFAT (the record goes to the reserved-area copy), or FATX with a FATX volume on C: or E:. A disk taken for FATX by
    // mistake (its layout could not be read) keeps sector 3 untouched.
    storage::DetectDiskLayout();
    if (storage::DiskHasForeignLayout)
        return;
    if (!storage::DiskHasEXFATLayout) {
        auto sector = (PUCHAR)ExAllocatePoolWithTag(512, 'cpLI');
        bool foundFATX = false;
        for (ULONG n = 1; sector && n <= 2 && !foundFATX; n++) {
            foundFATX = storage::DiskPartitions[n].Length && NT_SUCCESS(storage::ReadDiskSectors(storage::DiskPartitions[n].Start, sector, 512)) &&
                        memcmp(sector, "FATX", 4) == 0;
        }
        if (sector)
            ExFreePool(sector);
        if (!foundFATX) {
            XK_SERIAL("disk: no FATX volume on C: or E:; power cycle not counted\n");
            return;
        }
    }
    ULONG info[4];
    if (NT_SUCCESS(ExReadWriteRefurbInfo(info, sizeof(info), FALSE))) {
        info[1]++;
        ExReadWriteRefurbInfo(info, sizeof(info), TRUE);
    }
}

// The cold boot's disk start-up (spec/stock/04 §2): wait for the disk, set its transfer modes, IDENTIFY it and keep what it reports.
[[gnu::noinline]] static void IdentifyDisk() {
    outb(IDE_DRIVE, 0xA0);
    // Wait for the disk: not busy and ready, as the reference does, for up to 30 s. OXOS deviations:
    // - a disk that is no longer busy but has not set DRDY after 1 s is used anyway (IDENTIFY below decides), as XboxDev/cromwell does; some drives and SATA
    //   bridges only set DRDY once they have seen a command. Only a disk still busy after 30 s is fatal error 7;
    // - the wait runs at the caller's IRQL (the reference raises first), so the boot splash keeps running while a hard disk spins up; it only reads
    //   the alternate status, and the interrupt handler only acknowledges an interrupt nobody expects. Its limits follow the clock, as other threads take the
    //   processor meanwhile.
    const ULONGLONG start = KeQueryInterruptTime();
    for (;;) {
        UCHAR st = inb(IDE_ALT_STATUS);
        if ((st & (IDE_STATUS_BSY | IDE_STATUS_DRDY)) == IDE_STATUS_DRDY)
            break;
        ULONG ms = (ULONG)((KeQueryInterruptTime() - start) / 10000);
        if (!(st & IDE_STATUS_BSY) && ms >= 1000)
            break;
        if (ms >= 30000) {
            DiskLastStatus = st;
            XK_SERIAL("disk: not ready after 30 s, status %#x\n", st);
            user_interface::ShowFatalError(7);
        }
        KeStallExecutionProcessor(10);
    }
    KIRQL old = KfRaiseIrql(IdexChannelObject.InterruptIrql);
    DiskLastStatus = inb(IDE_ALT_STATUS);
    if (!DiskCommand(0xEF, 0x03, 0x0C) || !DiskCommand(0xEF, 0x03, 0x42)) // PIO 4, UDMA 2
        user_interface::ShowFatalError((DiskLastStatus = inb(IDE_ALT_STATUS), 9));
    outb(IDE_DRIVE, 0xE0);
    outb(IDE_COMMAND, 0xEC); // IDENTIFY DEVICE
    KeStallExecutionProcessor(1);
    if (!WaitForIdeStatus(IDE_STATUS_BSY | IDE_STATUS_DRQ, IDE_STATUS_DRQ, 5000000))
        user_interface::ShowFatalError((DiskLastStatus = inb(IDE_ALT_STATUS), 8));
    USHORT id[256];
    for (auto &w : id)
        w = inw(IDE_DATA);
    inb(IDE_STATUS);
    KfLowerIrql(old);

    CopyIdentifyString(&id[27], 20, DiskModel, &HalDiskModelNumber);
    CopyIdentifyString(&id[10], 10, DiskSerial, &HalDiskSerialNumber);
    // Words 83 and 86 bit 10: the 48-bit feature set, supported and enabled; its size is words 100-103.
    DiskSupportsLba48 = (id[83] & 0xC400) == 0x4400 && (id[86] & 0x0400);
    DiskLengthInSectors = id[60] | ((ULONG)id[61] << 16);
    if (DiskSupportsLba48) {
        ULONGLONG n = id[100] | ((ULONGLONG)id[101] << 16) | ((ULONGLONG)id[102] << 32) | ((ULONGLONG)id[103] << 48);
        if (n > DiskLengthInSectors)
            DiskLengthInSectors = n;
    }
    if (DiskLengthInSectors < 0xEE8AB0)
        user_interface::ShowFatalError((DiskLastStatus = inb(IDE_ALT_STATUS), 9));
    DiskSecurityWord = id[128];
    XK_SERIAL("disk: %.40s, %lu sectors%s, security %#x, status %#x\n", DiskModel, (ULONG)DiskLengthInSectors, DiskSupportsLba48 ? " (LBA48)" : "",
              DiskSecurityWord, DiskLastStatus);
}

#pragma code_seg()

// --- Every boot

// The disk at every boot. A quick reboot sends it no command, as the reference (spec/stock/29 §3): the drive may still be finishing the last title's
// transfer, which the quick reboot lets complete, and it stays set up and unlocked; the cold boot's IDENTIFY results are kept, and only the devices are made
// again.
void InitDisk() {
    if (KiQuickRebootFlag) {
        SetIdentifyStringLength(&HalDiskModelNumber);
        SetIdentifyStringLength(&HalDiskSerialNumber);
        XK_SERIAL("disk: %.40s, %lu sectors (kept from the cold boot)\n", DiskModel, (ULONG)DiskLengthInSectors);
    } else {
        IdentifyDisk();
    }
    OBJECT_STRING name = objects::ObjectName("\\Device\\Harddisk0");
    OBJECT_ATTRIBUTES attrs = {nullptr, &name, OBJ_PERMANENT | OBJ_CASE_INSENSITIVE};
    PVOID dir;
    HANDLE h;
    if (NT_SUCCESS(ObCreateObject(&DiskDirectoryObjectType, &attrs, sizeof(ULONG), &dir)) && NT_SUCCESS(ObInsertObject(dir, &attrs, 0, &h)))
        NtClose(h);
    CreateDiskDevice(0, 0, (LONGLONG)DiskLengthInSectors << 9, &DiskPartitionTable[0]);
    storage::InitDiskLayout();

    // ATA security (IDENTIFY word 128: bit 1 enabled, bit 2 locked), at a cold boot: the disk stays unlocked until it loses power.
    if (!KiQuickRebootFlag && (DiskSecurityWord & 2)) {
        if (!(DiskSecurityWord & 4)) {
            DiskSecurityUnlocked = TRUE;
        } else {
            UCHAR password[32] = {};
            ComputeDiskPassword(password);
            DiskUnlock(password);
        }
    }
}

} // namespace xk::hardware::ide
