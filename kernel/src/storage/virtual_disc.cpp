// Virtual disc images: an Xbox disc image (XISO, a full disc dump or CCI) on the hard disk stands in for the DVD drive
// (spec/oxos_internal/16_virtual_discs.md). The device interface is rmenhal's virtual DVD drive from NKPatcher (cdromimagedrv.asm, 2004, GPL-2.0), with
// the extended mount request of Team Resurgent's Hermes (src/external.h, GPL-3.0): the control device
// \Device\Virtual0\Image0 (links \Device\CdRom1, \??\CdRom1:), mount and unmount device controls, image slots 1 and 2 (\Device\Virtual0\Image1, Image2). OXOS
// design:
// - A mounted DVD image is the console's disc: \Device\CdRom0 serves it (ServeVirtualDvd, called by the drive's read and device-control routines), so D: and
//   every title's view of the drive need no renamed devices or links.
// - Mounts survive quick reboots (the slot table is in .persist): a launcher mounts an image, then launches \Device\CdRom0\default.xbe through a quick reboot.
//   A cold boot (or an eject, which resets the console) forgets them.
// - Image files are read through their file system with the ordinary file calls, in the caller's thread.
#include <storage/storage.h>
#include <io/io.h>
#include <core/core.h>
#include <memory/memory.h>
#include <objects/objects.h>
#include <runtime/runtime.h>
#include <diagnostics/diagnostics.h>
#include <titles/titles.h>

namespace xk::storage {

extern DRIVER_OBJECT VirtualDiscDriverObject;
ULONG VirtualDiscReads, VirtualDiscErrors;    // diagnostics (tests/boot_test.py): image reads, failed ones
volatile NTSTATUS VirtualDiscLastMountStatus; // the last mount or unmount request's result
volatile ULONG VirtualDiscLaunchUnmounts;     // diagnostics (tests/boot_test.py): launches away from the disc that unmounted a mounted image

namespace {

constexpr ULONG VD_SLOTS = 2;      // images 1 and 2 (0 is the control device)
constexpr ULONG VD_NAME = 0x106;   // the longest path or link name kept
constexpr ULONG VD_SECTOR = 0x800;
constexpr ULONGLONG VD_GAME_PARTITION = 0x18300000; // full disc dumps: where the game partition starts
constexpr ULONG IOCTL_VD_PRESENT = 0x1EE7CD00, IOCTL_VD_MOUNT = 0x1EE7CD01, IOCTL_VD_UNMOUNT = 0x1EE7CD02, IOCTL_VD_PRESENT2 = 0x0CE52B00,
                IOCTL_VD_MOUNT2 = 0x0CE52B01, IOCTL_VD_UNMOUNT2 = 0x0CE52B02;
constexpr ULONG IOCTL_CDROM_READ_TOC = 0x24000, IOCTL_CDROM_GET_LAST_SESSION = 0x24038, IOCTL_CDROM_GET_DRIVE_GEOMETRY = 0x2404C,
                IOCTL_CDROM_AUTHENTICATE_DISK = 0x24080, IOCTL_SCSI_PASS_THROUGH_DIRECT = 0x4D014;
constexpr NTSTATUS STATUS_NO_MEDIA_IN_DEVICE_ = (NTSTATUS)0xC0000013, STATUS_UNRECOGNIZED_MEDIA_ = (NTSTATUS)0xC0000014;
constexpr ULONG CCI_MAGIC = 0x4D494343; // "CCIM"
constexpr ULONG CCI_WINDOW = 1024;      // index entries cached per part

// What a mount needs again after a quick reboot.
struct VD_SAVED {
    UCHAR InUse, Type, Parts;
    UCHAR MountedByLastTitle; // mounted by the title that ran last (an attach XBE): its quick reboot boots the image, not ends it
    CHAR Path[2][VD_NAME + 1];
    CHAR Link[VD_NAME + 1];
};

struct VD_PART {
    HANDLE File;
    ULONGLONG Start, Length; // the part's range of the image (bytes)
    // CCI: the block index and a window of it.
    ULONGLONG IndexAt;
    ULONG FirstBlock, Blocks;
    ULONG WindowFirst; // first block whose entry is in Window; 0xFFFFFFFF = empty
    PULONG Window;     // CCI_WINDOW + 1 entries
};

struct VD_SLOT {
    PDEVICE_OBJECT Device;
    volatile BOOLEAN Mounted;
    UCHAR Type;
    UCHAR Parts;
    BOOLEAN LinkMade;
    ULONGLONG Skip;   // full disc dumps: the game partition's offset
    ULONGLONG Length; // the image as presented (bytes)
    VD_PART Part[2];
    volatile LONG Busy; // requests in progress (unmount waits for them)
    KEVENT Lock;        // CCI: one block buffer per slot
    PUCHAR Block;       // CCI: a stored block (up to two sectors)
};

XK_PERSIST VD_SAVED SavedVirtualDiscs[VD_SLOTS];
VD_SLOT VirtualDiscSlots[VD_SLOTS];
PDEVICE_OBJECT VirtualDiscControl;
volatile LONG VirtualDvdSlot; // the slot (1, 2) that stands in for the drive, 0 = the drive itself
KEVENT VirtualDiscMountLock;  // mount and unmount, one at a time

// --- Helpers

bool IsDvdType(UCHAR t) {
    return t == 'D' || t == 'd';
}

NTSTATUS Complete(PIRP Irp, NTSTATUS Status, ULONG_PTR Information = 0) {
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = NT_SUCCESS(Status) ? Information : 0;
    IofCompleteRequest(Irp, 0);
    return Status;
}

NTSTATUS ReadFile(HANDLE File, ULONGLONG Offset, PVOID Buffer, ULONG Length) {
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER o;
    o.QuadPart = (LONGLONG)Offset;
    NTSTATUS status = NtReadFile(File, nullptr, nullptr, nullptr, &iosb, Buffer, Length, &o);
    if (NT_SUCCESS(status) && iosb.Information != Length)
        status = STATUS_END_OF_FILE;
    return status;
}

// --- LZ4 blocks (CCI)

bool Lz4Decode(const UCHAR *src, ULONG srcLen, PUCHAR dst, ULONG dstLen) {
    ULONG ip = 0, op = 0;
    while (ip < srcLen) {
        UCHAR token = src[ip++];
        ULONG n = token >> 4;
        if (n == 15) {
            UCHAR b;
            do {
                if (ip >= srcLen)
                    return false;
                n += b = src[ip++];
            } while (b == 255);
        }
        if (n > srcLen - ip || n > dstLen - op)
            return false;
        memcpy(dst + op, src + ip, n);
        ip += n;
        op += n;
        if (ip == srcLen) // the last sequence has literals only
            break;
        if (srcLen - ip < 2)
            return false;
        ULONG distance = src[ip] | (ULONG)src[ip + 1] << 8;
        ip += 2;
        n = (token & 15) + 4;
        if ((token & 15) == 15) {
            UCHAR b;
            do {
                if (ip >= srcLen)
                    return false;
                n += b = src[ip++];
            } while (b == 255);
        }
        if (!distance || distance > op || n > dstLen - op)
            return false;
        ULONG end = op + n;
        if (distance >= 4) { // a 4-byte chunk never overlaps its source, and later chunks read what earlier ones wrote
            while (end - op >= 4) {
                __builtin_memcpy(dst + op, dst + op - distance, 4); // a dword load/store; plain memcpy is a call under -fno-builtin
                op += 4;
            }
        }
        while (op < end) { // the tail, and overlapping matches (distance 1-3) byte by byte
            dst[op] = dst[op - distance];
            op++;
        }
    }
    return op == dstLen;
}

// The stored offset of CCI block `Block` (and the next) of a part, through the cached window: an index entry's low 31 bits × 4 (bit 31 marks an LZ4 block),
// so a part reaches 8 GB (spec/oxos_internal/16 §4).
NTSTATUS CciEntries(VD_PART *p, ULONG Block, ULONGLONG *This, ULONGLONG *Next) {
    if (p->WindowFirst == 0xFFFFFFFF || Block < p->WindowFirst || Block >= p->WindowFirst + CCI_WINDOW) {
        ULONG first = Block & ~(CCI_WINDOW - 1);
        ULONG count = p->Blocks + 1 - first < CCI_WINDOW + 1 ? p->Blocks + 1 - first : CCI_WINDOW + 1;
        p->WindowFirst = 0xFFFFFFFF;
        NTSTATUS status = ReadFile(p->File, p->IndexAt + (ULONGLONG)first * 4, p->Window, count * 4);
        if (!NT_SUCCESS(status))
            return status;
        p->WindowFirst = first;
    }
    *This = (ULONGLONG)(p->Window[Block - p->WindowFirst] & 0x7FFFFFFF) << 2;
    *Next = (ULONGLONG)(p->Window[Block - p->WindowFirst + 1] & 0x7FFFFFFF) << 2;
    return STATUS_SUCCESS;
}

NTSTATUS CciReadBlock(VD_SLOT *s, VD_PART *p, ULONG Block, PUCHAR Out) {
    ULONGLONG at, next;
    NTSTATUS status = CciEntries(p, Block, &at, &next);
    if (!NT_SUCCESS(status))
        return status;
    if (next <= at || next - at > 2 * VD_SECTOR)
        return (NTSTATUS)0xC0000032; // STATUS_DISK_CORRUPT_ERROR
    ULONG stored = (ULONG)(next - at);
    if (stored == VD_SECTOR) // kept as it is
        return ReadFile(p->File, at, Out, VD_SECTOR);
    status = ReadFile(p->File, at, s->Block, stored);
    if (!NT_SUCCESS(status))
        return status;
    ULONG pad = s->Block[0]; // padding count, then the LZ4 block, then the padding
    if (pad + 1 > stored || !Lz4Decode(s->Block + 1, stored - 1 - pad, Out, VD_SECTOR))
        return (NTSTATUS)0xC0000032;
    return STATUS_SUCCESS;
}

// --- Reading an image: plain parts, or CCI blocks through the LZ4 decoder above

// Image bytes [Offset, Offset + Length) of a slot: whole sectors (the drive's rules).
NTSTATUS ReadImage(VD_SLOT *s, ULONGLONG Offset, PUCHAR Buffer, ULONG Length) {
    if (s->Type == 'd') {
        core::WaitForObject(&s->Lock);
        NTSTATUS status = STATUS_SUCCESS;
        for (; Length && NT_SUCCESS(status); Offset += VD_SECTOR, Buffer += VD_SECTOR, Length -= VD_SECTOR) {
            ULONG i = Offset >= s->Part[1].Start && s->Parts > 1 ? 1 : 0;
            VD_PART *p = &s->Part[i];
            status = CciReadBlock(s, p, (ULONG)((Offset - p->Start) / VD_SECTOR), Buffer);
        }
        core::SignalEvent(&s->Lock);
        return status;
    }
    Offset += s->Skip;
    while (Length) {
        ULONG i = s->Parts > 1 && Offset >= s->Part[1].Start ? 1 : 0;
        VD_PART *p = &s->Part[i];
        ULONGLONG within = Offset - p->Start, left = p->Length - within;
        ULONG n = left < Length ? (ULONG)left : Length;
        if (!n)
            return STATUS_INVALID_PARAMETER;
        NTSTATUS status = ReadFile(p->File, within, Buffer, n);
        if (!NT_SUCCESS(status))
            return status;
        Offset += n;
        Buffer += n;
        Length -= n;
    }
    return STATUS_SUCCESS;
}

// --- Requests to an image (its own device, or \Device\CdRom0 while it stands in for the drive)

NTSTATUS ImageRead(VD_SLOT *s, PIRP Irp) {
    PIO_STACK_LOCATION st = IoGetCurrentIrpStackLocation(Irp);
    ULONG length = st->Parameters.Read.Length;
    LONGLONG offset = st->Parameters.Read.ByteOffset.QuadPart;
    PUCHAR buffer = (PUCHAR)Irp->UserBuffer + st->Parameters.Read.BufferOffset;
    if (st->MajorFunction != IRP_MJ_READ)
        return Complete(Irp, STATUS_INVALID_PARAMETER); // read-only media
    if ((length | (ULONG)offset) & (VD_SECTOR - 1) || offset < 0 || (ULONGLONG)offset + length > s->Length || Irp->SegmentArray) { {
        XK_SERIAL("vd: read %#llx+%#lx rejected (image %#llx bytes%s)\n", (ULONGLONG)offset, length, s->Length, Irp->SegmentArray ? ", scatter list" : "");
    }
        return Complete(Irp, STATUS_INVALID_PARAMETER);
    }
    VirtualDiscReads++;
    if (!length)
        return Complete(Irp, STATUS_SUCCESS);
    NTSTATUS status = ReadImage(s, (ULONGLONG)offset, buffer, length);
    if (!NT_SUCCESS(status)) {
        VirtualDiscErrors++;
        XK_SERIAL("vd: read %#llx+%#lx: %#lx\n", (ULONGLONG)offset, length, status);
    }
    // As the drive (spec/stock/04c §2, read completion): an accepted read returns STATUS_PENDING whatever the transfer did; the result is in the request.
    IoMarkIrpPending(Irp);
    Complete(Irp, status, length);
    return STATUS_PENDING;
}

NTSTATUS ImageControl(VD_SLOT *s, PIRP Irp) {
    PIO_STACK_LOCATION st = IoGetCurrentIrpStackLocation(Irp);
    ULONG outLen = st->Parameters.DeviceIoControl.OutputBufferLength;
    auto out = (PUCHAR)Irp->UserBuffer;
    switch (st->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_CDROM_READ_TOC:
    case IOCTL_CDROM_GET_LAST_SESSION: {
        // One data track (NKPatcher's reply for images).
        static const UCHAR toc[12] = {0, 0x12, 1, 1, 0, 0x14, 1, 0, 0, 0, 2, 0};
        if (outLen < sizeof(toc))
            return Complete(Irp, STATUS_INVALID_DEVICE_REQUEST);
        memcpy(out, toc, sizeof(toc));
        return Complete(Irp, STATUS_SUCCESS, sizeof(toc));
    }
    case IOCTL_CDROM_GET_DRIVE_GEOMETRY: {
        if (outLen < sizeof(DISK_GEOMETRY))
            return Complete(Irp, STATUS_BUFFER_TOO_SMALL_IO);
        auto g = (PDISK_GEOMETRY)out;
        g->Cylinders.QuadPart = (LONGLONG)(s->Length / VD_SECTOR);
        g->MediaType = 11; // RemovableMedia
        g->TracksPerCylinder = 1;
        g->SectorsPerTrack = 1;
        g->BytesPerSector = VD_SECTOR;
        return Complete(Irp, STATUS_SUCCESS, sizeof(DISK_GEOMETRY));
    }
    case IOCTL_CDROM_CHECK_VERIFY:
    case IOCTL_CDROM_AUTHENTICATE_DISK:
        return Complete(Irp, STATUS_SUCCESS);
    case IOCTL_SCSI_PASS_THROUGH_DIRECT: {
        // The Xbox security commands get the drive emulation's answers (titles that check the disc themselves); TEST UNIT READY succeeds; anything else is not
        // supported, answered as a drive answers it: with an output buffer, its sense bytes (ILLEGAL REQUEST, invalid command) and success with Information
        // 18. Nothing is written into the caller's structure, and Information is 0 on success (spec/stock/04c §1.1).
        struct PASS { // SCSI_PASS_THROUGH_DIRECT, Xbox layout (hardware/ide/dvd_drive.cpp)
            USHORT Length;
            UCHAR ScsiStatus, PathId, TargetId, Lun, CdbLength, SenseInfoLength, DataIn, Pad[3];
            ULONG DataTransferLength, TimeOutValue;
            PVOID DataBuffer;
            ULONG SenseInfoOffset;
            UCHAR Cdb[16];
        };
        auto p = (PASS *)st->Parameters.DeviceIoControl.InputBuffer;
        ULONG outLen = st->Parameters.DeviceIoControl.OutputBufferLength;
        if (st->Parameters.DeviceIoControl.InputBufferLength < sizeof(PASS) || (outLen && outLen < 18))
            return Complete(Irp, STATUS_INVALID_PARAMETER);
        NTSTATUS status = STATUS_SUCCESS;
        ULONG got = 0;
        const UCHAR *cdb = p->Cdb;
        auto data = (PUCHAR)p->DataBuffer;
        // The same set as the drive emulation's: MODE SENSE / SELECT of page 0x3E and READ DVD STRUCTURE of the security sector (address 0xFF02FDFF, layer
        // 0xFE). This used to test the layer in the wrong byte, so a title's own security-sector read failed ("dirty disc": Prince of Persia).
        bool security = hardware::ide::IsDvdSecurityCommand(cdb, data, p->DataTransferLength);
        if (security)
            hardware::ide::EmulatedDvdSecurityReply(cdb, data, p->DataTransferLength, &status, &got);
        else if (cdb[0] != 0x00) // TEST UNIT READY
            status = STATUS_INVALID_DEVICE_REQUEST;
        if (!NT_SUCCESS(status) && outLen) {
            static constexpr UCHAR INVALID_COMMAND[18] = {0x70, 0, 5, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0x20}; // fixed format: key 5, ASC 0x20
            memcpy(Irp->UserBuffer, INVALID_COMMAND, sizeof(INVALID_COMMAND));
            return Complete(Irp, STATUS_SUCCESS, sizeof(INVALID_COMMAND));
        }
        return Complete(Irp, status);
    }
    default:
        XK_SERIAL("vd:   not supported\n");
        return Complete(Irp, STATUS_INVALID_DEVICE_REQUEST);
    }
}

// --- Mount and unmount

void Unmount(ULONG n) {
    VD_SLOT *s = &VirtualDiscSlots[n - 1];
    SavedVirtualDiscs[n - 1].InUse = 0;
    if (!s->Mounted)
        return;
    s->Mounted = FALSE;
    if (VirtualDvdSlot == (LONG)n) {
        ULONG other = 3 - n;
        const VD_SLOT &slot = VirtualDiscSlots[other - 1];
        VirtualDvdSlot = slot.Mounted && IsDvdType(slot.Type) ? (LONG)other : 0;
        if (hardware::ide::DvdDeviceObject)
            IoDismountVolume(hardware::ide::DvdDeviceObject); // the next open mounts the drive (or the other image)
        titles::TitleDiscAuthenticated = 0;
    }
    if (s->Device && s->Device->MountedOrSelfDevice != s->Device)
        IoDismountVolume(s->Device);
    while (s->Busy) { // requests that started before the unmount
        core::SleepMilliseconds(1);
    }
    if (s->LinkMade) {
        io::DeleteLink(SavedVirtualDiscs[n - 1].Link);
        s->LinkMade = FALSE;
    }
    for (ULONG i = 0; i < s->Parts; i++) {
        NtClose(s->Part[i].File);
        if (s->Part[i].Window)
            ExFreePool(s->Part[i].Window);
    }
    if (s->Block)
        ExFreePool(s->Block);
    s->Block = nullptr;
    memset(s->Part, 0, sizeof(s->Part));
    s->Parts = 0;
    XK_SERIAL("vd: slot %lu unmounted\n", n);
}

void UnmountAll() {
    for (ULONG n = 1; n <= VD_SLOTS; n++)
        Unmount(n);
}

NTSTATUS OpenPart(const CHAR *Path, HANDLE *File, ULONGLONG *Size) {
    NTSTATUS status = io::OpenFile(Path, GENERIC_READ, FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE, File);
    if (!NT_SUCCESS(status))
        return status;
    struct {
        LARGE_INTEGER AllocationSize, EndOfFile;
        ULONG NumberOfLinks;
        BOOLEAN DeletePending, Directory;
    } info = {};
    IO_STATUS_BLOCK iosb;
    status = NtQueryInformationFile(*File, &iosb, &info, sizeof(info), FileStandardInformation);
    if (!NT_SUCCESS(status)) {
        NtClose(*File);
        return status;
    }
    *Size = (ULONGLONG)info.EndOfFile.QuadPart;
    return STATUS_SUCCESS;
}

// Bring slot n up from SavedVirtualDiscs[n - 1]: open the parts, read the format, create the device and the link.
NTSTATUS Attach(ULONG n) {
    VD_SAVED *saved = &SavedVirtualDiscs[n - 1];
    VD_SLOT *s = &VirtualDiscSlots[n - 1];
    NTSTATUS status = STATUS_SUCCESS;
    s->Type = saved->Type;
    s->Skip = 0;
    s->Length = 0;
    s->Parts = 0;
    for (ULONG i = 0; i < saved->Parts && NT_SUCCESS(status); i++) {
        VD_PART *p = &s->Part[i];
        ULONGLONG size;
        status = OpenPart(saved->Path[i], &p->File, &size);
        if (!NT_SUCCESS(status))
            break;
        s->Parts++;
        p->Start = s->Length;
        if (s->Type == 'd') {
            // CCI header: magic, header size 0x20, image size, index offset, block size 0x800, version 1, alignment 2.
            UCHAR h[32];
            status = ReadFile(p->File, 0, h, sizeof(h));
            if (NT_SUCCESS(status) && (*(PULONG)h != CCI_MAGIC || *(PULONG)(h + 4) != 0x20 ||
                                       *(PULONG)(h + 0x18) != VD_SECTOR || h[0x1C] != 1 || h[0x1D] != 2))
                status = STATUS_UNRECOGNIZED_MEDIA_;
            if (!NT_SUCCESS(status))
                break;
            p->Length = *(ULONGLONG *)(h + 8) & ~(ULONGLONG)(VD_SECTOR - 1);
            p->IndexAt = *(ULONGLONG *)(h + 0x10);
            p->Blocks = (ULONG)(p->Length / VD_SECTOR);
            p->WindowFirst = 0xFFFFFFFF;
            p->Window = (PULONG)ExAllocatePoolWithTag((CCI_WINDOW + 1) * 4, 'iCdV');
            if (!p->Window) {
                status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
        } else {
            p->Length = size & ~(ULONGLONG)(VD_SECTOR - 1);
        }
        s->Length += p->Length;
    }
    if (NT_SUCCESS(status) && s->Type == 'd' && !(s->Block = (PUCHAR)ExAllocatePoolWithTag(2 * VD_SECTOR, 'bCdV')))
        status = STATUS_INSUFFICIENT_RESOURCES;
    if (NT_SUCCESS(status) && s->Type == 'D' && s->Part[0].Length > VD_GAME_PARTITION + 0x10800) {
        // A full disc dump: the game partition's volume descriptor (sector 32 of it) starts and ends with the magic.
        auto sector = (PUCHAR)ExAllocatePoolWithTag(VD_SECTOR, 'sCdV');
        if (sector) {
            if (NT_SUCCESS(ReadFile(s->Part[0].File, VD_GAME_PARTITION + 32 * VD_SECTOR, sector, VD_SECTOR)) && memcmp(sector, "MICROSOFT*XBOX*MEDIA",
                20) == 0 && memcmp(sector + VD_SECTOR - 20, "MICROSOFT*XBOX*MEDIA", 20) == 0) {
                s->Skip = VD_GAME_PARTITION;
                s->Length -= VD_GAME_PARTITION;
            }
            ExFreePool(sector);
        }
    }
    if (NT_SUCCESS(status) && !s->Length)
        status = STATUS_UNRECOGNIZED_MEDIA_;
    if (NT_SUCCESS(status) && !s->Device) {
        CHAR name[32];
        snprintf(name, sizeof(name), "\\Device\\Virtual0\\Image%lu", n);
        status = io::CreateDevice(&VirtualDiscDriverObject, sizeof(ULONG), name, FILE_DEVICE_CD_ROM, &s->Device);
        if (NT_SUCCESS(status)) {
            *(PULONG)s->Device->DeviceExtension = n;
            s->Device->Flags |= DO_DIRECT_IO | 0x40;
            s->Device->AlignmentRequirement = 1;
            s->Device->SectorSize = VD_SECTOR;
            s->Device->Flags &= ~DO_DEVICE_INITIALIZING;
        } else {
            s->Device = nullptr;
        }
    }
    if (!NT_SUCCESS(status)) {
        for (ULONG i = 0; i < s->Parts; i++) {
            NtClose(s->Part[i].File);
            if (s->Part[i].Window)
                ExFreePool(s->Part[i].Window);
        }
        if (s->Block)
            ExFreePool(s->Block);
        s->Block = nullptr;
        memset(s->Part, 0, sizeof(s->Part));
        s->Parts = 0;
        saved->InUse = 0;
        XK_SERIAL("vd: slot %lu: %s failed %#lx\n", n, saved->Path[0], status);
        return status;
    }
    // The image's own link, unless it names the drive (which already reaches the image).
    s->LinkMade = FALSE;
    if (saved->Link[0]) {
        if (strcmp(saved->Link, "\\Device\\CdRom0") != 0 && strcmp(saved->Link, "\\??\\CdRom0:") != 0) {
            CHAR name[32];
            snprintf(name, sizeof(name), "\\Device\\Virtual0\\Image%lu", n);
            s->LinkMade = NT_SUCCESS(io::CreateLink(saved->Link, name));
        }
    }
    s->Mounted = TRUE;
    if (IsDvdType(s->Type)) {
        VirtualDvdSlot = (LONG)n;
        titles::TitleDiscAuthenticated = 0;
        if (hardware::ide::DvdDeviceObject)
            IoDismountVolume(hardware::ide::DvdDeviceObject); // the next open mounts the image
    }
    XK_SERIAL("vd: slot %lu: %c, %lu part(s), %#llx bytes%s: %s\n", n, s->Type, (ULONG)s->Parts, s->Length, s->Skip ? " (full dump)" : "", saved->Path[0]);
    return STATUS_SUCCESS;
}

// A counted ANSI string from the request, copied (bounded) into Out.
bool CopyName(const UCHAR *Field, CHAR *Out) {
    auto str = (const OBJECT_STRING *)Field;
    ULONG n = str->Length < VD_NAME ? str->Length : VD_NAME;
    Out[0] = 0;
    if (!n)
        return true;
    if (!str->Buffer || !MmIsAddressValid(str->Buffer) || !MmIsAddressValid(str->Buffer + n - 1))
        return false;
    memcpy(Out, str->Buffer, n);
    Out[n] = 0;
    return true;
}

// The mount request (Hermes's, src/external.h: NKPatcher's with its dword count split into count and type): {count, type, -, -, path[8] (counted strings at
// 4 + 8 i), link at 0x44}. NKPatcher's layout, as ISO launcher (attach) XBEs send it, ends after the paths (0x44 bytes): no link (spec/oxos_internal/16 §2).
NTSTATUS MountRequest(ULONG Slot, const UCHAR *In, ULONG InLength) {
    if (!In || InLength < 0x44 || !In[0] || In[0] > 2)
        return STATUS_INVALID_DEVICE_REQUEST;
    UCHAR type = In[1];
    if (type == 0)
        type = 'D'; // "replace \Device\CdRom0": every DVD image does here
    if (!IsDvdType(type))
        return STATUS_INVALID_DEVICE_REQUEST; // hard-disk and memory-unit images: not supported (yet)
    if (Slot == 0) { // the control device: the first free slot
        for (Slot = 1; Slot <= VD_SLOTS && VirtualDiscSlots[Slot - 1].Mounted; Slot++) {
            // Find the first free slot.
        }
        if (Slot > VD_SLOTS)
            return STATUS_INVALID_DEVICE_REQUEST;
    } else if (VirtualDiscSlots[Slot - 1].Mounted) {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    VD_SAVED *saved = &SavedVirtualDiscs[Slot - 1];
    memset(saved, 0, sizeof(*saved));
    saved->Type = type;
    saved->Parts = In[0];
    for (ULONG i = 0; i < saved->Parts; i++) {
        if (!CopyName(In + 4 + 8 * i, saved->Path[i]) || !saved->Path[i][0])
            return STATUS_INVALID_DEVICE_REQUEST;
    }
    if (InLength >= 0x4C && !CopyName(In + 0x44, saved->Link))
        return STATUS_INVALID_DEVICE_REQUEST;
    saved->InUse = 1;
    saved->MountedByLastTitle = 1;
    NTSTATUS status = Attach(Slot);
    return NT_SUCCESS(status) ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_REQUEST;
}

// --- The driver (control device and image devices)

NTSTATUS NTAPI VirtualDiscCreateClose(PDEVICE_OBJECT, PIRP Irp) {
    return Complete(Irp, STATUS_SUCCESS);
}

NTSTATUS NTAPI VirtualDiscRead(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    ULONG n = *(PULONG)DeviceObject->DeviceExtension;
    VD_SLOT *s = n ? &VirtualDiscSlots[n - 1] : nullptr;
    if (!s)
        return Complete(Irp, STATUS_INVALID_DEVICE_REQUEST);
    InterlockedIncrement(&s->Busy);
    NTSTATUS status = s->Mounted ? ImageRead(s, Irp) : Complete(Irp, STATUS_NO_MEDIA_IN_DEVICE_);
    InterlockedDecrement(&s->Busy);
    return status;
}

NTSTATUS NTAPI VirtualDiscDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    ULONG n = *(PULONG)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION st = IoGetCurrentIrpStackLocation(Irp);
    ULONG code = st->Parameters.DeviceIoControl.IoControlCode;
#if XK_DEBUG_SERIAL
    if (!n) {
        auto in = (const ULONG *)st->Parameters.DeviceIoControl.InputBuffer;
        ULONG inLength = st->Parameters.DeviceIoControl.InputBufferLength;
        XK_SERIAL("vd: control request %#lx, in %lu bytes (%08lx %08lx %08lx %08lx), out %lu bytes\n", code, inLength, inLength > 3 ? in[0] : 0,
                  inLength > 7 ? in[1] : 0, inLength > 11 ? in[2] : 0, inLength > 15 ? in[3] : 0, st->Parameters.DeviceIoControl.OutputBufferLength);
    }
#endif
    if (code == IOCTL_VD_PRESENT || code == IOCTL_VD_PRESENT2)
        return Complete(Irp, STATUS_SUCCESS);
    if (code == IOCTL_VD_MOUNT || code == IOCTL_VD_MOUNT2 || code == IOCTL_VD_UNMOUNT || code == IOCTL_VD_UNMOUNT2) {
        // As NKPatcher's attach: a mount first unmounts its target (the control device: every slot).
        core::WaitForObject(&VirtualDiscMountLock);
        if (n)
            Unmount(n);
        else
            UnmountAll();
        NTSTATUS status = STATUS_SUCCESS;
        if (code == IOCTL_VD_MOUNT || code == IOCTL_VD_MOUNT2) {
            status = MountRequest(n, (const UCHAR *)st->Parameters.DeviceIoControl.InputBuffer, st->Parameters.DeviceIoControl.InputBufferLength);
        }
        VirtualDiscLastMountStatus = status;
        core::SignalEvent(&VirtualDiscMountLock);
        return Complete(Irp, status);
    }
    VD_SLOT *s = n ? &VirtualDiscSlots[n - 1] : nullptr;
    if (!s)
        return Complete(Irp, STATUS_INVALID_DEVICE_REQUEST);
    InterlockedIncrement(&s->Busy);
    NTSTATUS status = s->Mounted ? ImageControl(s, Irp) : Complete(Irp, STATUS_NO_MEDIA_IN_DEVICE_);
    InterlockedDecrement(&s->Busy);
    return status;
}

} // namespace

DRIVER_OBJECT VirtualDiscDriverObject = {
    nullptr,
    nullptr,
    nullptr,
    {VirtualDiscCreateClose, VirtualDiscCreateClose, VirtualDiscRead, VirtualDiscRead, IoInvalidDeviceRequest, IoInvalidDeviceRequest, IoInvalidDeviceRequest,
     IoInvalidDeviceRequest, IoInvalidDeviceRequest, IoInvalidDeviceRequest, VirtualDiscDeviceControl, IoInvalidDeviceRequest, IoInvalidDeviceRequest,
     IoInvalidDeviceRequest}};

// \Device\CdRom0's read and device-control routines (dvd_drive.cpp): true when a mounted DVD image took the request.
bool ServeVirtualDvd(PIRP Irp, NTSTATUS *Status) {
    LONG n = VirtualDvdSlot;
    if (!n)
        return false;
    VD_SLOT *s = &VirtualDiscSlots[n - 1];
    InterlockedIncrement(&s->Busy);
    if (!s->Mounted) { // unmounted meanwhile: the drive again
        InterlockedDecrement(&s->Busy);
        return false;
    }
    UCHAR major = IoGetCurrentIrpStackLocation(Irp)->MajorFunction;
    *Status = major == IRP_MJ_DEVICE_CONTROL ? ImageControl(s, Irp) : ImageRead(s, Irp);
    InterlockedDecrement(&s->Busy);
    return true;
}

// The loader's media check (titles/title_loader.cpp): a mounted image is an Xbox game disc.
bool IsDvdImageMounted() {
    return VirtualDvdSlot != 0;
}

// Phase 1, after the drive (hardware/ide/ide_channel.cpp): the control device and its links.
void InitVirtualDiscs() {
    KeInitializeEvent(&VirtualDiscMountLock, SynchronizationEvent, TRUE);
    for (auto &s : VirtualDiscSlots)
        KeInitializeEvent(&s.Lock, SynchronizationEvent, TRUE);
    objects::CreateDirectory("\\Device\\Virtual0");
    // Not a mountable type: opening \Device\CdRom1 reaches this driver directly.
    const char *control = "\\Device\\Virtual0\\Image0";
    if (!NT_SUCCESS(io::CreateDevice(&VirtualDiscDriverObject, sizeof(ULONG), control, FILE_DEVICE_UNKNOWN, &VirtualDiscControl)))
        return;
    *(PULONG)VirtualDiscControl->DeviceExtension = 0;
    VirtualDiscControl->Flags &= ~DO_DEVICE_INITIALIZING;
    io::CreateLink("\\Device\\CdRom1", control);
    io::CreateLink("\\??\\CdRom1:", control);
}

bool HasVirtualDiscFromLastTitle() {
    for (const auto &saved : SavedVirtualDiscs) {
        if (saved.InUse && saved.MountedByLastTitle)
            return true;
    }
    return false;
}

void ForgetVirtualDiscMounters() {
    for (auto &saved : SavedVirtualDiscs)
        saved.MountedByLastTitle = 0;
}

void UnmountVirtualDiscs() {
    core::WaitForObject(&VirtualDiscMountLock);
    if (VirtualDiscSlots[0].Mounted || VirtualDiscSlots[1].Mounted)
        VirtualDiscLaunchUnmounts = VirtualDiscLaunchUnmounts + 1;
    UnmountAll();
    core::SignalEvent(&VirtualDiscMountLock);
}

ULONG CopyVirtualDiscMounts(void *Out, ULONG Size) {
    if (Size < sizeof(SavedVirtualDiscs))
        return 0;
    memcpy(Out, SavedVirtualDiscs, sizeof(SavedVirtualDiscs));
    return sizeof(SavedVirtualDiscs);
}

void RestoreVirtualDiscMountsFrom(const void *In, ULONG Size) {
    if (Size != sizeof(SavedVirtualDiscs))
        return;
    memcpy(SavedVirtualDiscs, In, sizeof(SavedVirtualDiscs));
    RestoreVirtualDiscMounts();
}

// The title-launch thread, before the first title (titles/title_loader.cpp): mounts from before a quick reboot come back.
void RestoreVirtualDiscMounts() {
    core::WaitForObject(&VirtualDiscMountLock);
    for (ULONG n = 1; n <= VD_SLOTS; n++) {
        if (SavedVirtualDiscs[n - 1].InUse && !VirtualDiscSlots[n - 1].Mounted)
            Attach(n);
    }
    core::SignalEvent(&VirtualDiscMountLock);
}

} // namespace xk::storage
