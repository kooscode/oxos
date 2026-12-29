// FATX: IRP dispatch — create, cleanup/close, read/write, information, directory and volume queries (spec/stock/04b).
#include <filesystems/hddfs/hddfs.h>
#include <filesystems/hddfs/read_plan.h>
#include <diagnostics/diagnostics.h>
#include <hardware/ide/ide.h>
#include <hardware/chipset/chipset.h>
#define OXOS_SDK_IN_KERNEL // oxos_sdk.h without oxos_kernel.h: the kernel has its own types
#include <oxos_sdk.h>

namespace xk::filesystems {

XK_PERSIST bool ExfatShownAsFatx; // filesystems.h

static NTSTATUS HDDFSComplete(PIRP Irp, NTSTATUS Status, ULONG_PTR Information = 0) {
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IofCompleteRequest(Irp, 0);
    return Status;
}

static HDDFS_FCB *HDDFSFcbOf(PFILE_OBJECT f) {
    return (HDDFS_FCB *)f->FsContext;
}

// Access allowed by the attributes (spec/stock/04b): rights FATX has no use for, and the volume-label, device and "normal" attribute bits, are refused; a
// read-only file or directory refuses write rights once it exists (a new one is created with the attribute and any access: titles extract read-only files and
// write them), and delete-on-close always.
static NTSTATUS HDDFSCheckAttributes(ACCESS_MASK access, ULONG options, UCHAR attributes, bool creating) {
    if ((attributes & 0xC8) || (access & 0xFEE0FE00))
        return STATUS_ACCESS_DENIED;
    if (attributes & FILE_ATTRIBUTE_READONLY) {
        if (!creating && (access & 0xFEE0FE46)) // write data, append, write EA, and the bits above
            return STATUS_ACCESS_DENIED;
        if (options & FILE_DELETE_ON_CLOSE)
            return (NTSTATUS)0xC0000121; // STATUS_CANNOT_DELETE
    }
    return STATUS_SUCCESS;
}

static void HDDFSSplitElement(OBJECT_STRING *rest, OBJECT_STRING *element) {
    if (rest->Length && rest->Buffer[0] == '\\') {
        rest->Buffer++;
        rest->Length--;
    }
    USHORT n = 0;
    while (n < rest->Length && rest->Buffer[n] != '\\')
        n++;
    *element = {n, n, rest->Buffer};
    rest->Buffer += n;
    rest->Length = (USHORT)(rest->Length - n);
}

// Opens hold one FCB reference (dropped at CLOSE) and one cleanup count (dropped at CLEANUP).
static NTSTATUS HDDFSOpenFcb(HDDFS_VOLUME *v, PIO_STACK_LOCATION s, HDDFS_FCB *f, PFILE_OBJECT fo) {
    ACCESS_MASK access = s->Parameters.Create.DesiredAccess;
    ULONG share = s->Parameters.Create.ShareAccess;
    NTSTATUS status = f->CleanupCount ? IoCheckShareAccess(access, share, fo, &f->ShareAccess, TRUE) : (IoSetShareAccess(access, share, fo, &f->ShareAccess),
                                      STATUS_SUCCESS);
    if (!NT_SUCCESS(status))
        return status;
    auto ccb = (HDDFS_CCB *)ExAllocatePoolWithTag(sizeof(HDDFS_CCB), 'cxtF');
    if (!ccb) {
        IoRemoveShareAccess(fo, &f->ShareAccess);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    memset(ccb, 0, sizeof(*ccb));
    f->ReferenceCount++;
    f->CleanupCount++;
    fo->FsContext = f;
    fo->FsContext2 = ccb;
    return STATUS_SUCCESS;
}

// The attribute a file gets when its data changes: the archive attribute on exFAT, as a PC sets it (its backup tools go by it), and none on FATX, where
// the stock kernel never sets it (the conformance title's io.attributes: a file made with no attribute still reports FILE_ATTRIBUTE_NORMAL after a write).
static UCHAR HDDFSArchiveOnChange(const HDDFS_VOLUME *v) {
    return v->IsEXFAT ? FILE_ATTRIBUTE_ARCHIVE : 0;
}

static NTSTATUS HDDFSCommonCreate(HDDFS_VOLUME *v, PIRP Irp, ULONG_PTR *Information) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    ULONG options = s->Parameters.Create.Options & 0xFFFFFF, disposition = s->Parameters.Create.Options >> 24;
    UCHAR attributes = (UCHAR)(s->Parameters.Create.FileAttributes & 0x37) & ~FILE_ATTRIBUTE_DIRECTORY;
    OBJECT_STRING rest = *s->Parameters.Create.RemainingName;
    bool openTarget = s->Flags & 4; // SL_OPEN_TARGET_DIRECTORY (rename)

    if (options & 0x2000)
        return (NTSTATUS)0xC0000002; // FILE_OPEN_BY_FILE_ID: STATUS_NOT_IMPLEMENTED
    if (Irp->Overlay.AllocationSize.HighPart)
        return STATUS_INVALID_PARAMETER;

    HDDFS_FCB *dir;
    PFILE_OBJECT related = fo->RelatedFileObject;
    if (related) {
        dir = HDDFSFcbOf(related);
        if (!dir || !(dir->Flags & FCB_DIRECTORY))
            return STATUS_INVALID_PARAMETER;
        if (dir->Flags & FCB_DELETE_PENDING)
            return (NTSTATUS)0xC0000056; // STATUS_DELETE_PENDING
        if (rest.Length && rest.Buffer[0] == '\\')
            return STATUS_OBJECT_NAME_INVALID;
    } else {
        if (!rest.Length) { // the volume itself
            if (disposition != FILE_OPEN && disposition != FILE_OPEN_IF)
                return STATUS_ACCESS_DENIED;
            if (options & FILE_DIRECTORY_FILE)
                return (NTSTATUS)0xC0000103; // STATUS_NOT_A_DIRECTORY
            if (options & FILE_DELETE_ON_CLOSE)
                return (NTSTATUS)0xC0000121; // STATUS_CANNOT_DELETE
            NTSTATUS status = HDDFSOpenFcb(v, s, &v->VolumeFcb, fo);
            *Information = FILE_OPENED;
            return status;
        }
        if (rest.Buffer[0] != '\\')
            return STATUS_OBJECT_NAME_INVALID;
        dir = &v->RootFcb;
    }
    if (!v->IsEXFAT && rest.Length > FATX_MAX_PATH)
        return STATUS_OBJECT_NAME_INVALID;
    bool trailingSlash = rest.Length > 1 && rest.Buffer[rest.Length - 1] == '\\';
    while (rest.Length > 1 && rest.Buffer[rest.Length - 1] == '\\') // doubled or longer too ("U:\<save folder>\\"), as those before a name below
        rest.Length--;

    // Opening the root directory ("\") or the related directory itself (empty name).
    if (!rest.Length || (rest.Length == 1 && rest.Buffer[0] == '\\' && !related)) {
        if (openTarget)
            return STATUS_INVALID_PARAMETER;
        if (disposition != FILE_OPEN && disposition != FILE_OPEN_IF)
            return STATUS_OBJECT_NAME_COLLISION;
        if (options & FILE_NON_DIRECTORY_FILE)
            return (NTSTATUS)0xC00000BA; // STATUS_FILE_IS_A_DIRECTORY
        *Information = FILE_OPENED;
        return HDDFSOpenFcb(v, s, dir, fo);
    }

    // Walk to the parent of the final element, creating FCBs for the directories on the way.
    HDDFS_FCB *parent = dir;
    parent->ReferenceCount++; // held while walking
    OBJECT_STRING element;
    NTSTATUS status = STATUS_SUCCESS;
    // Doubled separators ("dir\\name", also at the start) are taken as one, wherever they are. The reference accepts one only while the folders before it
    // are open (spec/stock/04b), which depends on what else is open: Brute Force opens its textures as "z:\splash_screen\\textures-splash_screen.tex", and
    // a title that saves its profile as "U:\<save>\\Profiles" found the profile "damaged" when its save folder was not open.
    while (rest.Length >= 2 && rest.Buffer[0] == '\\' && rest.Buffer[1] == '\\') {
        rest.Buffer++;
        rest.Length--;
    }
    for (;;) {
        HDDFSSplitElement(&rest, &element);
        if (!HDDFSIsValidName(v, &element)) {
            status = STATUS_OBJECT_NAME_INVALID;
            break;
        }
        while (rest.Length >= 2 && rest.Buffer[1] == '\\') {
            rest.Buffer++;
            rest.Length--;
        }
        if (!rest.Length)
            break;
        HDDFS_FCB *child = HDDFSFindOpenFcb(parent, element.Buffer, element.Length);
        if (!child) {
            HDDFS_ENTRY e;
            ULONG index;
            status = HDDFSLookup(v, parent, &element, &e, &index);
            if (status == STATUS_OBJECT_NAME_NOT_FOUND)
                status = STATUS_OBJECT_PATH_NOT_FOUND;
            if (NT_SUCCESS(status) && !(e.FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                status = STATUS_OBJECT_PATH_NOT_FOUND;
            if (NT_SUCCESS(status) && !(child = HDDFSCreateFcb(parent, &e, index)))
                status = STATUS_INSUFFICIENT_RESOURCES;
            if (!NT_SUCCESS(status))
                break;
        } else if (!(child->Flags & FCB_DIRECTORY)) {
            status = STATUS_OBJECT_PATH_NOT_FOUND;
            break;
        }
        child->ReferenceCount++;
        HDDFSDereferenceFcb(parent);
        parent = child;
    }
    if (!NT_SUCCESS(status)) {
        HDDFSDereferenceFcb(parent);
        return status;
    }

    if (openTarget) {
        // Rename target: open the parent directory; Information says whether the final name exists.
        HDDFS_ENTRY e;
        ULONG index;
        NTSTATUS look = HDDFSLookup(v, parent, &element, &e, &index);
        status = HDDFSOpenFcb(v, s, parent, fo);
        *Information = NT_SUCCESS(look) ? FILE_OPENED /*FILE_EXISTS*/ : FILE_CREATED /*FILE_DOES_NOT_EXIST*/;
        HDDFSDereferenceFcb(parent);
        return status;
    }

    ACCESS_MASK access = s->Parameters.Create.DesiredAccess;
    // A file whose delete is pending and that a handle still has open is opened as any other, as the stock kernel does (the conformance title's
    // io.delete_file); it goes when its last handle is closed.
    HDDFS_FCB *f = HDDFSFindOpenFcb(parent, element.Buffer, element.Length);
    bool created = false;
    if (!f) {
        HDDFS_ENTRY e;
        ULONG index;
        status = HDDFSLookup(v, parent, &element, &e, &index);
        if (status == STATUS_OBJECT_NAME_NOT_FOUND) {
            if (parent->Flags & FCB_DELETE_PENDING) {
                status = (NTSTATUS)0xC0000056;
            } else if (disposition == FILE_OPEN || disposition == FILE_OVERWRITE) {
                status = STATUS_OBJECT_NAME_NOT_FOUND;
            } else if (trailingSlash && (options & FILE_NON_DIRECTORY_FILE)) {
                status = STATUS_OBJECT_NAME_INVALID;
            } else {
                bool isDir = options & FILE_DIRECTORY_FILE;
                UCHAR attrs = (UCHAR)(attributes | (isDir ? FILE_ATTRIBUTE_DIRECTORY : 0));
                status = HDDFSCheckAttributes(access, options, attrs, true);
                ULONG first = 0;
                if (NT_SUCCESS(status) && isDir) // a new directory gets one cluster of end markers
                    status = HDDFSInitDirectory(v, &first);
                if (NT_SUCCESS(status))
                    status = HDDFSCreateDirent(v, parent, &element, attrs, first, &index);
                if (!NT_SUCCESS(status) && first)
                    HDDFSFreeChain(v, first, 1); // the new directory's one cluster
                if (NT_SUCCESS(status)) {
                    HDDFS_ENTRY pe;
                    status = HDDFSReadEntry(v, parent, index, &pe);
                    if (NT_SUCCESS(status) && !(f = HDDFSCreateFcb(parent, &pe, index)))
                        status = STATUS_INSUFFICIENT_RESOURCES;
                    created = true;
                    // Preallocate; the file size stays 0. Not on exFAT: an entry set cannot hold more clusters than its length, and a PC's check would free the
                    // rest (spec 07 §3a); clusters come with the writes.
                    if (NT_SUCCESS(status) && Irp->Overlay.AllocationSize.LowPart && !isDir && !v->IsEXFAT) {
                        status = HDDFSSetFileSize(v, f, Irp->Overlay.AllocationSize.LowPart);
                        f->FileSize = 0;
                        HDDFSFlushFcb(v, f);
                    }
                }
            }
        } else if (NT_SUCCESS(status) && !(f = HDDFSCreateFcb(parent, &e, index))) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!NT_SUCCESS(status)) {
            HDDFSDereferenceFcb(parent);
            return status;
        }
    }

    if (!created) {
        if (!(f->Flags & FCB_DIRECTORY)) {
            if (disposition == FILE_CREATE)
                status = STATUS_OBJECT_NAME_COLLISION;
            else if (trailingSlash || (options & FILE_DIRECTORY_FILE))
                status = (NTSTATUS)0xC0000103; // STATUS_NOT_A_DIRECTORY
        } else if (disposition != FILE_OPEN && disposition != FILE_OPEN_IF) {
            status = STATUS_OBJECT_NAME_COLLISION;
        } else if (options & FILE_NON_DIRECTORY_FILE) {
            status = (NTSTATUS)0xC00000BA; // STATUS_FILE_IS_A_DIRECTORY
        }
        if (NT_SUCCESS(status))
            status = HDDFSCheckAttributes(access, options, f->Attributes, false);
    }
    ULONG info = created ? FILE_CREATED : FILE_OPENED;
    // A file that is open through another handle is not overwritten or superseded, whatever sharing the handles allow: the stock kernel answers
    // STATUS_SHARING_VIOLATION and the file keeps its length (the conformance title's io.create.sharing). Emptied under the handle that has it open,
    // that handle's owner would go on with a file it did not expect.
    if (NT_SUCCESS(status) && !created && f->CleanupCount &&
        (disposition == FILE_SUPERSEDE || disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF))
        status = STATUS_SHARING_VIOLATION;
    if (NT_SUCCESS(status))
        status = HDDFSOpenFcb(v, s, f, fo);
    if (NT_SUCCESS(status) && !created &&
        (disposition == FILE_SUPERSEDE || disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF)) {
        f->Attributes = (UCHAR)(attributes | HDDFSArchiveOnChange(v));
        f->LastWriteTime = HDDFSCurrentTimestamp();
        status = HDDFSSetFileSize(v, f, 0);
        if (NT_SUCCESS(status)) {
            info = FILE_OVERWRITTEN; // for a supersede too: the stock kernel reports 3 for all three (the conformance title's io.create.dispositions)
        } else {
            IoRemoveShareAccess(fo, &f->ShareAccess);
            f->CleanupCount--;
            f->ReferenceCount--;
            ExFreePool(fo->FsContext2);
            fo->FsContext = fo->FsContext2 = nullptr;
        }
    }
    if (NT_SUCCESS(status) && (options & FILE_DELETE_ON_CLOSE) && !(f->Flags & FCB_DIRECTORY))
        f->Flags |= FCB_DELETE_PENDING;
    if (!NT_SUCCESS(status) && f && f->ReferenceCount == 0) {
        f->ReferenceCount++; // drop an FCB nobody uses
        HDDFSDereferenceFcb(f);
    }
    HDDFSDereferenceFcb(parent);
    *Information = info;
    return status;
}

static NTSTATUS NTAPI HDDFSFsdCreate(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    HDDFSAcquireVolume(v);
    ULONG_PTR info = 0;
    NTSTATUS status = HDDFSCommonCreate(v, Irp, &info);
    HDDFSReleaseVolume(v);
    return HDDFSComplete(Irp, status, NT_SUCCESS(status) ? info : 0);
}

static NTSTATUS NTAPI HDDFSFsdCleanup(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PFILE_OBJECT fo = IoGetCurrentIrpStackLocation(Irp)->FileObject;
    HDDFS_FCB *f = HDDFSFcbOf(fo);
    NTSTATUS status = STATUS_SUCCESS;
    if (f) {
        HDDFSAcquireVolume(v);
        IoRemoveShareAccess(fo, &f->ShareAccess);
        f->CleanupCount--;
        if (v->Dismounted) {
            // Nothing is written for a dismounted volume: the entry this file knows, and its clusters, may be a new volume's by now (HDDFSFsd).
        } else if (f->CleanupCount == 0 && (f->Flags & FCB_DELETE_PENDING) && !(f->Flags & (FCB_ROOT | FCB_VOLUME))) {
            status = HDDFSDeleteDirent(v, f);
        } else if (f->Flags & FCB_DIRENT_DIRTY) {
            status = HDDFSFlushFcb(v, f);
        }
        HDDFSReleaseVolume(v);
    }
    return HDDFSComplete(Irp, status);
}

static NTSTATUS NTAPI HDDFSFsdClose(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PFILE_OBJECT fo = IoGetCurrentIrpStackLocation(Irp)->FileObject;
    HDDFS_FCB *f = HDDFSFcbOf(fo);
    if (f) {
        HDDFSAcquireVolume(v);
        if (fo->FsContext2)
            ExFreePool(fo->FsContext2);
        fo->FsContext = fo->FsContext2 = nullptr;
        HDDFSDereferenceFcb(f);
        HDDFSReleaseVolume(v);
    }
    return HDDFSComplete(Irp, STATUS_SUCCESS);
}

// --- Read / write

static_assert(HDDFS_TOUCH_PAGE_SIZE == PAGE_SIZE);

struct HDDFS_RUN_ENV {
    static constexpr ULONG BLOCK = HDDFS_BLOCK_SIZE;
    HDDFS_VOLUME *V;

    // Touch one byte of a page in a split read's destination so a reserved page is committed through the title's exception handler before DMA starts.
    void TouchByte(PUCHAR address) {
        volatile UCHAR *q = address;
        *q = *q;
    }

    NTSTATUS Direct(bool write, LONGLONG disk, PUCHAR buffer, ULONG bytes) {
        if (write) {
            // Read one byte of each source page first (never write: the buffer may be read-only) so reserved pages commit before DMA starts.
            for (PUCHAR p = buffer; p < buffer + bytes; p = (PUCHAR)(((ULONG_PTR)p + PAGE_SIZE) & ~(ULONG_PTR)(PAGE_SIZE - 1)))
                (void)*(volatile UCHAR *)p;
            HDDFSInvalidateRange(V, disk, bytes);
        }
        return HDDFSDeviceIo(V, write ? IRP_MJ_WRITE : IRP_MJ_READ, disk, buffer, bytes);
    }

    NTSTATUS Cache(bool write, LONGLONG disk, PUCHAR buffer, ULONG bytes) {
        LONGLONG block = disk & ~(LONGLONG)(HDDFS_BLOCK_SIZE - 1);
        ULONG start = (ULONG)(disk - block);
        PUCHAR data;
        NTSTATUS status = HDDFSMapBlock(V, block, &data);
        if (NT_SUCCESS(status)) {
            if (write) {
                memcpy(data + start, buffer, bytes);
                status = HDDFSWriteBlockRange(V, block, start, bytes);
            } else {
                memcpy(buffer, data + start, bytes);
            }
        }
        return status;
    }
};

// throughCache: every byte goes through the block cache; nothing is transferred straight between the disk and the caller's buffer.
static NTSTATUS HDDFSTransfer(HDDFS_VOLUME *v, HDDFS_FCB *f, bool write, ULONGLONG offset, PUCHAR buffer, ULONG length, bool throughCache = false) {
    HDDFS_RUN_ENV env = {v};
    while (length) {
        ULONG within = (ULONG)offset & (v->BytesPerCluster - 1), cluster;
        NTSTATUS status = HDDFSClusterAtIndex(v, f, (ULONG)(offset >> v->ClusterShift), &cluster);
        if (!NT_SUCCESS(status))
            return status == STATUS_END_OF_FILE ? (NTSTATUS)0xC0000032 : status;
        // Extend the run over physically consecutive clusters.
        ULONG run = v->BytesPerCluster - within, c = cluster;
        while (run < length) {
            ULONG next;
            status = HDDFSNextCluster(v, f, c, &next);
            if (!NT_SUCCESS(status) || next != c + 1)
                break;
            c = next;
            run += v->BytesPerCluster;
        }
        if (run > length)
            run = length;
        LONGLONG disk = HDDFSClusterOffset(v, cluster) + within;
        ULONG used = 0;
        status = HDDFSTransferRun(env, disk, run, buffer, throughCache, write, v->SectorSize - 1, used);
        if (!NT_SUCCESS(status))
            return status;
        // The end of a file that was never written reads as zeros, whatever its clusters hold (spec/oxos_internal/07_exfat_driver.md §2.0h).
        ULONGLONG written = HDDFSFileSize64(f) - f->EXFATUnwritten;
        if (!write && offset + used > written) {
            ULONG keep = offset < written ? (ULONG)(written - offset) : 0;
            memset(buffer + keep, 0, used - keep);
        }
        offset += used;
        buffer += used;
        length -= used;
    }
    return STATUS_SUCCESS;
}

// Scatter/gather: one page-sized piece of the transfer per segment element (spec/stock/11 §5).
static NTSTATUS HDDFSTransferIrp(HDDFS_VOLUME *v, HDDFS_FCB *f, PIRP Irp, bool write, ULONGLONG offset, PUCHAR buffer, ULONG length,
                                 bool throughCache = false) {
    if (!Irp->SegmentArray)
        return HDDFSTransfer(v, f, write, offset, buffer, length, throughCache);
    for (ULONG i = 0; length; i++) {
        ULONG run = length < PAGE_SIZE ? length : PAGE_SIZE;
        NTSTATUS status = HDDFSTransfer(v, f, write, offset, (PUCHAR)Irp->SegmentArray[i].Buffer, run);
        if (!NT_SUCCESS(status))
            return status;
        offset += run;
        length -= run;
    }
    return STATUS_SUCCESS;
}

#if XK_DEBUG_SERIAL
// Debug (serial builds): a title that reads the same thing again and again. The last 8 reads are kept; when a read repeats the one before it exactly, they are
// printed once, then the repeat count at each power of two. Each keeps a copy of the file's name and size: its FCB may be closed and freed by the time the
// log is printed (a dashboard's repeated read after a quick reboot stopped a serial kernel on a freed FCB, 2026-11-17).
constexpr ULONG READ_LOG_NAME = 32; // characters of the file's name kept
struct HDDFS_READ_LOG {
    HDDFS_FCB *Fcb;            // which file (compared, never followed)
    char Name[READ_LOG_NAME];  // its name, cut to READ_LOG_NAME characters
    ULONG NameLength;
    ULONG FileSize;
    ULONGLONG Offset;
    ULONG Length, Done;
    NTSTATUS Status;
};
static HDDFS_READ_LOG HDDFSReadLog[8];
static ULONG HDDFSReadCount, HDDFSRepeats;

static void HDDFSLogRead(HDDFS_FCB *f, ULONGLONG offset, ULONG length, NTSTATUS status, ULONG done) {
    HDDFS_READ_LOG &last = HDDFSReadLog[(HDDFSReadCount - 1) & 7];
    if (HDDFSReadCount && last.Fcb == f && last.Offset == offset && last.Length == length) {
        HDDFSRepeats++;
        if (HDDFSRepeats == 1) {
            for (ULONG i = HDDFSReadCount > 8 ? HDDFSReadCount - 8 : 0; i < HDDFSReadCount; i++) {
                HDDFS_READ_LOG &r = HDDFSReadLog[i & 7];
                XK_SERIAL("hddfs: read %.*s size %lx offset %lx length %lx -> %08lx, %lx bytes\n", (int)r.NameLength, r.Name, r.FileSize, (ULONG)r.Offset,
                          r.Length, (ULONG)r.Status, r.Done);
            }
        }
        if (!(HDDFSRepeats & (HDDFSRepeats - 1))) {
            XK_SERIAL("hddfs: the same read %lu times (%.*s offset %lx -> %08lx, %lx bytes)\n", HDDFSRepeats + 1, (int)f->NameLength, f->Name, (ULONG)offset,
                      (ULONG)status, done);
        }
        return;
    }
    HDDFSRepeats = 0;
    HDDFS_READ_LOG &entry = HDDFSReadLog[HDDFSReadCount++ & 7];
    entry.Fcb = f;
    entry.NameLength = f->NameLength < READ_LOG_NAME ? f->NameLength : READ_LOG_NAME;
    memcpy(entry.Name, f->Name, entry.NameLength);
    entry.FileSize = f->FileSize;
    entry.Offset = offset;
    entry.Length = length;
    entry.Done = done;
    entry.Status = status;
}
#endif

static NTSTATUS NTAPI HDDFSFsdReadWrite(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    HDDFS_FCB *f = HDDFSFcbOf(fo);
    bool write = s->MajorFunction == IRP_MJ_WRITE;
    ULONG length = s->Parameters.Read.Length;
    LARGE_INTEGER offset = s->Parameters.Read.ByteOffset;
    PUCHAR buffer = (PUCHAR)Irp->UserBuffer;
    if (!f || (f->Flags & FCB_DIRECTORY))
        return HDDFSComplete(Irp, STATUS_INVALID_DEVICE_REQUEST);
    if (f->Flags & FCB_VOLUME) {
        // Raw access to the partition through a volume handle: pass down unchanged (exFAT: a folder partition has no sectors of its own, see
        // EXFATVolumeTransfer).
        if (v->IsEXFAT)
            return EXFATVolumeTransfer(v, Irp);
        if (write) { // a format's new tables: what the block cache holds of these places is no longer what the disk holds
            HDDFSAcquireVolume(v);
            HDDFSInvalidateRange(v, offset.QuadPart, length);
            HDDFSReleaseVolume(v);
        }
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return IofCallDriver(v->TargetDevice, Irp);
    }
    // Non-cached and scatter/gather transfers must be sector-aligned (offset and requested length). For reads the reference checks this only after the
    // end-of-file test: a read at the end of a file whose size is not whole sectors reports STATUS_END_OF_FILE, not an invalid parameter (the stock dashboard
    // reads files that way).
    bool unaligned = ((fo->Flags & FO_NO_INTERMEDIATE_BUFFERING) || Irp->SegmentArray) && ((offset.LowPart | length) & (v->SectorSize - 1));
    if (write && unaligned)
        return HDDFSComplete(Irp, STATUS_INVALID_PARAMETER);
    // The reference pends exactly one kind of transfer (spec/stock/04b, asynchronous completion): a non-cached one on an asynchronous file object (no
    // FO_SYNCHRONOUS_IO) that reaches the disk: length above 0, sector-aligned, a read starting inside the file, a write that does not extend it. It decides
    // before the transfer, so the caller gets STATUS_PENDING whatever the disk then reports, and the result arrives in its I/O status block. Titles depend on
    // it (an overlapped streaming loop that only advances on a pending read; XMV playback). Ours transfers synchronously, then completes the request as a
    // pended one.
    bool asyncNoCache = !(fo->Flags & FO_SYNCHRONOUS_IO) && (Irp->Flags & IRP_NOCACHE) && length && !unaligned;
    bool pend = false;
    HDDFSAcquireVolume(v);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG done = 0;
    if (write) {
        ULONGLONG size = HDDFSFileSize64(f);
        if (offset.HighPart == -1 && offset.LowPart == 0xFFFFFFFF) // FILE_WRITE_TO_END_OF_FILE
            offset.QuadPart = (LONGLONG)size;
        ULONGLONG end = (ULONGLONG)offset.QuadPart + length;
        pend = asyncNoCache && end <= size;
        // Growing the file checks the size: past 4 GB only on exFAT (HDDFSSetFileSize).
        if (offset.QuadPart < 0)
            status = (NTSTATUS)0xC000007F; // STATUS_DISK_FULL
        else if (length && end > size)
            status = HDDFSSetFileSize(v, f, end);
        if (NT_SUCCESS(status) && length)
            status = HDDFSTransferIrp(v, f, Irp, true, (ULONGLONG)offset.QuadPart, buffer, length);
        if (NT_SUCCESS(status)) {
            done = length;
            f->EXFATUnwritten = 0; // a file the console writes to counts as written to its end (spec/oxos_internal/07_exfat_driver.md §2.0h)
            f->LastWriteTime = HDDFSCurrentTimestamp();
            f->Attributes |= HDDFSArchiveOnChange(v);
            f->Flags |= FCB_DIRENT_DIRTY;
        }
    } else {
        ULONGLONG size = HDDFSFileSize64(f);
        if (offset.QuadPart < 0 || (ULONGLONG)offset.QuadPart >= size) {
            status = length ? STATUS_END_OF_FILE : STATUS_SUCCESS;
        } else if (unaligned) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            ULONGLONG left = size - (ULONGLONG)offset.QuadPart;
            done = left < length ? (ULONG)left : length;
            pend = asyncNoCache;
            // A cached read of a file opened for random access is copied out of cache buffers in full, as the reference (spec/stock/16, reads). The
            // processor then writes the caller's buffer itself, so a title that reserves memory and commits each page from its exception handler when it is
            // first touched gets its data, where a disk transfer would leave pages it has not committed yet empty.
            bool throughCache = !(Irp->Flags & IRP_NOCACHE) && !Irp->SegmentArray && (fo->Flags & FO_RANDOM_ACCESS);
            status = HDDFSTransferIrp(v, f, Irp, false, (ULONGLONG)offset.QuadPart, buffer, done, throughCache);
            if (!NT_SUCCESS(status))
                done = 0;
        }
    }
    if (NT_SUCCESS(status) && (fo->Flags & FO_SYNCHRONOUS_IO))
        fo->CurrentByteOffset.QuadPart = offset.QuadPart + done;
#if XK_DEBUG_SERIAL
    if (!write)
        HDDFSLogRead(f, (ULONGLONG)offset.QuadPart, length, status, done);
#endif
    HDDFSReleaseVolume(v);
    if (pend) {
        IoMarkIrpPending(Irp);
        HDDFSComplete(Irp, status, done);
        return STATUS_PENDING;
    }
    return HDDFSComplete(Irp, status, done);
}

// --- Information

static void HDDFSFillTimes(HDDFS_FCB *f, PLARGE_INTEGER times /*creation, access, write, change*/) {
    HDDFSTimestampToTime(f->CreationTime, &times[0]);
    HDDFSTimestampToTime(f->LastAccessTime, &times[1]);
    HDDFSTimestampToTime(f->LastWriteTime, &times[2]);
    times[3] = times[2];
}

static ULONG HDDFSAttributesOut(UCHAR a) {
    return a ? a : FILE_ATTRIBUTE_NORMAL;
}

static ULONG HDDFSFullName(HDDFS_FCB *f, PCHAR out, ULONG max) {
    if (f->Flags & FCB_ROOT) {
        if (max)
            out[0] = '\\';
        return 1;
    }
    ULONG n = HDDFSFullName(f->Parent, out, max);
    if (f->Parent->Flags & FCB_ROOT)
        n = 0;
    if (n < max)
        out[n] = '\\';
    n++;
    for (ULONG i = 0; i < f->NameLength; i++, n++) {
        if (n < max)
            out[n] = f->Name[i];
    }
    return n;
}

static NTSTATUS NTAPI HDDFSFsdQueryInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    HDDFS_FCB *f = HDDFSFcbOf(fo);
    ULONG len = s->Parameters.QueryFile.Length;
    auto out = (PUCHAR)Irp->UserBuffer;
    if (!f || (f->Flags & FCB_VOLUME))
        return HDDFSComplete(Irp, STATUS_INVALID_PARAMETER);
    HDDFSAcquireVolume(v);
    NTSTATUS status = STATUS_SUCCESS;
    ULONG info = 0;
    LARGE_INTEGER times[4];
    HDDFSFillTimes(f, times);
    switch (s->Parameters.QueryFile.FileInformationClass) {
    case FileBasicInformation:
        memcpy(out, times, 32);
        *(PULONG)(out + 32) = HDDFSAttributesOut(f->Attributes);
        info = 40;
        break;
    case FileStandardInformation: {
        auto p = (PULONG)out;
        *(ULONGLONG *)p = HDDFSFileSize64(f);
        p[2] = f->FileSize;
        p[3] = f->FileSizeHigh;
        p[4] = 1;
        out[20] = (f->Flags & FCB_DELETE_PENDING) != 0;
        out[21] = (f->Flags & FCB_DIRECTORY) != 0;
        info = 24;
        break;
    }
    case FileInternalInformation:
        ((PULONG)out)[0] = f->FirstCluster;
        ((PULONG)out)[1] = 0;
        info = 8;
        break;
    case FileEaInformation:
        *(PULONG)out = 0;
        info = 4;
        break;
    case FilePositionInformation:
        *(PLARGE_INTEGER)out = fo->CurrentByteOffset;
        info = 8;
        break;
    case FileNameInformation: {
        ULONG n = HDDFSFullName(f, (PCHAR)out + 4, len - 4);
        *(PULONG)out = n;
        info = 4 + (n < len - 4 ? n : len - 4);
        if (n > len - 4)
            status = (NTSTATUS)0x80000005; // STATUS_BUFFER_OVERFLOW
        break;
    }
    case FileNetworkOpenInformation: {
        memcpy(out, times, 32);
        auto p = (PULONG)(out + 32);
        *(ULONGLONG *)p = HDDFSFileSize64(f);
        p[2] = f->FileSize;
        p[3] = f->FileSizeHigh;
        p[4] = HDDFSAttributesOut(f->Attributes);
        p[5] = 0;
        info = 56;
        break;
    }
    case FileAllInformation: {
        // Basic, Standard, Internal, Ea, Access, Position, Mode, Alignment, Name.
        memset(out, 0, 0x68);
        memcpy(out, times, 32);
        *(PULONG)(out + 32) = HDDFSAttributesOut(f->Attributes);
        *(ULONGLONG *)(out + 40) = HDDFSFileSize64(f);
        *(PULONG)(out + 48) = f->FileSize;
        *(PULONG)(out + 52) = f->FileSizeHigh;
        *(PULONG)(out + 56) = 1;
        out[60] = (f->Flags & FCB_DELETE_PENDING) != 0;
        out[61] = (f->Flags & FCB_DIRECTORY) != 0;
        *(PULONG)(out + 64) = f->FirstCluster;
        *(PLARGE_INTEGER)(out + 80) = fo->CurrentByteOffset;
        ULONG room = len - 0x64;
        ULONG n = HDDFSFullName(f, (PCHAR)out + 0x64, room);
        *(PULONG)(out + 0x60) = n;
        info = 0x64 + (n < room ? n : room);
        if (n > room)
            status = (NTSTATUS)0x80000005;
        break;
    }
    default:
        status = STATUS_INVALID_PARAMETER;
    }
    HDDFSReleaseVolume(v);
    return HDDFSComplete(Irp, status, info);
}

static NTSTATUS HDDFSRename(HDDFS_VOLUME *v, HDDFS_FCB *f, PFILE_OBJECT target, PUCHAR in) {
    // FILE_RENAME_INFORMATION: {BOOLEAN ReplaceIfExists; HANDLE RootDirectory; OBJECT_STRING FileName}
    BOOLEAN replace = in[0];
    auto name = (POBJECT_STRING)(in + 8);
    OBJECT_STRING rest = *name, element;
    if (!rest.Length)
        return STATUS_INVALID_PARAMETER; // an empty new name, as on the stock kernel (spec stock/34 §5.7 (g))
    // The I/O manager resolved the target directory when one is given (RootDirectory or an absolute name).
    HDDFS_FCB *dir = target ? HDDFSFcbOf(target) : f->Parent;
    while (rest.Length) // final element of the new name
        HDDFSSplitElement(&rest, &element);
    if (!dir || !HDDFSIsValidName(v, &element) || (f->Flags & FCB_ROOT))
        return STATUS_OBJECT_NAME_INVALID;
    for (HDDFS_FCB *p = dir; p; p = p->Parent) {
        if (p == f)
            return STATUS_INVALID_PARAMETER; // into its own subtree
    }
    if (f->Flags & FCB_DIRECTORY && !IsListEmpty(&f->ChildList))
        return STATUS_ACCESS_DENIED; // open children
    HDDFS_ENTRY existing; // the file the rename replaces, or the empty entry a move makes
    ULONG index = ~0u;    // set by HDDFSLookup only when the name exists
    NTSTATUS status = HDDFSLookup(v, dir, &element, &existing, &index);
    bool exists = NT_SUCCESS(status); // the new name is taken: by another file, or by this one in another case
    if (!exists && status != STATUS_OBJECT_NAME_NOT_FOUND)
        return status;
    if (dir == f->Parent && (!exists || index == f->DirentIndex)) { // a new name in its folder, or the same in another case: the entry rewritten in place
        f->NameLength = (UCHAR)element.Length;
        memcpy(f->Name, element.Buffer, element.Length);
        return HDDFSFlushFcb(v, f);
    }
    // The entry the file leaves, given the clusters of the file it replaces: one delete clears the first and then frees the second.
    HDDFS_FCB old = {}, *oldParent = f->Parent;
    old.Parent = oldParent;
    old.DirentIndex = f->DirentIndex;
    if (exists) {
        if (!replace || (existing.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || HDDFSFindOpenFcb(dir, element.Buffer, element.Length))
            return STATUS_OBJECT_NAME_COLLISION;
        old.FirstCluster = existing.FirstCluster;
        old.EXFATFlags = existing.EXFATFlags;
        old.EXFATAllocClusters = existing.EXFATAllocClusters;
    } else {
        status = HDDFSCreateDirent(v, dir, &element, f->Attributes, 0, &index);
        if (NT_SUCCESS(status))
            status = HDDFSReadEntry(v, dir, index, &existing);
        if (!NT_SUCCESS(status))
            return status;
    }
    // The file's own entry is written over the replaced file's (or over an empty one made under the new name), then its old entry is cleared, then the
    // replaced file's clusters are freed. A power cut in between leaves the file under both names at worst, or the replaced file's clusters marked used with
    // nothing naming them: the new name always names a file, and the file never loses its entry (spec oxos_internal/07 §2.0d).
    UCHAR oldEntries = f->EXFATEntries, oldNameLength = f->NameLength;
    CHAR oldName[sizeof(f->Name)];
    memcpy(oldName, f->Name, oldNameLength);
    f->Parent = dir;
    f->DirentIndex = index;
    f->EXFATEntries = existing.EXFATEntries;
    f->NameLength = (UCHAR)element.Length;
    memcpy(f->Name, element.Buffer, element.Length);
    status = HDDFSFlushFcb(v, f);
    if (!NT_SUCCESS(status)) { // the file stays where it was; an empty entry made for it is cleared again
        if (!exists) {
            HDDFS_FCB empty = {};
            empty.Parent = dir;
            empty.DirentIndex = index;
            HDDFSRemoveDirent(v, &empty);
        }
        f->Parent = oldParent;
        f->DirentIndex = old.DirentIndex;
        f->EXFATEntries = oldEntries;
        f->NameLength = oldNameLength;
        memcpy(f->Name, oldName, oldNameLength);
        return status;
    }
    status = HDDFSDeleteDirent(v, &old);
    if (dir != oldParent) {
        RemoveEntryList(&f->SiblingLink);
        InsertTailList(&dir->ChildList, &f->SiblingLink);
        dir->ReferenceCount++;
        HDDFSDereferenceFcb(oldParent);
    }
    return status;
}

static NTSTATUS NTAPI HDDFSFsdSetInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    HDDFS_FCB *f = HDDFSFcbOf(fo);
    auto in = (PUCHAR)Irp->UserBuffer;
    if (!f || (f->Flags & FCB_VOLUME))
        return HDDFSComplete(Irp, STATUS_INVALID_PARAMETER);
    HDDFSAcquireVolume(v);
    NTSTATUS status = STATUS_SUCCESS;
    switch (s->Parameters.SetFile.FileInformationClass) {
    case FileBasicInformation: {
        // A time of 0 or -1 leaves the stored one, as on the stock kernel (the conformance title's io.times). Nothing is refused: a time the entry cannot
        // hold is stored as the nearest one it can (HDDFSTimeToTimestamp) and the directory attribute is left out for a file, where the stock kernel
        // answers STATUS_INVALID_PARAMETER to both.
        auto t = (PLARGE_INTEGER)in;
        if ((ULONGLONG)t[0].QuadPart + 1 > 1)
            f->CreationTime = HDDFSTimeToTimestamp(&t[0]);
        if ((ULONGLONG)t[1].QuadPart + 1 > 1)
            f->LastAccessTime = HDDFSTimeToTimestamp(&t[1]);
        if ((ULONGLONG)t[2].QuadPart + 1 > 1)
            f->LastWriteTime = HDDFSTimeToTimestamp(&t[2]);
        ULONG a = *(PULONG)(in + 32);
        if (a) {
            a &= 0x27; // READONLY HIDDEN SYSTEM ARCHIVE
            f->Attributes = (UCHAR)(a | (f->Flags & FCB_DIRECTORY ? FILE_ATTRIBUTE_DIRECTORY : 0));
        }
        status = HDDFSFlushFcb(v, f);
        break;
    }
    case FileDispositionInformation:
        if (!*in) {
            f->Flags &= ~FCB_DELETE_PENDING;
        } else if (f->Flags & FCB_ROOT) {
            status = (NTSTATUS)0xC0000121; // STATUS_CANNOT_DELETE
        } else if (f->Attributes & FILE_ATTRIBUTE_READONLY) {
            status = (NTSTATUS)0xC0000121;
        } else if (f->Flags & FCB_DIRECTORY) {
            status = HDDFSIsDirectoryEmpty(v, f);
            if (NT_SUCCESS(status))
                f->Flags |= FCB_DELETE_PENDING;
        } else {
            f->Flags |= FCB_DELETE_PENDING;
        }
        break;
    case FilePositionInformation:
        fo->CurrentByteOffset = *(PLARGE_INTEGER)in;
        break;
    case FileEndOfFileInformation:
    case FileAllocationInformation: {
        LARGE_INTEGER size = *(PLARGE_INTEGER)in;
        if (f->Flags & FCB_DIRECTORY) {
            status = STATUS_INVALID_PARAMETER;
        } else if (size.QuadPart < 0) {
            status = (NTSTATUS)0xC000007F; // STATUS_DISK_FULL
        } else if (s->Parameters.SetFile.FileInformationClass == FileEndOfFileInformation || (ULONGLONG)size.QuadPart < HDDFSFileSize64(f)) {
            status = HDDFSSetFileSize(v, f, (ULONGLONG)size.QuadPart);
        } else if (v->IsEXFAT) { // allocation only: exFAT cannot hold clusters past the length (spec 07 §3a)
        } else { // allocation only grows the chain (FATX: sizes below 4 GB, FileSizeHigh stays 0)
            ULONG keep = f->FileSize;
            status = HDDFSSetFileSize(v, f, (ULONGLONG)size.QuadPart);
            f->FileSize = keep;
            HDDFSFlushFcb(v, f);
        }
        break;
    }
    case FileRenameInformation:
        status = HDDFSRename(v, f, s->Parameters.SetFile.FileObject, in);
        break;
    default:
        status = STATUS_INVALID_PARAMETER;
    }
    HDDFSReleaseVolume(v);
    return HDDFSComplete(Irp, status);
}

// --- Directory enumeration (IRP_MJ_DIRECTORY_CONTROL / IRP_MN_QUERY_DIRECTORY)

static NTSTATUS NTAPI HDDFSFsdDirectoryControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fo = s->FileObject;
    HDDFS_FCB *f = HDDFSFcbOf(fo);
    auto ccb = (HDDFS_CCB *)fo->FsContext2;
    if (s->MinorFunction != 1 || !f || !(f->Flags & FCB_DIRECTORY))
        return HDDFSComplete(Irp, STATUS_INVALID_PARAMETER);
    FILE_INFORMATION_CLASS cls = s->Parameters.QueryDirectory.FileInformationClass;
    ULONG fixed = cls == FileNamesInformation ? 12 : cls == FileDirectoryInformation ? 0x40 : 0;
    if (!fixed)
        return HDDFSComplete(Irp, STATUS_INVALID_INFO_CLASS);
    HDDFSAcquireVolume(v);
    bool first = !ccb->HaveMask;
    POBJECT_STRING mask = s->Parameters.QueryDirectory.FileName;
    if (first) { // the handle's template, kept from its first query (spec/stock/04b §2)
        ULONG length;
        NTSTATUS taken = TakeNamePattern(mask, ccb->Mask, sizeof(ccb->Mask), &length);
        if (!NT_SUCCESS(taken)) {
            HDDFSReleaseVolume(v);
            return HDDFSComplete(Irp, taken);
        }
        ccb->MaskLength = (decltype(ccb->MaskLength))length;
        ccb->HaveMask = TRUE;
    }
    if (first || (s->Flags & SL_RESTART_SCAN)) {
        ccb->NextIndex = 0;
        first = true;
    }
    auto out = (PUCHAR)Irp->UserBuffer;
    ULONG len = s->Parameters.QueryDirectory.Length, used = 0, lastEntry = 0;
    bool single = s->Flags & SL_RETURN_SINGLE_ENTRY, any = false;
    NTSTATUS status = STATUS_SUCCESS;
    for (;;) {
        HDDFS_ENTRY entry, *e = &entry;
        NTSTATUS st = HDDFSNextEntry(v, f, &ccb->NextIndex, e);
        if (st == STATUS_END_OF_FILE)
            break;
        if (!NT_SUCCESS(st)) {
            status = st;
            break;
        }
        if (ccb->MaskLength && !MatchNamePattern(ccb->Mask, ccb->MaskLength, e->FileName, e->FileNameLength)) {
            ccb->NextIndex++;
            continue;
        }
        ULONG offset = (used + 7) & ~7u, need = fixed + e->FileNameLength;
        if (offset + fixed > len) {
            if (!any)
                status = STATUS_BUFFER_TOO_SMALL_IO;
            break;
        }
        if (any && offset + need > len)
            break;
        PUCHAR p = out + offset;
        memset(p, 0, fixed);
        ULONG nameLen = e->FileNameLength, room = len - offset - fixed;
        if (cls == FileDirectoryInformation) { // FileIndex stays 0, as the stock kernel leaves it (the conformance title's io.directory.record)
            HDDFSTimestampToTime(e->CreationTime, (PLARGE_INTEGER)(p + 8));
            HDDFSTimestampToTime(e->LastAccessTime, (PLARGE_INTEGER)(p + 0x10));
            HDDFSTimestampToTime(e->LastWriteTime, (PLARGE_INTEGER)(p + 0x18));
            *(PLARGE_INTEGER)(p + 0x20) = *(PLARGE_INTEGER)(p + 0x18);
            bool isDir = e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            ULONGLONG size = isDir ? 0 : (ULONGLONG)e->FileSizeHigh << 32 | e->FileSize;
            *(ULONGLONG *)(p + 0x28) = size;
            *(ULONGLONG *)(p + 0x30) = size; // AllocationSize: the length, as everywhere
            *(PULONG)(p + 0x38) = HDDFSAttributesOut(e->FileAttributes);
            *(PULONG)(p + 0x3C) = nameLen;
        } else {
            *(PULONG)(p + 4) = ccb->NextIndex;
            *(PULONG)(p + 8) = nameLen;
        }
        if (any)
            *(PULONG)(out + lastEntry) = offset - lastEntry;
        memcpy(p + fixed, e->FileName, nameLen < room ? nameLen : room);
        lastEntry = offset;
        used = offset + fixed + (nameLen < room ? nameLen : room);
        any = true;
        ccb->NextIndex++;
        if (nameLen > room) {
            status = (NTSTATUS)0x80000005; // STATUS_BUFFER_OVERFLOW
            break;
        }
        if (single)
            break;
    }
    if (NT_SUCCESS(status) && !any)
        status = first ? (NTSTATUS)0xC000000F /*STATUS_NO_SUCH_FILE*/ : (NTSTATUS)0x80000006 /*NO_MORE_FILES*/;
    HDDFSReleaseVolume(v);
    return HDDFSComplete(Irp, status, any ? used : 0);
}

// --- Volume information

// The folder D: names when a title runs from the hard disk, held open while the title runs (null for a disc or an image). A title that asks the sector size of
// a path in it is told 2048, a DVD's, as some games require (spec/oxos_internal/25 §2).
static HDDFS_FCB *HDDFSTitleFolder;
static HANDLE HDDFSTitleFolderHandle;

// The title deleted its D: link (a dashboard such as XBMC links D: to the DVD drive instead): its folder is no disc, and reports the disk's own sector size
// again (spec/oxos_internal/25 §2).
void HDDFSForgetTitleFolder() {
    if (HDDFSTitleFolderHandle) {
        NtClose(HDDFSTitleFolderHandle);
        HDDFSTitleFolderHandle = nullptr;
    }
    HDDFSTitleFolder = nullptr;
}

void HDDFSRememberTitleFolder() {
    HDDFSForgetTitleFolder(); // the previous one (the boot self-tests call this before the title does)
    HANDLE h;
    if (!NT_SUCCESS(io::OpenFile("\\??\\D:\\", 0x0001 /*FILE_LIST_DIRECTORY*/, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_DIRECTORY_FILE,
                                 &h)))
        return;
    PFILE_OBJECT fo;
    if (NT_SUCCESS(ObReferenceObjectByHandle(h, &IoFileObjectType, (PVOID *)&fo))) {
        if (fo->DeviceObject && fo->DeviceObject->DriverObject == &HDDFSDriverObject) {
            HDDFSTitleFolder = (HDDFS_FCB *)fo->FsContext; // the open handle keeps it
        }
        ObfDereferenceObject(fo);
    }
    if (HDDFSTitleFolder)
        HDDFSTitleFolderHandle = h; // kept open on purpose, for as long as the title runs
    else
        NtClose(h);
}

static bool HDDFSInTitleFolder(PFILE_OBJECT fo) {
    for (auto f = fo ? (HDDFS_FCB *)fo->FsContext : nullptr; f && HDDFSTitleFolder; f = f->Parent) {
        if (f == HDDFSTitleFolder)
            return true;
    }
    return false;
}

static NTSTATUS NTAPI HDDFSFsdQueryVolumeInformation(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(Irp);
    auto out = (PUCHAR)Irp->UserBuffer;
    ULONG len = s->Parameters.QueryVolume.Length, info = 0;
    NTSTATUS status = STATUS_SUCCESS;
    HDDFSAcquireVolume(v);
    ULONG spc, total, free;
    HDDFSVolumeSize(v, &total, &free, &spc);
    switch (s->Parameters.QueryVolume.FsInformationClass) {
    case FileFsVolumeInformation: // {CreationTime, SerialNumber, LabelLength, SupportsObjects, Label[]}
        if (len < 18) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        memset(out, 0, 18);
        *(PULONG)(out + 8) = v->SerialNumber;
        info = 18;
        break;
    case FileFsSizeInformation: // {Total, Available, SectorsPerAllocationUnit, BytesPerSector}
    case FileFsFullSizeInformation: {
        bool full = s->Parameters.QueryVolume.FsInformationClass == FileFsFullSizeInformation;
        ULONG need = full ? 32 : 24;
        if (len < need) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        auto p = (PULONG)out;
        ULONG bps = v->SectorSize;
        if (bps < 2048 && HDDFSInTitleFolder(s->FileObject) && spc * bps % 2048 == 0) {
            spc = spc * bps / 2048;
            bps = 2048; // same cluster size, in DVD sectors
        }
        p[0] = total;
        p[1] = 0;
        p[2] = free;
        p[3] = 0;
        if (full) {
            p[4] = free;
            p[5] = 0;
            p[6] = spc;
            p[7] = bps;
        } else {
            p[4] = spc;
            p[5] = bps;
        }
        info = need;
        break;
    }
    case FileFsDeviceInformation: // {DeviceType, Characteristics}
        if (len < 8) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        ((PULONG)out)[0] = FILE_DEVICE_DISK;
        ((PULONG)out)[1] = 0;
        info = 8;
        break;
    case FileFsAttributeInformation: // {Attributes, MaxComponentNameLength, NameLength, Name[]}
        if (len < 12) {
            status = STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        ((PULONG)out)[0] = 0; // no attribute flags, as the stock kernel reports (the conformance title's io.volume.values)
        ((PULONG)out)[1] = v->IsEXFAT ? HDDFS_MAX_NAME : FATX_MAX_NAME;
        { // the name: "FATX", or "exFAT" on an exFAT volume unless [compatibility] show_exfat_as_fatx = yes (spec/oxos_internal/05 §3.1)
            const char *name = v->IsEXFAT && !ExfatShownAsFatx ? "exFAT" : "FATX";
            ULONG nameLength = strlen(name);
            ((PULONG)out)[2] = nameLength;
            info = 12;
            if (len < 12 + nameLength) {
                status = (NTSTATUS)0x80000005; // STATUS_BUFFER_OVERFLOW: the fixed part only
                break;
            }
            memcpy(out + 12, name, nameLength);
            info = 12 + nameLength;
        }
        break;
    default:
        status = STATUS_INVALID_PARAMETER;
    }
    HDDFSReleaseVolume(v);
    return HDDFSComplete(Irp, status, info);
}

// --- Flush, device and file-system control, dismount, and the driver object
static NTSTATUS NTAPI HDDFSFsdFlushOrDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    // Flushing: the cache is write-through, so only the drive cache is left: pass down. Device controls on a volume handle go to the partition.
    IoCopyCurrentIrpStackLocationToNext(Irp);
    return IofCallDriver(HDDFSVolume(DeviceObject)->MountTarget, Irp);
}

static NTSTATUS NTAPI HDDFSDismountVolume(PDEVICE_OBJECT DeviceObject);

// FSCTL_DISMOUNT_VOLUME (used by the utility-drive format: XAPI rewrites the FATX metadata through the volume handle, then dismounts so the next open mounts
// the new file system). The reference also accepts 0x9411C / 0x98120.
static NTSTATUS NTAPI HDDFSFsdFileSystemControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    if (IoGetCurrentIrpStackLocation(Irp)->Parameters.FileSystemControl.FsControlCode == FSCTL_DISMOUNT_VOLUME)
        return HDDFSComplete(Irp, HDDFSDismountVolume(DeviceObject));
    return HDDFSComplete(Irp, STATUS_INVALID_DEVICE_REQUEST);
}

// Dismount: new opens remount; the volume device goes away with its last file object.
static NTSTATUS NTAPI HDDFSDismountVolume(PDEVICE_OBJECT DeviceObject) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    HDDFSAcquireVolume(v);
    v->Dismounted = TRUE;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (v->MountTarget->MountedOrSelfDevice == DeviceObject)
        v->MountTarget->MountedOrSelfDevice = nullptr;
    KfLowerIrql(old);
    HDDFSReleaseVolume(v);
    IoDeleteDevice(DeviceObject);
    return STATUS_SUCCESS;
}

static void NTAPI HDDFSDeleteVolume(PDEVICE_OBJECT DeviceObject) {
    HDDFS_VOLUME *v = HDDFSVolume(DeviceObject);
    HDDFSForgetVolume(v);
    ObfDereferenceObject(v->MountTarget);
    ObfDereferenceObject(DeviceObject); // the creation's reference: a delete routine drops it (spec/stock/11 §2)
}

// Every request enters through HDDFSFsd: the requests in progress are counted, so a power-off can wait for the one that is half-way through a change
// (a rename, a file growing) before the disk is flushed, and a request that arrives once the power-off has begun is held for good, so the count can only
// fall (spec/oxos_internal/58 §3).
volatile LONG HDDFSCallsInProgress; // hddfs.h
static const PDRIVER_DISPATCH HDDFSDispatch[14] = {
    HDDFSFsdCreate, HDDFSFsdClose, HDDFSFsdReadWrite, HDDFSFsdReadWrite, HDDFSFsdQueryInformation, HDDFSFsdSetInformation, HDDFSFsdFlushOrDeviceControl,
    HDDFSFsdQueryVolumeInformation, HDDFSFsdDirectoryControl, HDDFSFsdFileSystemControl, HDDFSFsdFlushOrDeviceControl, IoInvalidDeviceRequest,
    IoInvalidDeviceRequest, HDDFSFsdCleanup};

static NTSTATUS NTAPI HDDFSFsd(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    while (hardware::chipset::IsPoweringOff() && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        core::SleepMilliseconds(1000);
    }
    // A dismounted volume serves nothing more to the handles still open on it (STATUS_VOLUME_DISMOUNTED, as in spec/stock/04b's read/write checks), and
    // takes no new open: it may have been formatted through its volume handle since, and the layout those handles know is then another volume's data.
    // Their cleanup and close still run, and write nothing (HDDFSFsdCleanup).
    UCHAR major = IoGetCurrentIrpStackLocation(Irp)->MajorFunction;
    if (HDDFSVolume(DeviceObject)->Dismounted && major != IRP_MJ_CLEANUP && major != IRP_MJ_CLOSE)
        return HDDFSComplete(Irp, (NTSTATUS)0xC000026E); // STATUS_VOLUME_DISMOUNTED
    InterlockedIncrement(&HDDFSCallsInProgress);
    NTSTATUS status = HDDFSDispatch[major](DeviceObject, Irp);
    InterlockedDecrement(&HDDFSCallsInProgress);
    return status;
}

DRIVER_OBJECT HDDFSDriverObject = {
    nullptr,
    HDDFSDeleteVolume,
    HDDFSDismountVolume,
    {HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd, HDDFSFsd}};


// Export 415, oxos_file_sectors (spec/oxos_internal/53 §8.2): the open File's place on the hard disk, as runs of absolute sectors of the whole disk, in file
// order: each cluster's sectors (HDDFSClusterOffset) from the volume's device's start on the disk, contiguous clusters merged. STATUS_BUFFER_TOO_SMALL (Count:
// the runs needed) when there are more than MaxRuns.
NTSTATUS GetFileSectors(HANDLE File, OXOS_SECTOR_RUN *Runs, ULONG MaxRuns, ULONG *Count) {
    PFILE_OBJECT fo;
    NTSTATUS status = ObReferenceObjectByHandle(File, &IoFileObjectType, (PVOID *)&fo);
    if (!NT_SUCCESS(status))
        return status;
    status = STATUS_INVALID_DEVICE_REQUEST;
    if (fo->DeviceObject && fo->DeviceObject->DriverObject == &HDDFSDriverObject && fo->FsContext) {
        HDDFS_VOLUME *v = HDDFSVolume(fo->DeviceObject);
        auto f = (HDDFS_FCB *)fo->FsContext;
        HDDFSAcquireVolume(v);
        if (!(f->Flags & (FCB_DIRECTORY | FCB_VOLUME | FCB_ROOT)) && v->TargetDevice && v->TargetDevice->DeviceExtension) {
            LONGLONG base = ((PIDE_DISK_EXTENSION)v->TargetDevice->DeviceExtension)->PartitionInformation.StartingOffset.QuadPart;
            ULONG perCluster = v->BytesPerCluster >> 9, n = 0, cluster = f->FirstCluster;
            ULONGLONG clusters = (HDDFSFileSize64(f) + v->BytesPerCluster - 1) >> v->ClusterShift;
            status = STATUS_SUCCESS;
            for (ULONGLONG i = 0; i < clusters && NT_SUCCESS(status); i++) {
                if (!HDDFSIsValidCluster(v, cluster)) {
                    status = (NTSTATUS)0xC0000102; // STATUS_FILE_CORRUPT_ERROR
                    break;
                }
                ULONGLONG sector = (ULONGLONG)(base + HDDFSClusterOffset(v, cluster)) >> 9;
                if (n && n <= MaxRuns && Runs[n - 1].FirstSector + Runs[n - 1].Sectors == sector) {
                    Runs[n - 1].Sectors += perCluster;
                } else {
                    if (n < MaxRuns) {
                        Runs[n].FirstSector = sector;
                        Runs[n].Sectors = perCluster;
                    }
                    n++;
                }
                if (i + 1 < clusters)
                    status = HDDFSNextCluster(v, f, cluster, &cluster);
            }
            *Count = n;
            if (NT_SUCCESS(status) && n > MaxRuns)
                status = STATUS_BUFFER_TOO_SMALL;
        }
        HDDFSReleaseVolume(v);
    }
    ObfDereferenceObject(fo);
    return status;
}

} // namespace xk::filesystems
