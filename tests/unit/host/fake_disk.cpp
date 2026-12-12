// The fake hard disk (fake_disk.h): the disk's content, the devices the kernel reaches it through, and what the IDE driver and the disk's layout reader
// would have found on it (kernel/src/hardware/ide/hard_disk.cpp, kernel/src/storage/disk_layout.cpp: neither is built into the host tests).
#include "fake_disk.h"

#include <algorithm>
#include <cstring>
#include <iterator>

#include <fcntl.h>
#include <unistd.h>

#include <storage/storage.h>
#include <filesystems/hddfs/hddfs.h>
#include <memory/memory.h>
#include <objects/objects.h>

using namespace xk; // the kernel's subsystems as storage::, filesystems::, ...

// storage/disk_layout.cpp's variables: the layout of the disk in the drive, which InsertFATXDisk and InsertEXFATDisk set as the layout reader would.
namespace xk::storage {
BOOLEAN DiskHasEXFATLayout;
PDEVICE_OBJECT EXFATVolumeDevice;
ULONG EXFATVolumeBias;
} // namespace xk::storage

namespace host {

// --- The disk's content

DiskImage::DiskImage(uint64_t Sectors) : SectorCount(Sectors) {}

uint64_t DiskImage::Sectors() const {
    return SectorCount;
}

void DiskImage::Read(uint64_t Offset, void *Data, size_t Length) const {
    auto out = (uint8_t *)Data;
    while (Length) {
        size_t within = (size_t)(Offset % PIECE_SIZE), run = std::min(Length, (size_t)PIECE_SIZE - within);
        auto piece = Pieces.find(Offset / PIECE_SIZE);
        if (piece == Pieces.end())
            memset(out, 0, run);
        else
            memcpy(out, piece->second.data() + within, run);
        Offset += run;
        out += run;
        Length -= run;
    }
}

void DiskImage::Write(uint64_t Offset, const void *Data, size_t Length) {
    auto in = (const uint8_t *)Data;
    while (Length) {
        size_t within = (size_t)(Offset % PIECE_SIZE), run = std::min(Length, (size_t)PIECE_SIZE - within);
        auto piece = Pieces.find(Offset / PIECE_SIZE);
        // Zeros written where nothing was written before change nothing: the piece stays out of the map.
        bool zeros = std::all_of(in, in + run, [](uint8_t byte) {
            return byte == 0;
        });
        if (piece == Pieces.end() && !zeros)
            piece = Pieces.emplace(Offset / PIECE_SIZE, std::vector<uint8_t>(PIECE_SIZE)).first;
        if (piece != Pieces.end())
            memcpy(piece->second.data() + within, in, run);
        Offset += run;
        in += run;
        Length -= run;
    }
}

std::vector<uint8_t> DiskImage::Bytes(uint64_t Offset, size_t Length) const {
    std::vector<uint8_t> bytes(Length);
    Read(Offset, bytes.data(), Length);
    return bytes;
}

void DiskImage::Apply(const DiskWrite &Write) {
    this->Write(Write.Sector * DISK_SECTOR_SIZE, Write.Data.data(), Write.Data.size());
}

bool DiskImage::Save(const std::string &Path, uint64_t First, uint64_t Count) const {
    int fd = open(Path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_LARGEFILE, 0600);
    if (fd < 0)
        return false;
    uint64_t start = First * DISK_SECTOR_SIZE, end = start + Count * DISK_SECTOR_SIZE;
    bool saved = ftruncate64(fd, (off64_t)(end - start)) == 0;
    for (auto piece = Pieces.lower_bound(start / PIECE_SIZE); saved && piece != Pieces.end() && piece->first * PIECE_SIZE < end; ++piece) {
        uint64_t at = piece->first * PIECE_SIZE, from = std::max(at, start), to = std::min(at + PIECE_SIZE, end);
        saved = pwrite64(fd, piece->second.data() + (from - at), (size_t)(to - from), (off64_t)(from - start)) == (ssize_t)(to - from);
    }
    close(fd);
    return saved;
}

// --- The disk devices: what hard_disk.cpp's devices do for the file systems, on the image in the drive.

namespace {

// A fake disk device's extension: the IDE driver's (the file systems read a partition's place on the disk from it) and the kind of device.
struct FAKE_DISK_DEVICE {
    IDE_DISK_EXTENSION Extension;
    UCHAR Kind; // IDE_KIND_PARTITION, IDE_KIND_FOLDER or IDE_KIND_VOLUME
};

// The folders of an exFAT disk's volume that Partition1 to Partition6 stand for (spec/oxos_internal/05), as in hard_disk.cpp.
constexpr const char *PARTITION_FOLDERS[] = {nullptr, "E", "C", "X", "Y", "Z", "F"};

DiskImage *Inserted;                           // the disk in the drive; nullptr: none
PDEVICE_OBJECT Partitions[IDE_MAX_PARTITIONS]; // \Device\Harddisk0\PartitionN's device, for each partition the disk in the drive has
std::vector<DiskWrite> WriteLog;               // the writes since StartDiskLog
bool Logging;                                  // writes are being recorded in WriteLog
std::vector<RefusedRequest> Refused;           // the requests refused since the disk was inserted

FAKE_DISK_DEVICE *DeviceOf(PDEVICE_OBJECT device) {
    return (FAKE_DISK_DEVICE *)device->DeviceExtension;
}

NTSTATUS CompleteRequest(PIRP irp, NTSTATUS status, ULONG information) {
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = information;
    IofCompleteRequest(irp, 0);
    return status;
}

// The return addresses of the calls that led to the caller, the nearest first: each function's saved frame pointer leads to its caller's (everything is built
// with frame pointers), up the thread's stack to the thread's start, where the chain ends in zero.
__attribute__((noinline)) std::vector<uintptr_t> CollectCallers() {
    constexpr unsigned MAX_CALLS = 20;
    constexpr uintptr_t MAX_FRAME = 0x10000; // a caller's frame is above its callee's and never this far: anything else is not a frame
    std::vector<uintptr_t> chain;
    auto frame = (const uintptr_t *)__builtin_frame_address(0);
    while (frame && chain.size() < MAX_CALLS) {
        chain.push_back(frame[1]);
        auto caller = (const uintptr_t *)frame[0];
        if (caller <= frame || (uintptr_t)caller - (uintptr_t)frame > MAX_FRAME)
            break;
        frame = caller;
    }
    return chain;
}

NTSTATUS NTAPI OpenOrCloseDevice(PDEVICE_OBJECT, PIRP irp) {
    return CompleteRequest(irp, STATUS_SUCCESS, 0);
}

// READ and WRITE, with the IDE driver's rules: whole sectors, inside the device, no scatter/gather; a folder partition has no sectors of its own. The
// transfer is done before the routine returns.
NTSTATUS NTAPI TransferSectors(PDEVICE_OBJECT deviceObject, PIRP irp) {
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    FAKE_DISK_DEVICE *device = DeviceOf(deviceObject);
    const PARTITION_INFORMATION &partition = device->Extension.PartitionInformation;
    ULONG length = stack->Parameters.Read.Length;
    LONGLONG offset = stack->Parameters.Read.ByteOffset.QuadPart;
    PUCHAR buffer = (PUCHAR)irp->UserBuffer + stack->Parameters.Read.BufferOffset;
    bool write = stack->MajorFunction == IRP_MJ_WRITE;
    if (device->Kind == IDE_KIND_FOLDER || !Inserted)
        return CompleteRequest(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    if (offset < 0 || offset + length > partition.PartitionLength.QuadPart) {
        Refused.push_back({write, (uint64_t)partition.StartingOffset.QuadPart / DISK_SECTOR_SIZE,
                           (uint64_t)partition.PartitionLength.QuadPart / DISK_SECTOR_SIZE, offset, length});
        return CompleteRequest(irp, STATUS_INVALID_PARAMETER, 0);
    }
    if (((ULONG)buffer & 1) || (length & (DISK_SECTOR_SIZE - 1)) || (offset & (DISK_SECTOR_SIZE - 1)) || irp->SegmentArray)
        return CompleteRequest(irp, STATUS_INVALID_PARAMETER, 0);
    uint64_t at = (uint64_t)(partition.StartingOffset.QuadPart + offset);
    if (write) {
        Inserted->Write(at, buffer, length);
        if (Logging && length)
            WriteLog.push_back({at / DISK_SECTOR_SIZE, length / DISK_SECTOR_SIZE, std::vector<uint8_t>(buffer, buffer + length), CollectCallers()});
    } else {
        Inserted->Read(at, buffer, length);
    }
    return CompleteRequest(irp, STATUS_SUCCESS, length);
}

// The two device controls the file systems send when they mount a volume.
NTSTATUS NTAPI AnswerDeviceControl(PDEVICE_OBJECT deviceObject, PIRP irp) {
    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
    ULONG room = stack->Parameters.DeviceIoControl.OutputBufferLength;
    switch (stack->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_DISK_GET_DRIVE_GEOMETRY: {
        if (room < sizeof(DISK_GEOMETRY) || !Inserted)
            return CompleteRequest(irp, STATUS_BUFFER_TOO_SMALL_IO, 0);
        auto geometry = (PDISK_GEOMETRY)irp->UserBuffer;
        geometry->Cylinders.QuadPart = (LONGLONG)Inserted->Sectors();
        geometry->MediaType = 12; // FixedMedia
        geometry->TracksPerCylinder = 1;
        geometry->SectorsPerTrack = 1;
        geometry->BytesPerSector = DISK_SECTOR_SIZE;
        return CompleteRequest(irp, STATUS_SUCCESS, sizeof(DISK_GEOMETRY));
    }
    case IOCTL_DISK_GET_PARTITION_INFO:
        if (room < sizeof(PARTITION_INFORMATION))
            return CompleteRequest(irp, STATUS_BUFFER_TOO_SMALL_IO, 0);
        *(PPARTITION_INFORMATION)irp->UserBuffer = DeviceOf(deviceObject)->Extension.PartitionInformation;
        return CompleteRequest(irp, STATUS_SUCCESS, sizeof(PARTITION_INFORMATION));
    default:
        return CompleteRequest(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    }
}

// FLUSH: the image has no write cache.
NTSTATUS NTAPI FlushDevice(PDEVICE_OBJECT, PIRP irp) {
    return CompleteRequest(irp, STATUS_SUCCESS, 0);
}

DRIVER_OBJECT FakeDiskDriver = {
    nullptr,
    nullptr,
    nullptr,
    {OpenOrCloseDevice, OpenOrCloseDevice, TransferSectors, TransferSectors, IoInvalidDeviceRequest, IoInvalidDeviceRequest, FlushDevice,
     IoInvalidDeviceRequest, IoInvalidDeviceRequest, IoInvalidDeviceRequest, AnswerDeviceControl, IoInvalidDeviceRequest, IoInvalidDeviceRequest,
     IoInvalidDeviceRequest}};

// A device of Kind over Sectors sectors from disk sector Start, set up as the IDE driver sets its own up.
PDEVICE_OBJECT CreateDevice(ULONG number, uint64_t start, uint64_t sectors, UCHAR kind) {
    PDEVICE_OBJECT device;
    if (!NT_SUCCESS(IoCreateDevice(&FakeDiskDriver, sizeof(FAKE_DISK_DEVICE), nullptr, FILE_DEVICE_DISK, FALSE, &device)))
        return nullptr;
    device->Flags |= DO_DIRECT_IO | 0x40; // 0x40: scatter/gather, which a volume mounted on the device takes over
    device->AlignmentRequirement = 1;
    device->SectorSize = DISK_SECTOR_SIZE;
    FAKE_DISK_DEVICE *fake = DeviceOf(device);
    fake->Extension.DeviceObject = device;
    fake->Extension.PartitionInformation.StartingOffset.QuadPart = (LONGLONG)(start * DISK_SECTOR_SIZE);
    fake->Extension.PartitionInformation.PartitionLength.QuadPart = (LONGLONG)(sectors * DISK_SECTOR_SIZE);
    fake->Extension.PartitionInformation.HiddenSectors = (ULONG)start;
    fake->Extension.PartitionInformation.PartitionNumber = number;
    fake->Kind = kind;
    device->Flags &= ~DO_DEVICE_INITIALIZING;
    return device;
}

// \Device\Harddisk0 parses "\PartitionN[\rest]" and hands the rest to the partition's device, as the IDE driver's directory object does.
NTSTATUS NTAPI ParsePartitionName(PVOID, POBJECT_TYPE objectType, ULONG attributes, POBJECT_STRING completeName, POBJECT_STRING remainingName, PVOID context,
                                  PVOID *object) {
    *object = nullptr;
    if (!remainingName->Length)
        return STATUS_ACCESS_DENIED;
    const char *at = remainingName->Buffer, *end = at + remainingName->Length;
    if (*at != '\\')
        return STATUS_OBJECT_NAME_INVALID;
    const char *element = ++at;
    while (at < end && *at != '\\')
        at++;
    OBJECT_STRING rest = {(USHORT)(end - at), (USHORT)(end - at), (PCHAR)at};
    ULONG length = (ULONG)(at - element), number = 0;
    bool named = length > 9 && strncasecmp(element, "partition", 9) == 0;
    for (ULONG i = 9; named && i < length; i++) {
        named = element[i] >= '0' && element[i] <= '9';
        number = number * 10 + (ULONG)(element[i] - '0');
    }
    if (!named || number >= IDE_MAX_PARTITIONS || !Partitions[number])
        return rest.Length ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
    return io::ParseDevice(Partitions[number], objectType, attributes, completeName, &rest, context, object);
}

OBJECT_TYPE DiskDirectoryType = {ExAllocatePoolWithTag, ExFreePool, nullptr, nullptr, ParsePartitionName, nullptr, 'xedI'};

} // namespace

void InitFakeDisk() {
    OBJECT_STRING name = objects::ObjectName("\\Device\\Harddisk0");
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_PERMANENT | OBJ_CASE_INSENSITIVE};
    PVOID directory;
    HANDLE handle;
    if (NT_SUCCESS(ObCreateObject(&DiskDirectoryType, &attributes, sizeof(ULONG), &directory)) &&
        NT_SUCCESS(ObInsertObject(directory, &attributes, 0, &handle)))
        NtClose(handle);
}

void InsertFATXDisk(DiskImage *Image, uint32_t Number, uint64_t Start, uint64_t Sectors) {
    Inserted = Image;
    Refused.clear();
    Partitions[Number] = CreateDevice(Number, Start, Sectors, IDE_KIND_PARTITION);
}

void InsertEXFATDisk(DiskImage *Image, uint64_t Start, uint64_t Sectors) {
    Inserted = Image;
    Refused.clear();
    // The volume's device starts on the 4 KB disk boundary at or before the volume, as the layout reader places it (spec/oxos_internal/05 §4).
    storage::EXFATVolumeBias = (ULONG)(Start & 7) * DISK_SECTOR_SIZE;
    storage::EXFATVolumeDevice = CreateDevice(0x80, Start & ~7ull, Sectors + (Start & 7), IDE_KIND_VOLUME);
    storage::DiskHasEXFATLayout = TRUE;
    // The folder partitions. The IDE driver gives each the place and size of its retail partition; nothing under test reads those, so these report the
    // volume's own.
    for (ULONG number = 1; number < std::size(PARTITION_FOLDERS); number++)
        Partitions[number] = CreateDevice(number, Start, Sectors, IDE_KIND_FOLDER);
}

uint32_t EjectDisk() {
    uint32_t inUse = 0;
    for (PDEVICE_OBJECT &device : Partitions) {
        if (!device)
            continue;
        PDEVICE_OBJECT volume = device->MountedOrSelfDevice;
        if (volume && volume->DriverObject == &filesystems::HDDFSDriverObject) {
            if (volume->ReferenceCount)
                inUse++;
            // An exFAT disk's blocks are cached under one key that outlives its volumes: they must not be found for the next disk.
            filesystems::InvalidateCacheDevice(filesystems::HDDFSVolume(volume)->Cache);
        }
        IoDismountVolume(device);
        IoDeleteDevice(device);
        device = nullptr;
    }
    // And the blocks a mount read before it gave up (a boot sector it refused): no volume holds their key, and the next disk must not find them.
    FscInvalidateIdleBlocks();
    if (storage::EXFATVolumeDevice)
        IoDeleteDevice(storage::EXFATVolumeDevice);
    if (filesystems::EXFATDisk)
        filesystems::EXFATDisk->Mounted = FALSE; // the next exFAT disk is read from its own boot sector
    storage::EXFATVolumeDevice = nullptr;
    storage::EXFATVolumeBias = 0;
    storage::DiskHasEXFATLayout = FALSE;
    Inserted = nullptr;
    Logging = false;
    WriteLog.clear();
    return inUse;
}

void StartDiskLog() {
    WriteLog.clear();
    Logging = true;
}

std::vector<DiskWrite> StopDiskLog() {
    Logging = false;
    std::vector<DiskWrite> log;
    log.swap(WriteLog);
    return log;
}

const std::vector<RefusedRequest> &ListRefusedDiskRequests() {
    return Refused;
}

} // namespace host

// hard_disk.cpp's: the folder of an exFAT disk's volume that a partition device stands for, nullptr for any other device.
PCSZ xk::hardware::ide::FolderOfPartition(PDEVICE_OBJECT Device) {
    if (Device->DriverObject != &host::FakeDiskDriver || host::DeviceOf(Device)->Kind != IDE_KIND_FOLDER)
        return nullptr;
    return host::PARTITION_FOLDERS[host::DeviceOf(Device)->Extension.PartitionInformation.PartitionNumber];
}
