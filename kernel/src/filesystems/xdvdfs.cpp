// XDVDFS (Xbox game disc file system), read-only (spec/stock/04c).
#include <filesystems/filesystems.h>
#include <diagnostics/diagnostics.h>
#include <storage/storage.h>
#include <runtime/runtime.h>
#include <io/io.h>
#include <hardware/chipset/chipset.h>

namespace xk::filesystems {

constexpr ULONG XDVDFS_SECTOR = 0x800, XDVDFS_VOLUME_SECTOR = 32;
static const char XdvdfsMagic[] = "MICROSOFT*XBOX*MEDIA";
constexpr ULONG FILE_OPENED = 1;
constexpr NTSTATUS STATUS_MEDIA_WRITE_PROTECTED = (NTSTATUS)0xC00000A2;

// Titles' XGetFilePhysicalSortKey reads the start sector at FsContext + 0 on a "GDFX" volume (spec/oxos_internal/25).
struct XDVDFS_FCB {
    ULONG StartSector; // file data, or the directory table
    LONG ReferenceCount;
    ULONG Size;
    UCHAR Attributes;
    UCHAR NameLength;
    CHAR Name[256];
    ULONG EntryOffset; // FileIndex: the entry's offset in its parent directory
    BOOLEAN Directory, Volume;
};

XK_OFFSET(XDVDFS_FCB, StartSector, 0);

struct XDVDFS_CCB {
    ULONG NextOffset; // where in the directory's table the handle's next query goes on: a listing gives the entries in the order they lie on the disc
    BOOLEAN HaveMask;
    UCHAR MaskLength;
    CHAR Mask[64];
};

struct XDVDFS_VOLUME {
    PDEVICE_OBJECT TargetDevice;
    ULONG RootSector, RootSize;
    LARGE_INTEGER Time;
    LONGLONG MediaLength;
    KEVENT Lock;
    PUCHAR Bounce; // one sector
    FSCACHE_EXTENSION CacheExtension; // the volume's key in the file system cache
};

extern DRIVER_OBJECT XdvdfsDriverObject;
static XDVDFS_VOLUME *XdvdfsVolume(PDEVICE_OBJECT d) {
    return (XDVDFS_VOLUME *)d->DeviceExtension;
}

// --- Reading the disc

// Non-cached reads: straight to the device for whole sectors, partial sectors through the bounce sector.
static NTSTATUS XdvdfsReadDirect(XDVDFS_VOLUME *v, LONGLONG offset, PVOID buffer, ULONG length) {
    PUCHAR out = (PUCHAR)buffer;
    while (length) {
        ULONG within = (ULONG)(offset & (XDVDFS_SECTOR - 1));
        NTSTATUS status;
        if (!within && length >= XDVDFS_SECTOR && !((ULONG)out & 3)) {
            ULONG n = length & ~(XDVDFS_SECTOR - 1);
            LARGE_INTEGER o;
            o.QuadPart = offset;
            status = IoSynchronousFsdRequest(IRP_MJ_READ, v->TargetDevice, out, n, &o);
            if (!NT_SUCCESS(status))
                return status;
            offset += n;
            out += n;
            length -= n;
            continue;
        }
        LARGE_INTEGER o;
        o.QuadPart = offset - within;
        status = IoSynchronousFsdRequest(IRP_MJ_READ, v->TargetDevice, v->Bounce, XDVDFS_SECTOR, &o);
        if (!NT_SUCCESS(status))
            return status;
        ULONG n = XDVDFS_SECTOR - within < length ? XDVDFS_SECTOR - within : length;
        memcpy(out, v->Bounce + within, n);
        offset += n;
        out += n;
        length -= n;
    }
    return STATUS_SUCCESS;
}

// Directory entries: through the file system cache, as the reference.
static NTSTATUS XdvdfsRead(XDVDFS_VOLUME *v, LONGLONG offset, PVOID buffer, ULONG length) {
    return CachedRead(&v->CacheExtension, FO_RANDOM_ACCESS, offset, length, buffer, false);
}

// --- Directories: each is a binary tree of entries, sorted case-insensitively

// Tree order: case-insensitive byte compare, a prefix sorts first.
static int XdvdfsCompare(const CHAR *a, ULONG al, const CHAR *b, ULONG bl) {
    int order = strncasecmp(a, b, al < bl ? al : bl);
    if (order)
        return order;
    return al == bl ? 0 : al < bl ? -1 : 1;
}

// A directory entry as read from the disc: the tree links, the file's extent, attributes and name.
struct XDVDFS_ENTRY {
    USHORT Left, Right; // in dwords from the table start, 0 = none
    ULONG StartSector, Size;
    UCHAR Attributes, NameLength;
    CHAR Name[256];
};

static NTSTATUS XdvdfsReadEntry(XDVDFS_VOLUME *v, XDVDFS_FCB *dir, ULONG offset, XDVDFS_ENTRY *e) {
    if (offset + 14 > dir->Size)
        return (NTSTATUS)0xC0000032; // STATUS_DISK_CORRUPT_ERROR
    UCHAR raw[14 + 255];
    NTSTATUS status = XdvdfsRead(v, (LONGLONG)dir->StartSector * XDVDFS_SECTOR + offset, raw, 14);
    if (!NT_SUCCESS(status))
        return status;
    e->Left = *(USHORT *)raw;
    e->Right = *(USHORT *)(raw + 2);
    e->StartSector = *(ULONG *)(raw + 4);
    e->Size = *(ULONG *)(raw + 8);
    e->Attributes = raw[12];
    e->NameLength = raw[13];
    if (e->Left == 0xFFFF)
        return (NTSTATUS)0xC0000032;
    return XdvdfsRead(v, (LONGLONG)dir->StartSector * XDVDFS_SECTOR + offset + 14, e->Name, e->NameLength);
}

static NTSTATUS XdvdfsLookup(XDVDFS_VOLUME *v, XDVDFS_FCB *dir, const CHAR *name, ULONG len, XDVDFS_ENTRY *e, ULONG *where) {
    if (!dir->Size)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    ULONG offset = 0;
    for (ULONG guard = 0; guard < 65536; guard++) {
        NTSTATUS status = XdvdfsReadEntry(v, dir, offset, e);
        if (!NT_SUCCESS(status))
            return status;
        int c = XdvdfsCompare(name, len, e->Name, e->NameLength);
        if (!c) {
            *where = offset;
            return STATUS_SUCCESS;
        }
        USHORT next = c < 0 ? e->Left : e->Right;
        if (!next)
            return STATUS_OBJECT_NAME_NOT_FOUND;
        offset = next * 4u;
    }
    return (NTSTATUS)0xC0000032;
}

// --- Opening files

static NTSTATUS XdvdfsComplete(PIRP Irp, NTSTATUS Status, ULONG_PTR Information = 0) {
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IofCompleteRequest(Irp, 0);
    return Status;
}

static XDVDFS_FCB *XdvdfsNewFcb(XDVDFS_VOLUME *v, const XDVDFS_ENTRY *e, ULONG where) {
    auto f = (XDVDFS_FCB *)ExAllocatePoolWithTag(sizeof(XDVDFS_FCB), 'fdvX');
    if (!f)
        return nullptr;
    memset(f, 0, sizeof(*f));
    f->ReferenceCount = 1;
    f->StartSector = e->StartSector;
    f->Size = e->Size;
    f->Attributes = e->Attributes;
    f->NameLength = e->NameLength;
    memcpy(f->Name, e->Name, e->NameLength);
    f->EntryOffset = where;
    f->Directory = (e->Attributes & 0x10) != 0;
    return f;
}

static NTSTATUS XdvdfsCreate(XDVDFS_VOLUME *v, PIRP Irp, ULONG_PTR *info) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    ULONG options = s->Parameters.Create.Options & 0xFFFFFF, disposition = s->Parameters.Create.Options >> 24;
    ACCESS_MASK access = s->Parameters.Create.DesiredAccess;
    OBJECT_STRING rest = *s->Parameters.Create.RemainingName;
    XDVDFS_ENTRY e;
    ULONG where = 0;
    XDVDFS_FCB *dir = fo->RelatedFileObject ? (XDVDFS_FCB *)fo->RelatedFileObject->FsContext : nullptr;
    // Nothing on a disc is written: an open that asks to, and a create, are STATUS_ACCESS_DENIED, as the stock kernel answers them (the conformance
    // title's io.disc_file.answers); a title that then tries again for reading only gets its file.
    if ((access & (FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | FILE_WRITE_ATTRIBUTES)) || (disposition != FILE_OPEN && disposition != FILE_OPEN_IF))
        return STATUS_ACCESS_DENIED;
    SHARE_ACCESS share; // read-only media: nothing conflicts, but the file object needs its access bits
    IoSetShareAccess(access, s->Parameters.Create.ShareAccess, fo, &share);
    if (!dir && !rest.Length) { // the volume itself
        e = {0, 0, 0, 0, 0, 0, {}};
        XDVDFS_FCB *f = XdvdfsNewFcb(v, &e, 0);
        if (!f)
            return STATUS_INSUFFICIENT_RESOURCES;
        f->Volume = TRUE;
        fo->FsContext = f;
        *info = FILE_OPENED;
        return STATUS_SUCCESS;
    }
    // Start at the root (or the related directory) and walk the path.
    e = {0, 0, v->RootSector, v->RootSize, 0x10, 0, {}};
    if (dir) {
        if (!dir->Directory)
            return STATUS_INVALID_PARAMETER;
        e.StartSector = dir->StartSector;
        e.Size = dir->Size;
        e.Attributes = dir->Attributes;
        e.NameLength = dir->NameLength;
        memcpy(e.Name, dir->Name, dir->NameLength);
        where = dir->EntryOffset;
    } else if (rest.Buffer[0] != '\\') {
        return STATUS_OBJECT_NAME_INVALID;
    }
    if (rest.Length > 1 && rest.Buffer[rest.Length - 1] == '\\')
        rest.Length--;
    bool trailing = s->Parameters.Create.RemainingName->Length != rest.Length;
    while (rest.Length) {
        if (rest.Buffer[0] == '\\') {
            rest.Buffer++;
            rest.Length--;
        }
        USHORT n = 0;
        while (n < rest.Length && rest.Buffer[n] != '\\')
            n++;
        if (!n) {
            if (rest.Length)
                return STATUS_OBJECT_NAME_INVALID;
            break; // "\" = root
        }
        if (!(e.Attributes & 0x10))
            return STATUS_OBJECT_PATH_NOT_FOUND;
        XDVDFS_FCB parent = {};
        parent.StartSector = e.StartSector;
        parent.Size = e.Size;
        NTSTATUS status = XdvdfsLookup(v, &parent, rest.Buffer, n, &e, &where);
        rest.Buffer += n;
        rest.Length = (USHORT)(rest.Length - n);
        if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
            if (rest.Length)
                return STATUS_OBJECT_PATH_NOT_FOUND;
            return STATUS_OBJECT_NAME_NOT_FOUND; // for FILE_OPEN_IF too: the name is missing, as the stock kernel says
        }
        if (!NT_SUCCESS(status))
            return status;
    }
    bool isDir = e.Attributes & 0x10;
    if (isDir && (options & FILE_NON_DIRECTORY_FILE))
        return (NTSTATUS)0xC00000BA; // STATUS_FILE_IS_A_DIRECTORY
    if (!isDir && ((options & FILE_DIRECTORY_FILE) || trailing))
        return (NTSTATUS)0xC0000103; // STATUS_NOT_A_DIRECTORY
    XDVDFS_FCB *f = XdvdfsNewFcb(v, &e, where);
    if (!f)
        return STATUS_INSUFFICIENT_RESOURCES;
    auto ccb = (XDVDFS_CCB *)ExAllocatePoolWithTag(sizeof(XDVDFS_CCB), 'cdvX');
    if (!ccb) {
        ExFreePool(f);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memset(ccb, 0, sizeof(*ccb));
    fo->FsContext = f;
    fo->FsContext2 = ccb;
    *info = FILE_OPENED;
    return STATUS_SUCCESS;
}

// The volume's lock. A thread that holds it cannot be suspended (a critical region, as for the hard disk's: HDDFS): a title that suspended one of its threads
// in the middle of a disc read left every other disc read waiting for ever.
static void LockVolume(XDVDFS_VOLUME *v) {
    KeEnterCriticalRegion();
    core::WaitForObject(&v->Lock);
}

static void UnlockVolume(XDVDFS_VOLUME *v) {
    core::SignalEvent(&v->Lock);
    KeLeaveCriticalRegion();
}

static NTSTATUS NTAPI XdvdfsFsdCreate(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    LockVolume(v);
    ULONG_PTR info = 0;
    NTSTATUS status = XdvdfsCreate(v, Irp, &info);
    UnlockVolume(v);
    return XdvdfsComplete(Irp, status, NT_SUCCESS(status) ? info : 0);
}

// --- The other requests: close, read, information, directory listings, volume queries

static NTSTATUS NTAPI XdvdfsFsdClose(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    PFILE_OBJECT fo = IoGetCurrentIrpStackLocation(Irp)->FileObject;
    LockVolume(v);
    if (fo->FsContext)
        ExFreePool(fo->FsContext);
    if (fo->FsContext2)
        ExFreePool(fo->FsContext2);
    fo->FsContext = fo->FsContext2 = nullptr;
    UnlockVolume(v);
    return XdvdfsComplete(Irp, STATUS_SUCCESS);
}

static NTSTATUS NTAPI XdvdfsFsdRead(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    auto f = (XDVDFS_FCB *)fo->FsContext;
    if (!f)
        return XdvdfsComplete(Irp, STATUS_INVALID_PARAMETER);
    if (f->Volume) { // raw sectors of the disc
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return IofCallDriver(v->TargetDevice, Irp);
    }
    if (f->Directory)
        return XdvdfsComplete(Irp, STATUS_INVALID_DEVICE_REQUEST);
    LARGE_INTEGER offset = s->Parameters.Read.ByteOffset;
    ULONG length = s->Parameters.Read.Length;
    // Non-cached reads start on a sector, but their length need not be whole sectors: the reference rounds the transfer up and reports the length clipped to
    // the file (Halo 2 reads its map files' tails this way).
    // End of file comes first: after such a tail the file position is the (unaligned) file size, and the next read must report END_OF_FILE (Brute Force copies
    // its .tgz files to the cache partition until it sees it).
    if (offset.HighPart || offset.LowPart >= f->Size)
        return XdvdfsComplete(Irp, length ? STATUS_END_OF_FILE : STATUS_SUCCESS);
    if ((fo->Flags & FO_NO_INTERMEDIATE_BUFFERING) && (offset.LowPart & (XDVDFS_SECTOR - 1))) {
        XK_SERIAL("xdvdfs: non-cached read %#lx at unaligned %#lx (file sector %#lx)\n", length, offset.LowPart, f->StartSector);
        return XdvdfsComplete(Irp, STATUS_INVALID_PARAMETER);
    }
    // The reference rounds a read that ends the file up to whole sectors only when the caller asked for at least that much (0x8002b4e0): then the transfer may
    // fill the buffer up to the sector's end.
    bool toEnd = length >= ((f->Size + XDVDFS_SECTOR - 1) & ~(XDVDFS_SECTOR - 1)) - offset.LowPart;
    if (length > f->Size - offset.LowPart)
        length = f->Size - offset.LowPart;
    LONGLONG disc = (LONGLONG)f->StartSector * XDVDFS_SECTOR + offset.LowPart;
    // A non-cached read that passed the checks is the drive's, which returns STATUS_PENDING for it whatever the transfer then does (spec/stock/04c §2, read
    // completion): on an asynchronous file object it completes as a pended one. A synchronous file object gets the final status, as the reference's caller
    // after the I/O manager's wait.
    bool pend = (fo->Flags & FO_NO_INTERMEDIATE_BUFFERING) && !(fo->Flags & FO_SYNCHRONOUS_IO);
    LockVolume(v);
    // Cached reads go through the file system cache (CachedRead decides what is copied from cache buffers).
    auto read = [&](ULONG done, PVOID buffer, ULONG bytes) {
        if (fo->Flags & FO_NO_INTERMEDIATE_BUFFERING)
            return XdvdfsReadDirect(v, disc + done, buffer, bytes);
        return CachedRead(&v->CacheExtension, fo->Flags, disc + done, bytes, buffer, toEnd && done + bytes == length);
    };
    NTSTATUS status = STATUS_SUCCESS;
    if (!Irp->SegmentArray) {
        status = read(0, Irp->UserBuffer, length);
    } else {
        // A scatter read (NtReadFileScatter) has no buffer: one page of the transfer goes to each element of its segment array (spec/stock/11 §5).
        for (ULONG done = 0, i = 0; done < length && NT_SUCCESS(status); i++) {
            ULONG run = length - done < PAGE_SIZE ? length - done : PAGE_SIZE;
            status = read(done, Irp->SegmentArray[i].Buffer, run);
            done += run;
        }
    }
    UnlockVolume(v);
    if (!NT_SUCCESS(status)) {
        XK_SERIAL("xdvdfs: read %#lx at %#lx (file sector %#lx, %s): %#lx\n", length, offset.LowPart, f->StartSector,
                  (fo->Flags & FO_NO_INTERMEDIATE_BUFFERING) ? "non-cached" : "cached", status);
    }
    if (NT_SUCCESS(status) && (fo->Flags & FO_SYNCHRONOUS_IO))
        fo->CurrentByteOffset.QuadPart = offset.QuadPart + length;
    if (pend) {
        IoMarkIrpPending(Irp);
        XdvdfsComplete(Irp, status, NT_SUCCESS(status) ? length : 0);
        return STATUS_PENDING;
    }
    return XdvdfsComplete(Irp, status, NT_SUCCESS(status) ? length : 0);
}

// What a query or a listing reports for an entry: read-only, and a folder's own bit, whatever else the entry holds, as the stock kernel does
// (spec/stock/04c): a title sees the same attributes whichever tool made the disc image.
static ULONG XdvdfsAttributes(UCHAR a) {
    return (a & FILE_ATTRIBUTE_DIRECTORY) | FILE_ATTRIBUTE_READONLY;
}

static NTSTATUS NTAPI XdvdfsFsdQueryInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    auto f = (XDVDFS_FCB *)fo->FsContext;
    auto out = (PUCHAR)Irp->UserBuffer;
    if (!f || f->Volume)
        return XdvdfsComplete(Irp, STATUS_INVALID_PARAMETER);
    switch (s->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation:
        for (int i = 0; i < 4; i++)
            ((PLARGE_INTEGER)out)[i] = v->Time;
        *(PULONG)(out + 32) = XdvdfsAttributes(f->Attributes);
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 40);
    case FileStandardInformation:
        memset(out, 0, 24);
        ((PULONG)out)[0] = f->Size; // AllocationSize: the length, as the stock kernel reports it
        ((PULONG)out)[2] = f->Size;
        ((PULONG)out)[4] = 1;
        out[21] = f->Directory;
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 24);
    case FileInternalInformation:
        ((PULONG)out)[0] = f->StartSector;
        ((PULONG)out)[1] = 0;
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 8);
    case FilePositionInformation:
        *(PLARGE_INTEGER)out = fo->CurrentByteOffset;
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 8);
    case FileNetworkOpenInformation:
        memset(out, 0, 56);
        for (int i = 0; i < 4; i++)
            ((PLARGE_INTEGER)out)[i] = v->Time;
        ((PULONG)out)[8] = f->Size; // AllocationSize
        ((PULONG)out)[10] = f->Size;
        ((PULONG)out)[12] = XdvdfsAttributes(f->Attributes);
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 56);
    default:
        return XdvdfsComplete(Irp, STATUS_INVALID_PARAMETER);
    }
}

static NTSTATUS NTAPI XdvdfsFsdSetInformation(PDEVICE_OBJECT, PIRP Irp) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    if (s->Parameters.SetFile.FileInformationClass == FilePositionInformation) {
        s->FileObject->CurrentByteOffset = *(PLARGE_INTEGER)Irp->UserBuffer;
        return XdvdfsComplete(Irp, STATUS_SUCCESS);
    }
    return XdvdfsComplete(Irp, STATUS_MEDIA_WRITE_PROTECTED);
}

static NTSTATUS NTAPI XdvdfsFsdDirectoryControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    auto f = (XDVDFS_FCB *)fo->FsContext;
    auto ccb = (XDVDFS_CCB *)fo->FsContext2;
    if (s->MinorFunction != 1 || !f || !f->Directory || !ccb)
        return XdvdfsComplete(Irp, STATUS_INVALID_PARAMETER);
    if (s->Parameters.QueryDirectory.FileInformationClass != FileDirectoryInformation)
        return XdvdfsComplete(Irp, STATUS_INVALID_INFO_CLASS);
    bool first = !ccb->HaveMask;
    POBJECT_STRING mask = s->Parameters.QueryDirectory.FileName;
    if (first) { // the handle's template, kept from its first query (spec/stock/04b §2)
        ULONG length;
        NTSTATUS taken = TakeNamePattern(mask, ccb->Mask, sizeof(ccb->Mask), &length);
        if (!NT_SUCCESS(taken))
            return XdvdfsComplete(Irp, taken);
        ccb->MaskLength = (UCHAR)length;
        ccb->HaveMask = TRUE;
    }
    if (first || (s->Flags & SL_RESTART_SCAN)) {
        ccb->NextOffset = 0;
        first = true;
    }
    ULONG len = s->Parameters.QueryDirectory.Length;
    LockVolume(v);
    NTSTATUS status = (NTSTATUS)0x80000006; // STATUS_NO_MORE_FILES
    ULONG used = 0;
    // The entries as they lie in the directory's table, one after the other, which is the order the stock kernel lists them in (the conformance title's
    // io.disc_file.answers) and takes one read of the table for a whole listing. (Until 2026-12-11 each entry was found by a walk of the name tree from
    // its root: sorted by name, and a folder of a few thousand entries took millions of reads.)
    while (ccb->NextOffset + 14 <= f->Size) {
        XDVDFS_ENTRY e;
        ULONG where = ccb->NextOffset;
        NTSTATUS st = XdvdfsReadEntry(v, f, where, &e);
        if (st == (NTSTATUS)0xC0000032) { // here only its answer to a left link of 0xFFFF: the rest of this sector holds no entry (it is filled with 0xFF)
            ccb->NextOffset = (where | (XDVDFS_SECTOR - 1)) + 1;
            continue;
        }
        if (!NT_SUCCESS(st)) {
            status = st;
            break;
        }
        ccb->NextOffset = where + ((14 + e.NameLength + 3) & ~3u);
        if (!e.NameLength || (ccb->MaskLength && !MatchNamePattern(ccb->Mask, ccb->MaskLength, e.Name, e.NameLength)))
            continue;
        if (len < 0x40) {
            status = STATUS_BUFFER_TOO_SMALL_IO;
            ccb->NextOffset = where;
            break;
        }
        auto p = (PUCHAR)Irp->UserBuffer;
        memset(p, 0, 0x40); // FileIndex stays 0
        for (int i = 0; i < 4; i++)
            ((PLARGE_INTEGER)(p + 8))[i] = v->Time;
        bool dir = e.Attributes & 0x10;
        *(PULONG)(p + 0x28) = dir ? 0 : e.Size;
        *(PULONG)(p + 0x30) = dir ? 0 : e.Size; // AllocationSize: the length
        *(PULONG)(p + 0x38) = XdvdfsAttributes(e.Attributes);
        *(PULONG)(p + 0x3C) = e.NameLength;
        ULONG room = len - 0x40, copy = e.NameLength < room ? e.NameLength : room;
        memcpy(p + 0x40, e.Name, copy);
        used = 0x40 + copy;
        status = copy < e.NameLength ? (NTSTATUS)0x80000005 : STATUS_SUCCESS;
        break;
    }
    UnlockVolume(v);
    if (status == (NTSTATUS)0x80000006 && first)
        status = (NTSTATUS)0xC000000F; // STATUS_NO_SUCH_FILE
    return XdvdfsComplete(Irp, status, used);
}

static NTSTATUS NTAPI XdvdfsFsdQueryVolume(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    auto out = (PULONG)Irp->UserBuffer;
    ULONG len = s->Parameters.QueryVolume.Length;
    switch (s->Parameters.QueryVolume.FsInformationClass) {
    case FileFsSizeInformation:
        if (len < 24)
            return XdvdfsComplete(Irp, STATUS_INFO_LENGTH_MISMATCH);
        out[0] = (ULONG)(v->MediaLength / XDVDFS_SECTOR);
        out[1] = 0;
        out[2] = out[3] = 0;
        out[4] = 1;
        out[5] = XDVDFS_SECTOR;
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 24);
    case FileFsDeviceInformation:
        if (len < 8)
            return XdvdfsComplete(Irp, STATUS_INFO_LENGTH_MISMATCH);
        out[0] = FILE_DEVICE_CD_ROM;
        out[1] = 1; // FILE_REMOVABLE_MEDIA
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 8);
    case FileFsAttributeInformation:
        if (len < 16) // the three fields and the name's four bytes: the stock kernel answers into 16 bytes
            return XdvdfsComplete(Irp, STATUS_INFO_LENGTH_MISMATCH);
        // The name titles' libraries expect for the disc's file system (XGetFilePhysicalSortKey); no attribute flags, as the stock kernel reports.
        out[0] = 0;
        out[1] = 255;
        out[2] = 4; // the name's length
        memcpy(out + 3, "GDFX", 4);
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 16);
    case FileFsVolumeInformation:
        if (len < 18)
            return XdvdfsComplete(Irp, STATUS_INFO_LENGTH_MISMATCH);
        memset(out, 0, 18);
        *(PLARGE_INTEGER)out = v->Time;
        return XdvdfsComplete(Irp, STATUS_SUCCESS, 18);
    default:
        return XdvdfsComplete(Irp, STATUS_INVALID_PARAMETER);
    }
}

static NTSTATUS NTAPI XdvdfsFsdPassDown(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    IoCopyCurrentIrpStackLocationToNext(Irp);
    return IofCallDriver(XdvdfsVolume(DeviceObject)->TargetDevice, Irp);
}

static NTSTATUS NTAPI XdvdfsFsdSuccess(PDEVICE_OBJECT, PIRP Irp) {
    return XdvdfsComplete(Irp, STATUS_SUCCESS);
}

// --- Dismounting, the driver object, mounting

static NTSTATUS NTAPI XdvdfsDismountVolume(PDEVICE_OBJECT DeviceObject) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (v->TargetDevice->MountedOrSelfDevice == DeviceObject)
        v->TargetDevice->MountedOrSelfDevice = nullptr;
    KfLowerIrql(old);
    IoDeleteDevice(DeviceObject);
    return STATUS_SUCCESS;
}

static void NTAPI XdvdfsDeleteVolume(PDEVICE_OBJECT DeviceObject) {
    XDVDFS_VOLUME *v = XdvdfsVolume(DeviceObject);
    InvalidateCacheDevice(&v->CacheExtension);
    ExFreePool(v->Bounce);
    ObfDereferenceObject(v->TargetDevice);
    ObfDereferenceObject(DeviceObject); // the creation's reference: a delete routine drops it (spec/stock/11 §2)
}

DRIVER_OBJECT XdvdfsDriverObject = {
    nullptr,
    XdvdfsDeleteVolume,
    XdvdfsDismountVolume,
    // A flush succeeds: there is nothing to write (the stock kernel answers STATUS_INVALID_DEVICE_REQUEST on a disc file).
    {XdvdfsFsdCreate, XdvdfsFsdClose, XdvdfsFsdRead, IoInvalidDeviceRequest, XdvdfsFsdQueryInformation, XdvdfsFsdSetInformation, XdvdfsFsdSuccess,
     XdvdfsFsdQueryVolume, XdvdfsFsdDirectoryControl, io::DismountOnlyFsControl, XdvdfsFsdPassDown, IoInvalidDeviceRequest, IoInvalidDeviceRequest,
     XdvdfsFsdSuccess}};

static NTSTATUS MountXdvdfs(PDEVICE_OBJECT TargetDevice);

// The mount, with the front LED flashing green fast while it runs (the disc's authentication and first reads, which take seconds on a disc that spins up
// or reads badly; user, 2026-12-10), back to solid green when it ends, whatever its result.
NTSTATUS XdvdfsMountVolume(PDEVICE_OBJECT TargetDevice) {
    hardware::chipset::SetBootLed(hardware::chipset::LED_GREEN_FLASHING);
    NTSTATUS status = MountXdvdfs(TargetDevice);
    hardware::chipset::SetBootLed(hardware::chipset::LED_GREEN);
    return status;
}

static NTSTATUS MountXdvdfs(PDEVICE_OBJECT TargetDevice) {
    DISK_GEOMETRY g;
    // Authenticate an Xbox game disc first (the result only matters to the XBE loader's media check).
    IoSynchronousDeviceIoControlRequest(0x24080, TargetDevice, nullptr, 0, nullptr, 0, nullptr, FALSE);
    NTSTATUS status =
        IoSynchronousDeviceIoControlRequest(0x2404C, TargetDevice, nullptr, 0, &g, sizeof(g), nullptr, FALSE);
    if (!NT_SUCCESS(status))
        return status;
    auto sector = (PUCHAR)ExAllocatePoolWithTag(XDVDFS_SECTOR, 'bdvX');
    if (!sector)
        return STATUS_INSUFFICIENT_RESOURCES;
    LARGE_INTEGER o;
    o.QuadPart = XDVDFS_VOLUME_SECTOR * XDVDFS_SECTOR;
    status = IoSynchronousFsdRequest(IRP_MJ_READ, TargetDevice, sector, XDVDFS_SECTOR, &o);
    bool ok = NT_SUCCESS(status);
    for (ULONG i = 0; ok && i < 20; i++)
        ok = sector[i] == (UCHAR)XdvdfsMagic[i] && sector[0x7EC + i] == (UCHAR)XdvdfsMagic[i];
    if (!ok) {
        ExFreePool(sector);
        return NT_SUCCESS(status) ? STATUS_UNRECOGNIZED_VOLUME : status;
    }
    PDEVICE_OBJECT dev;
    status = IoCreateDevice(&XdvdfsDriverObject, sizeof(XDVDFS_VOLUME), nullptr, 8, FALSE, &dev);
    if (!NT_SUCCESS(status)) {
        ExFreePool(sector);
        return status;
    }
    dev->StackSize = (CHAR)(dev->StackSize + TargetDevice->StackSize);
    dev->SectorSize = XDVDFS_SECTOR;
    XDVDFS_VOLUME *v = XdvdfsVolume(dev);
    v->TargetDevice = TargetDevice;
    v->RootSector = *(ULONG *)(sector + 20);
    v->RootSize = *(ULONG *)(sector + 24);
    v->Time = *(PLARGE_INTEGER)(sector + 28);
    v->MediaLength = g.Cylinders.QuadPart * XDVDFS_SECTOR;
    v->CacheExtension.TargetDeviceObject = TargetDevice;
    v->CacheExtension.PartitionLength.QuadPart = v->MediaLength;
    v->CacheExtension.SectorSize = XDVDFS_SECTOR;
    v->Bounce = sector;
    KeInitializeEvent(&v->Lock, SynchronizationEvent, TRUE);
    ObfReferenceObject(TargetDevice);
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    TargetDevice->MountedOrSelfDevice = dev;
    return STATUS_SUCCESS;
}

} // namespace xk::filesystems
