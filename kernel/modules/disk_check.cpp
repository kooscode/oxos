// The disk check module (spec/oxos_internal/61, 43): looks through one hard disk volume for what a power cut in the middle of a write leaves, and mends
// it when asked. OXOS's file system driver writes in an order that leaves only two things (spec/oxos_internal/07 §2.0d, spec/stock/04b): clusters marked
// used that no file owns, and a file or folder under its old and its new name after a rename or move. Anything else is damage another system made;
// the check counts it and then changes nothing, so a tool that can mend it finds the volume as it was.
//
// It works on the mounted volume through the driver's own layers (filesystems/hddfs), with the driver's lock held from start to end: no file is read or
// written meanwhile. An exFAT disk is one volume whatever folder partition names it, so its check walks from the disk's root.
#include "modules.h"
#include <filesystems/hddfs/hddfs.h>
#define OXOS_SDK_IN_KERNEL // oxos_sdk.h without oxos_kernel.h: the kernel has its own types
#include <oxos_sdk.h>
#include <io/io.h>
#include <objects/objects.h>
#include <runtime/runtime.h>

namespace xk::modules {

namespace {

using namespace xk::filesystems;

constexpr ULONG POOL_TAG = 'kChD';
// Entries found to start in a cluster another entry owns. A cut leaves one; more than these are taken for damage.
constexpr ULONG MAX_SHARED = 16;
// The root directory's entries that name the exFAT volume's own tables: their first cluster and length in bytes, in the entry.
constexpr ULONG EXFAT_TABLE_CLUSTER = 20, EXFAT_TABLE_LENGTH = 24;

// A folder on the walk's way down: the driver's description of it, and how far its entries are read.
struct FOLDER {
    FOLDER *Above;   // the folder it is in; null for the root
    ULONG NextIndex; // the entry read next
    HDDFS_FCB Fcb;   // filled as an open folder's is, but not among the open files
};

// An entry that starts in a cluster another entry owns.
struct SHARED_ENTRY {
    HDDFS_FCB Fcb;    // the entry; its Parent points at the copy below
    HDDFS_FCB Parent; // the folder it is in (the walk's own description of it is gone by the time the entry is removed)
    bool OwnerFound;  // the second walk met the entry that owns the cluster
    bool SameFile;    // ... and it has the same length and kind: one file or folder under two names
};

// One check.
struct CHECK {
    HDDFS_VOLUME *Volume;
    OXOS_DISK_CHECK_REPORT *Report;
    PUCHAR Owned;         // a bit per cluster: an entry's chain, or one of the volume's own tables, has it
    SHARED_ENTRY *Shared; // MAX_SHARED of them
    ULONG SharedCount;
    HDDFS_ENTRY Entry;    // the entry being looked at (too large for the stack)
    HDDFS_FCB File;       // its description, when it is not a folder to go down into
};

enum CLAIM {
    CLAIM_OWN,    // the whole chain is this entry's
    CLAIM_SHARED, // its first cluster is another entry's
    CLAIM_DAMAGE, // the chain is broken
};

bool IsOwned(const CHECK &Check, ULONG Cluster) {
    ULONG bit = Cluster - Check.Volume->FirstClusterNumber;
    return Check.Owned[bit >> 3] >> (bit & 7) & 1;
}

void SetOwned(CHECK &Check, ULONG Cluster) {
    ULONG bit = Cluster - Check.Volume->FirstClusterNumber;
    Check.Owned[bit >> 3] |= (UCHAR)(1 << (bit & 7));
}

// The description of the entry at Index of Parent, as HDDFSCreateFcb makes one for an open file, without putting it among the open files.
void DescribeEntry(HDDFS_FCB *File, HDDFS_FCB *Parent, const HDDFS_ENTRY *Entry, ULONG Index) {
    memset(File, 0, sizeof(*File));
    InitializeListHead(&File->ChildList);
    File->Parent = Parent;
    File->Flags = (Entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? FCB_DIRECTORY : 0;
    File->Attributes = Entry->FileAttributes;
    File->FirstCluster = Entry->FirstCluster;
    File->FileSize = Entry->FileSize;
    File->FileSizeHigh = Entry->FileSizeHigh;
    File->DirentIndex = Index;
    File->EXFATFlags = Entry->EXFATFlags;
    File->EXFATEntries = Entry->EXFATEntries;
    File->EXFATAllocClusters = Entry->EXFATAllocClusters;
    File->EXFATDirLength = Entry->EXFATDirLength;
}

// The entry's length in bytes: a file's, an exFAT folder's directory length; 0 for a FATX folder, whose chain alone says how long it is.
ULONGLONG LengthOf(const HDDFS_FCB *File) {
    return (File->Flags & FCB_DIRECTORY) ? File->EXFATDirLength : HDDFSFileSize64(File);
}

// Follows File's chain and takes its clusters. A chain may be longer than the length needs, never shorter.
CLAIM ClaimChain(CHECK &Check, HDDFS_FCB *File) {
    HDDFS_VOLUME *v = Check.Volume;
    ULONGLONG length = LengthOf(File);
    ULONG cluster = File->FirstCluster, count = 0;
    if (!cluster)
        return length || (File->Flags & FCB_DIRECTORY) ? CLAIM_DAMAGE : CLAIM_OWN; // only an empty file has no cluster
    for (;;) {
        if (!HDDFSIsValidCluster(v, cluster))
            return CLAIM_DAMAGE; // the chain leaves the volume
        if (IsOwned(Check, cluster))
            return count ? CLAIM_DAMAGE : CLAIM_SHARED; // further on: two chains run together, or this one runs in a circle
        ULONG next;
        if (!NT_SUCCESS(HDDFSNextCluster(v, File, cluster, &next)) || next == HDDFS_CLUSTER_FREE)
            return CLAIM_DAMAGE; // not readable, or a cluster of the chain is free in the FAT
        SetOwned(Check, cluster);
        count++;
        if (next >= 0xFFFFFFF8)
            break; // the chain's end
        cluster = next;
    }
    return ((length + v->BytesPerCluster - 1) >> v->ClusterShift) > count ? CLAIM_DAMAGE : CLAIM_OWN;
}

FOLDER *EnterFolder(FOLDER *Above, const HDDFS_FCB *Fcb) {
    auto folder = (FOLDER *)ExAllocatePoolWithTag(sizeof(FOLDER), POOL_TAG);
    if (folder) {
        folder->Above = Above;
        folder->NextIndex = 0;
        folder->Fcb = *Fcb;
        InitializeListHead(&folder->Fcb.ChildList);
    }
    return folder;
}

// Whether the entry at Index of Folder is one of the shared entries.
bool IsSharedEntry(const CHECK &Check, const HDDFS_FCB *Folder, ULONG Index) {
    for (ULONG i = 0; i < Check.SharedCount; i++) {
        if (Check.Shared[i].Parent.FirstCluster == Folder->FirstCluster && Check.Shared[i].Fcb.DirentIndex == Index)
            return true;
    }
    return false;
}

// The first walk's work on an entry: its chain is taken. True for a folder to go down into.
bool TakeEntry(CHECK &Check, HDDFS_FCB *Folder) {
    Check.Report->Entries++;
    CLAIM claim = ClaimChain(Check, &Check.File);
    if (claim == CLAIM_SHARED && Check.SharedCount < MAX_SHARED) {
        SHARED_ENTRY &shared = Check.Shared[Check.SharedCount++];
        shared.Fcb = Check.File;
        shared.Parent = *Folder;
        InitializeListHead(&shared.Parent.ChildList);
        shared.Fcb.Parent = &shared.Parent;
        shared.OwnerFound = shared.SameFile = false;
    } else if (claim != CLAIM_OWN) {
        Check.Report->Damage++;
    }
    return claim == CLAIM_OWN && (Check.File.Flags & FCB_DIRECTORY);
}

// The second walk's work on an entry: it is the owner of every shared entry's cluster that starts where it starts. True for a folder to go down into.
bool FindOwner(CHECK &Check, HDDFS_FCB *Folder) {
    if (IsSharedEntry(Check, Folder, Check.File.DirentIndex))
        return false;
    for (ULONG i = 0; i < Check.SharedCount; i++) {
        SHARED_ENTRY &shared = Check.Shared[i];
        if (!shared.OwnerFound && shared.Fcb.FirstCluster == Check.File.FirstCluster) {
            shared.OwnerFound = true;
            shared.SameFile = LengthOf(&shared.Fcb) == LengthOf(&Check.File) && !((shared.Fcb.Flags ^ Check.File.Flags) & FCB_DIRECTORY);
        }
    }
    return (Check.File.Flags & FCB_DIRECTORY) != 0;
}

// Every entry under Root, a folder's entries before the entries after it, each handed to Visit, which says whether to go down into it. No folder is
// entered twice: the first walk enters only folders whose chain it took whole, the second none that shares its clusters.
NTSTATUS Walk(CHECK &Check, const HDDFS_FCB *Root, bool (*Visit)(CHECK &Check, HDDFS_FCB *Folder)) {
    HDDFS_VOLUME *v = Check.Volume;
    FOLDER *folder = EnterFolder(nullptr, Root);
    NTSTATUS status = folder ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    while (folder) {
        if (NT_SUCCESS(status))
            status = v->Format->NextEntry(v, &folder->Fcb, &folder->NextIndex, &Check.Entry);
        if (!NT_SUCCESS(status)) { // the folder's end, or the walk's
            FOLDER *above = folder->Above;
            ExFreePool(folder);
            folder = above;
            if (status == STATUS_END_OF_FILE)
                status = STATUS_SUCCESS;
            continue;
        }
        DescribeEntry(&Check.File, &folder->Fcb, &Check.Entry, folder->NextIndex++);
        if (Visit(Check, &folder->Fcb)) {
            FOLDER *below = EnterFolder(folder, &Check.File);
            if (below)
                folder = below;
            else
                status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    return status;
}

// An exFAT volume's own tables, the allocation bitmap and the up-case table, which its root directory names: their clusters are theirs.
NTSTATUS ClaimEXFATTables(CHECK &Check, HDDFS_FCB *Root) {
    for (ULONG slot = 0;; slot++) {
        PUCHAR entry;
        LONGLONG block;
        NTSTATUS status = EXFATMapSlot(Check.Volume, Root, slot, &entry, &block);
        if (!NT_SUCCESS(status) || entry[0] == EXFAT_ENTRY_END)
            return status;
        if (entry[0] != EXFAT_ENTRY_BITMAP && entry[0] != EXFAT_ENTRY_UPCASE)
            continue;
        HDDFS_FCB table = {};
        table.FirstCluster = *(const ULONG *)(entry + EXFAT_TABLE_CLUSTER);
        table.FileSize = *(const ULONG *)(entry + EXFAT_TABLE_LENGTH);
        if (ClaimChain(Check, &table) != CLAIM_OWN)
            Check.Report->Damage++;
    }
}

// The clusters the volume marks used against the ones the walk found owned; with Mend, the difference put right. FATX: its FAT says which are used (a
// cluster marked bad is neither); exFAT: its allocation bitmap.
NTSTATUS CompareClusters(CHECK &Check, bool Mend, bool *Changed) {
    HDDFS_VOLUME *v = Check.Volume;
    NTSTATUS status = STATUS_SUCCESS;
    HDDFSBeginBatch();
    for (ULONG i = 0; i < v->NumberOfClusters && NT_SUCCESS(status); i++) {
        ULONG cluster = v->FirstClusterNumber + i, entry = HDDFS_CLUSTER_LAST;
        bool used;
        if (v->IsEXFAT)
            used = !EXFATClusterFree(v, cluster, &status);
        else
            status = HDDFSGetFatEntry(v, cluster, &entry);
        if (!NT_SUCCESS(status) || entry == HDDFS_CLUSTER_BAD)
            continue;
        if (!v->IsEXFAT)
            used = entry != HDDFS_CLUSTER_FREE;
        bool owned = IsOwned(Check, cluster);
        if (used == owned)
            continue;
        if (used)
            Check.Report->LostClusters++;
        else
            Check.Report->UnmarkedClusters++;
        if (!Mend)
            continue;
        status = v->IsEXFAT ? EXFATMarkCluster(v, cluster, owned) : HDDFSSetFatEntry(v, cluster, owned ? HDDFS_CLUSTER_LAST : HDDFS_CLUSTER_FREE);
        v->Alloc->FreeClusters += owned ? -1 : 1;
        *Changed = true;
    }
    return HDDFSEndBatch(status);
}

// The check of Volume, whose lock the caller holds.
NTSTATUS CheckVolume(CHECK &Check, bool Repair) {
    HDDFS_VOLUME *v = Check.Volume;
    HDDFS_FCB *root = v->IsEXFAT ? &v->EXFATDisk->Root : &v->RootFcb;
    if (ClaimChain(Check, root) != CLAIM_OWN)
        Check.Report->Damage++;
    NTSTATUS status = v->IsEXFAT ? ClaimEXFATTables(Check, root) : STATUS_SUCCESS;
    if (NT_SUCCESS(status) && !Check.Report->Damage)
        status = Walk(Check, root, TakeEntry);
    // Which of the shared entries are second names: the other entries are looked through again for the owners.
    if (NT_SUCCESS(status) && !Check.Report->Damage && Check.SharedCount)
        status = Walk(Check, root, FindOwner);
    for (ULONG i = 0; i < Check.SharedCount; i++) {
        if (Check.Shared[i].SameFile)
            Check.Report->SecondNames++;
        else
            Check.Report->Damage++;
    }
    if (!NT_SUCCESS(status))
        return status;
    bool mend = Repair && !Check.Report->Damage, changed = false;
    for (ULONG i = 0; mend && i < Check.SharedCount && NT_SUCCESS(status); i++) {
        status = v->Format->RemoveDirent(v, &Check.Shared[i].Fcb);
        changed = true;
    }
    if (NT_SUCCESS(status))
        status = CompareClusters(Check, mend, &changed);
    Check.Report->Repaired = changed;
    return status;
}

} // namespace

NTSTATUS CheckDisk(PCSZ Volume, ULONG Options, OXOS_DISK_CHECK_REPORT *Report) {
    if (!Report || Report->Size < sizeof(*Report) || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_PARAMETER;
    memset(&Report->Entries, 0, sizeof(*Report) - sizeof(Report->Size));
    // The volume's root folder, opened as a title opens it: that mounts the volume and keeps it mounted.
    char path[80];
    snprintf(path, sizeof(path), "%s\\", Volume);
    HANDLE folder;
    NTSTATUS status = io::OpenFile(path, FILE_READ_DATA | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, &folder);
    if (!NT_SUCCESS(status))
        return status;
    PFILE_OBJECT file;
    status = ObReferenceObjectByHandle(folder, &IoFileObjectType, (PVOID *)&file);
    if (NT_SUCCESS(status)) {
        CHECK *check = nullptr;
        PUCHAR owned = nullptr;
        if (file->DeviceObject->DriverObject != &HDDFSDriverObject) {
            status = STATUS_INVALID_DEVICE_REQUEST; // not a hard disk volume
        } else {
            HDDFS_VOLUME *v = HDDFSVolume(file->DeviceObject);
            ULONG bytes = (v->NumberOfClusters + 7) / 8;
            check = (CHECK *)ExAllocatePoolWithTag(sizeof(CHECK) + MAX_SHARED * sizeof(SHARED_ENTRY), POOL_TAG);
            owned = (PUCHAR)ExAllocatePoolWithTag(bytes, POOL_TAG);
            if (!check || !owned) {
                status = STATUS_INSUFFICIENT_RESOURCES;
            } else {
                memset(owned, 0, bytes);
                memset(check, 0, sizeof(*check));
                check->Volume = v;
                check->Report = Report;
                check->Owned = owned;
                check->Shared = (SHARED_ENTRY *)(check + 1);
                HDDFSAcquireVolume(v);
                if (!(Options & OXOS_DISK_CHECK_STATE_ONLY))
                    status = CheckVolume(*check, (Options & OXOS_DISK_CHECK_REPAIR) != 0);
                HDDFSReleaseVolume(v);
                // An exFAT volume mended, or found whole: its dirty flag is this console's from now on, and is cleared now (spec/oxos_internal/07 §2.0g).
                if (NT_SUCCESS(status) && v->IsEXFAT && (Options & (OXOS_DISK_CHECK_REPAIR | OXOS_DISK_CHECK_STATE_ONLY)) == OXOS_DISK_CHECK_REPAIR &&
                    !Report->Damage) {
                    EXFATDirtyIsOurs = TRUE;
                    MarkEXFATVolumeClean();
                }
                Report->WholeDisk = v->IsEXFAT;
                Report->NotClosed = v->IsEXFAT && !EXFATDirtyIsOurs && (v->EXFATDisk->BootSector[106] & EXFAT_VOLUME_DIRTY);
            }
        }
        if (check)
            ExFreePool(check);
        if (owned)
            ExFreePool(owned);
        ObfDereferenceObject(file);
    }
    NtClose(folder);
    return status;
}

} // namespace xk::modules
