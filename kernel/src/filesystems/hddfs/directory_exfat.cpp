// exFAT directories: entry sets (a file entry, a stream entry and name entries, 32 bytes each, with a checksum) (spec/oxos_internal/07_exfat_driver.md), and
// the walks over a folder's tree that count or empty it. An exFAT volume reaches its directory operations through EXFATFormat (at the end).
#include <filesystems/hddfs/hddfs.h>
#include <diagnostics/diagnostics.h>

namespace xk::filesystems {

constexpr NTSTATUS STATUS_FILE_CORRUPT_ERROR_ = (NTSTATUS)0xC0000102;

// FATX timestamps count years from 2000, exFAT's from 1980; the other fields are the same.
static ULONG EXFATToFATXTime(ULONG t) {
    return (t >> 25) < 20 ? (1u << 5 | 1) << 16 : t - (20u << 25);
}

static ULONG EXFATFromFATXTime(ULONG t) {
    return (t >> 25) > 107 ? t | 0xFE000000 : t + (20u << 25);
}

static USHORT EXFATSetChecksum(const UCHAR *p, ULONG n) {
    USHORT sum = 0;
    for (ULONG i = 0; i < n; i++) {
        if (i != 2 && i != 3)
            sum = (USHORT)(((sum >> 1) | (sum << 15)) + p[i]);
    }
    return sum;
}

// --- Slots (32-byte directory entries)

// A directory is 256 MB at most (the exFAT specification's limit): a slot past that is past its end. This ends every walk over a damaged directory: a
// root whose chain loops and holds no end mark (the mount's scan never returned), or a length of up to 4 GB walked slot by slot under the lock.
constexpr ULONGLONG EXFAT_MAX_DIRECTORY_BYTES = 256ull << 20;

NTSTATUS EXFATMapSlot(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Slot, PUCHAR *Entry, LONGLONG *Block) {
    ULONGLONG byte = (ULONGLONG)Slot * 32;
    if (byte >= EXFAT_MAX_DIRECTORY_BYTES)
        return STATUS_END_OF_FILE;
    ULONG cluster;
    NTSTATUS status = HDDFSClusterAtIndex(v, dir, (ULONG)(byte >> v->ClusterShift), &cluster);
    if (!NT_SUCCESS(status))
        return status; // STATUS_END_OF_FILE past the directory's clusters
    ULONG within = (ULONG)byte & (v->BytesPerCluster - 1);
    LONGLONG block = HDDFSClusterOffset(v, cluster) + (within & ~(HDDFS_BLOCK_SIZE - 1));
    PUCHAR data;
    status = HDDFSMapBlock(v, block, &data);
    if (!NT_SUCCESS(status))
        return status;
    *Entry = data + (within & (HDDFS_BLOCK_SIZE - 1));
    *Block = block;
    return STATUS_SUCCESS;
}

static NTSTATUS EXFATWriteSlot(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Slot, const UCHAR *Data) {
    PUCHAR e, base;
    LONGLONG block;
    NTSTATUS status = EXFATMapSlot(v, dir, Slot, &e, &block);
    if (NT_SUCCESS(status))
        status = HDDFSMapBlock(v, block, &base);
    if (!NT_SUCCESS(status))
        return status;
    memcpy(e, Data, 32);
    return HDDFSWriteBlockRange(v, block, (ULONG)(e - base), 32);
}

static NTSTATUS EXFATWriteSet(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Slot, EXFAT_SET *Set);

// The entry set whose file entry is at Slot, copied out.
static NTSTATUS EXFATReadSet(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Slot, EXFAT_SET *Set) {
    PUCHAR e;
    LONGLONG block;
    NTSTATUS status = EXFATMapSlot(v, dir, Slot, &e, &block);
    if (!NT_SUCCESS(status))
        return status;
    Set->Count = 1u + e[1];
    if (e[0] != EXFAT_ENTRY_FILE || Set->Count < 3 || Set->Count > EXFAT_MAX_SET)
        return STATUS_FILE_CORRUPT_ERROR_;
    for (ULONG i = 0; i < Set->Count; i++) {
        status = EXFATMapSlot(v, dir, Slot + i, &e, &block);
        if (!NT_SUCCESS(status))
            return status == STATUS_END_OF_FILE ? STATUS_FILE_CORRUPT_ERROR_ : status;
        memcpy(Set->e[i], e, 32);
    }
    if (Set->e[1][0] != EXFAT_ENTRY_STREAM)
        return STATUS_FILE_CORRUPT_ERROR_;
    // A set whose checksum was not written with its last change (a console that hung between its slots' writes, before a set was written at once,
    // 2026-12-07 on a 1.6: the file entry's new checksum on the disk, the stream entry's new length not) is read as it is when its name entries are whole:
    // otherwise the file can be neither listed, opened nor deleted, yet keeps its folder from being deleted. The set is then written with the checksum of
    // what it holds (a failure of that write changes nothing here): a PC's check deletes a set whose checksum fails, and with it a file the console shows.
    if (EXFATSetChecksum(Set->e[0], Set->Count * 32) != *(USHORT *)(Set->e[0] + 2)) {
        for (ULONG i = 2; i < Set->Count; i++) {
            if (Set->e[i][0] != EXFAT_ENTRY_NAME)
                return STATUS_FILE_CORRUPT_ERROR_;
        }
        EXFATWriteSet(v, dir, Slot, Set);
    }
    return STATUS_SUCCESS;
}

// The set's slots written together (a batch: each block it touches goes to the disk once, whole), so a console that stops between them does not leave a file
// entry whose checksum is for slots that never reached the disk.
static NTSTATUS EXFATWriteSlots(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Slot, EXFAT_SET *Set) {
    NTSTATUS status = STATUS_SUCCESS;
    HDDFSBeginBatch();
    for (ULONG i = 0; i < Set->Count && NT_SUCCESS(status); i++)
        status = EXFATWriteSlot(v, dir, Slot + i, Set->e[i]);
    return HDDFSEndBatch(status);
}

static NTSTATUS EXFATWriteSet(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Slot, EXFAT_SET *Set) {
    *(USHORT *)(Set->e[0] + 2) = EXFATSetChecksum(Set->e[0], Set->Count * 32);
    return EXFATWriteSlots(v, dir, Slot, Set);
}

// The clusters a set's stream entry names: the first one, how many its length needs, and whether they are a run without a FAT chain. A length of 0 owns
// nothing, whatever first cluster the set names. False for clusters that cannot be this volume's: a first cluster outside the cluster heap, more clusters
// than the heap has, or a run that leaves the heap. Such a set is damage: it is never read, grown or freed through, because its "clusters" are other
// files' data, the allocation bitmap's neighbours or the FAT's.
static bool EXFATSetAllocation(HDDFS_VOLUME *v, const UCHAR *Stream, ULONG *First, ULONG *Clusters, UCHAR *Flags) {
    ULONG first = *(const ULONG *)(Stream + 20);
    ULONGLONG clusters = (*(const ULONGLONG *)(Stream + 24) + v->BytesPerCluster - 1) >> v->ClusterShift;
    *First = 0;
    *Clusters = 0;
    *Flags = 0;
    if (!first || !clusters)
        return true;
    bool run = Stream[1] & 2;
    if (!HDDFSIsValidCluster(v, first) || clusters > v->NumberOfClusters || (run && first - v->FirstClusterNumber + clusters > v->NumberOfClusters))
        return false;
    *First = first;
    *Clusters = (ULONG)clusters;
    *Flags = run ? EXFAT_NOFATCHAIN : 0;
    return true;
}

// A set as the kernel shows it: an exFAT-valid name (HDDFSIsValidName) whose characters are all Latin-1, since the kernel's names are 8-bit. Files of 4 GB or
// more (disc images) keep their size's high dword in FileSizeHigh; directories must stay below 4 GB. Other sets stay on the disk untouched and are invisible,
// as are sets whose clusters cannot be the volume's (EXFATSetAllocation).
static bool EXFATEntryFromSet(HDDFS_VOLUME *v, const EXFAT_SET *s, HDDFS_ENTRY *Out) {
    const UCHAR *f = s->e[0], *st = s->e[1];
    ULONG nameLength = st[3];
    if (nameLength < 1 || 2 + (nameLength + 14) / 15 > s->Count)
        return false;
    USHORT attributes = *(const USHORT *)(f + 4);
    ULONGLONG length = *(const ULONGLONG *)(st + 24);
    if (length > 0xFFFFFFFFull && (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    memset(Out, 0, sizeof(*Out));
    for (ULONG i = 0; i < nameLength; i++) {
        const UCHAR *n = s->e[2 + i / 15];
        if (n[0] != EXFAT_ENTRY_NAME)
            return false;
        USHORT c = *(const USHORT *)(n + 2 + 2 * (i % 15));
        if (c > 0xFF)
            return false;
        Out->FileName[i] = (CHAR)c;
    }
    OBJECT_STRING name = {(USHORT)nameLength, (USHORT)nameLength, Out->FileName};
    if (!HDDFSIsValidName(v, &name))
        return false;
    bool isDir = attributes & FILE_ATTRIBUTE_DIRECTORY;
    Out->FileNameLength = (UCHAR)nameLength;
    Out->FileAttributes = (UCHAR)(attributes & 0x37);
    if (!EXFATSetAllocation(v, st, &Out->FirstCluster, &Out->EXFATAllocClusters, &Out->EXFATFlags))
        return false;
    Out->FileSize = isDir ? 0 : (ULONG)length;
    Out->FileSizeHigh = isDir ? 0 : (ULONG)(length >> 32);
    ULONGLONG written = *(const ULONGLONG *)(st + 8); // ValidDataLength
    Out->EXFATUnwritten = isDir || written > length ? 0 : length - written;
    Out->CreationTime = EXFATToFATXTime(*(const ULONG *)(f + 8));
    Out->LastWriteTime = EXFATToFATXTime(*(const ULONG *)(f + 12));
    Out->LastAccessTime = EXFATToFATXTime(*(const ULONG *)(f + 16));
    Out->EXFATEntries = (UCHAR)s->Count;
    Out->EXFATDirLength = isDir && Out->FirstCluster ? (ULONG)length : 0;
    return true;
}

// A complete entry set for a name (file, stream, name entries); the checksum is filled in when it is written.
static void EXFATBuildSet(EXFAT_SET *Set, const CHAR *Name, ULONG NameLength, UCHAR Attributes, ULONG Created, ULONG Written, ULONG Accessed, ULONG First,
                          ULONGLONG Length, ULONGLONG unwritten, bool NoFatChain) {
    ULONG names = (NameLength + 14) / 15;
    Set->Count = 2 + names;
    memset(Set->e, 0, Set->Count * 32);
    UCHAR *f = Set->e[0], *st = Set->e[1];
    f[0] = EXFAT_ENTRY_FILE;
    f[1] = (UCHAR)(Set->Count - 1);
    *(USHORT *)(f + 4) = Attributes;
    *(ULONG *)(f + 8) = EXFATFromFATXTime(Created);
    *(ULONG *)(f + 12) = EXFATFromFATXTime(Written);
    *(ULONG *)(f + 16) = EXFATFromFATXTime(Accessed);
    f[22] = f[23] = f[24] = 0x80; // the three stamps are UTC (offset valid, 0): the kernel's clock has no time zone, and a PC shows them in its own
    st[0] = EXFAT_ENTRY_STREAM;
    st[1] = 1 | (NoFatChain && First ? 2 : 0); // allocation possible, NoFatChain
    st[3] = (UCHAR)NameLength;
    USHORT hash = 0;
    for (ULONG i = 0; i < NameLength; i++) {
        USHORT c = EXFATDisk->Upcase[(UCHAR)Name[i]];
        hash = (USHORT)(((hash >> 1) | (hash << 15)) + (c & 0xFF));
        hash = (USHORT)(((hash >> 1) | (hash << 15)) + (c >> 8));
        UCHAR *n = Set->e[2 + i / 15];
        n[0] = EXFAT_ENTRY_NAME;
        *(USHORT *)(n + 2 + 2 * (i % 15)) = (UCHAR)Name[i];
    }
    for (ULONG k = 0; k < names; k++)
        Set->e[2 + k][0] = EXFAT_ENTRY_NAME;
    *(USHORT *)(st + 4) = hash;
    *(ULONGLONG *)(st + 8) = Length - unwritten; // ValidDataLength
    *(ULONG *)(st + 20) = First;
    *(ULONGLONG *)(st + 24) = Length; // DataLength
}

NTSTATUS EXFATInitDirectory(HDDFS_VOLUME *v, ULONG *First) {
    NTSTATUS status = HDDFSAllocateClusters(v, 0, 1, First);
    if (NT_SUCCESS(status)) {
        status = EXFATZeroCluster(v, *First);
        if (!NT_SUCCESS(status)) {
            HDDFSFreeChain(v, *First, 1);
            *First = 0;
        }
    }
    return status;
}

// The directory's entry set holds its length: write it after the directory grew.
static NTSTATUS EXFATGrowDirectory(HDDFS_VOLUME *v, HDDFS_FCB *dir) {
    ULONG cluster = 0;
    NTSTATUS status = STATUS_SUCCESS;
    if (((ULONGLONG)dir->EXFATAllocClusters + 1) << v->ClusterShift > EXFAT_MAX_DIRECTORY_BYTES)
        return (NTSTATUS)0xC000007F; // STATUS_DISK_FULL: a directory does not grow past its 256 MB
    if (dir->EXFATFlags & EXFAT_NOFATCHAIN) { // grow in place when the next cluster is free
        ULONG next = dir->FirstCluster + dir->EXFATAllocClusters;
        if (HDDFSIsValidCluster(v, next) && EXFATClusterFree(v, next, &status)) {
            status = EXFATMarkCluster(v, next, true);
            if (!NT_SUCCESS(status))
                return status;
            v->Alloc->FreeClusters--;
            v->UsedClusters++;
            cluster = next;
            dir->EXFATAllocClusters++;
        } else if (NT_SUCCESS(status)) {
            status = EXFATMakeChain(v, dir);
        }
        if (!NT_SUCCESS(status))
            return status;
    }
    if (!cluster) {
        ULONG count, last;
        status = HDDFSFileChain(v, dir, &count, &last);
        if (NT_SUCCESS(status))
            status = HDDFSAllocateClusters(v, last, 1, &cluster);
        if (!NT_SUCCESS(status))
            return status;
        if (!dir->FirstCluster) // a folder that had no cluster yet (a length of 0, as a PC may make one)
            dir->FirstCluster = cluster;
        dir->EXFATAllocClusters = count + 1;
    }
    status = EXFATZeroCluster(v, cluster);
    if (!NT_SUCCESS(status))
        return status;
    dir->EXFATDirLength += v->BytesPerCluster;
    dir->HintCluster = 0;
    return dir == &v->EXFATDisk->Root ? STATUS_SUCCESS : EXFATFlushFcb(v, dir);
}

// Need consecutive free slots (unused or deleted), growing the directory when its end has too few.
static NTSTATUS EXFATFindFree(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Need, ULONG *Slot) {
    ULONG run = 0, start = 0;
    for (ULONG slot = 0;; slot++) {
        PUCHAR e;
        LONGLONG block;
        NTSTATUS status = EXFATMapSlot(v, dir, slot, &e, &block);
        if (status == STATUS_END_OF_FILE) {
            status = EXFATGrowDirectory(v, dir);
            if (NT_SUCCESS(status))
                status = EXFATMapSlot(v, dir, slot, &e, &block);
        }
        if (!NT_SUCCESS(status))
            return status;
        if (e[0] & 0x80) {
            run = 0;
            continue;
        }
        if (!run)
            start = slot;
        if (++run == Need) {
            *Slot = start;
            return STATUS_SUCCESS;
        }
    }
}

// --- Directory layer

NTSTATUS EXFATNextEntry(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG *Index, HDDFS_ENTRY *Entry) {
    for (ULONG slot = *Index;; slot++) {
        PUCHAR e;
        LONGLONG block;
        NTSTATUS status = EXFATMapSlot(v, dir, slot, &e, &block);
        if (!NT_SUCCESS(status))
            return status;
        if (e[0] == EXFAT_ENTRY_END)
            return STATUS_END_OF_FILE;
        if (e[0] != EXFAT_ENTRY_FILE)
            continue; // secondary, deleted or volume entries
        EXFAT_SET set;
        status = EXFATReadSet(v, dir, slot, &set);
        if (NT_SUCCESS(status) && EXFATEntryFromSet(v, &set, Entry)) {
            *Index = slot;
            return STATUS_SUCCESS;
        }
        if (!NT_SUCCESS(status) && status != STATUS_FILE_CORRUPT_ERROR_)
            return status;
    }
}

// A set whose stream entry gives another name length cannot match: it is skipped without being read whole, its checksum checked or its name converted,
// which keeps a lookup in a folder of a thousand files (the trainers) from costing a thousand full reads (each new file looks its name up several times).
NTSTATUS EXFATLookup(HDDFS_VOLUME *v, HDDFS_FCB *dir, const OBJECT_STRING *Name, HDDFS_ENTRY *Found, ULONG *Index) {
    for (ULONG i = 0;; i++) {
        PUCHAR e;
        LONGLONG block;
        NTSTATUS status = EXFATMapSlot(v, dir, i, &e, &block);
        if (!NT_SUCCESS(status))
            return status == STATUS_END_OF_FILE ? STATUS_OBJECT_NAME_NOT_FOUND : status;
        if (e[0] == EXFAT_ENTRY_END)
            return STATUS_OBJECT_NAME_NOT_FOUND;
        if (e[0] != EXFAT_ENTRY_FILE)
            continue;
        if (NT_SUCCESS(EXFATMapSlot(v, dir, i + 1, &e, &block)) && e[0] == EXFAT_ENTRY_STREAM && e[3] != Name->Length)
            continue;
        status = EXFATNextEntry(v, dir, &i, Found);
        if (status == STATUS_END_OF_FILE)
            return STATUS_OBJECT_NAME_NOT_FOUND;
        if (!NT_SUCCESS(status))
            return status;
        if (HDDFSNameEqual(Found->FileName, Found->FileNameLength, Name->Buffer, Name->Length)) {
            *Index = i;
            return STATUS_SUCCESS;
        }
    }
}

NTSTATUS EXFATReadEntry(HDDFS_VOLUME *v, HDDFS_FCB *dir, ULONG Index, HDDFS_ENTRY *Entry) {
    EXFAT_SET set;
    NTSTATUS status = EXFATReadSet(v, dir, Index, &set);
    if (NT_SUCCESS(status) && !EXFATEntryFromSet(v, &set, Entry))
        status = STATUS_FILE_CORRUPT_ERROR_;
    return status;
}

NTSTATUS EXFATCreateDirent(HDDFS_VOLUME *v, HDDFS_FCB *dir, const OBJECT_STRING *Name, UCHAR Attributes, ULONG FirstCluster, ULONG *Index) {
    EXFAT_SET set;
    ULONG now = HDDFSCurrentTimestamp();
    ULONGLONG length = (Attributes & FILE_ATTRIBUTE_DIRECTORY) && FirstCluster ? v->BytesPerCluster : 0;
    EXFATBuildSet(&set, Name->Buffer, Name->Length, Attributes, now, now, now, FirstCluster, length, 0, false);
    NTSTATUS status = EXFATFindFree(v, dir, set.Count, Index);
    return NT_SUCCESS(status) ? EXFATWriteSet(v, dir, *Index, &set) : status;
}

// The directory whose entry set describes f (a folder partition's root is an entry of the volume's root).
static HDDFS_FCB *EXFATParentOf(HDDFS_VOLUME *v, HDDFS_FCB *f) {
    return (f->Flags & FCB_ROOT) ? &v->EXFATDisk->Root : f->Parent;
}

NTSTATUS EXFATRemoveDirent(HDDFS_VOLUME *v, HDDFS_FCB *f) {
    HDDFS_FCB *parent = EXFATParentOf(v, f);
    EXFAT_SET set;
    NTSTATUS status = EXFATReadSet(v, parent, f->DirentIndex, &set);
    if (!NT_SUCCESS(status))
        return status;
    for (ULONG i = 0; i < set.Count; i++)
        set.e[i][0] &= 0x7F; // not in use
    return EXFATWriteSlots(v, parent, f->DirentIndex, &set);
}

NTSTATUS EXFATFlushFcb(HDDFS_VOLUME *v, HDDFS_FCB *f) {
    if ((f->Flags & FCB_VOLUME) || f == &v->EXFATDisk->Root)
        return STATUS_SUCCESS;
    HDDFS_FCB *parent = EXFATParentOf(v, f);
    bool isDir = f->Flags & FCB_DIRECTORY;
    EXFAT_SET set;
    EXFATBuildSet(&set, f->Name, f->NameLength, f->Attributes, f->CreationTime, f->LastWriteTime, f->LastAccessTime, f->FirstCluster,
                  isDir ? f->EXFATDirLength : HDDFSFileSize64(f), f->EXFATUnwritten, f->EXFATFlags & EXFAT_NOFATCHAIN);
    NTSTATUS status;
    if (set.Count != f->EXFATEntries) {
        // The name needs another number of entries: the set moves. The new set is written before the old one is cleared, so a power cut in between leaves
        // the file under both names and never under none; and a folder with no room for the new set keeps the old one.
        ULONG index;
        status = EXFATFindFree(v, parent, set.Count, &index);
        if (NT_SUCCESS(status))
            status = EXFATWriteSet(v, parent, index, &set);
        if (NT_SUCCESS(status)) {
            status = EXFATRemoveDirent(v, f);
            f->DirentIndex = index;
        }
    } else {
        status = EXFATWriteSet(v, parent, f->DirentIndex, &set);
    }
    if (NT_SUCCESS(status)) {
        f->EXFATEntries = (UCHAR)set.Count;
        f->Flags &= ~FCB_DIRENT_DIRTY;
    }
    return status;
}

NTSTATUS EXFATIsDirectoryEmpty(HDDFS_VOLUME *v, HDDFS_FCB *dir) {
    for (ULONG slot = 0;; slot++) {
        PUCHAR e;
        LONGLONG block;
        NTSTATUS status = EXFATMapSlot(v, dir, slot, &e, &block);
        if (status == STATUS_END_OF_FILE || (NT_SUCCESS(status) && e[0] == EXFAT_ENTRY_END))
            return STATUS_SUCCESS;
        if (!NT_SUCCESS(status))
            return status;
        EXFAT_SET set;
        if (e[0] == EXFAT_ENTRY_FILE && EXFATReadSet(v, dir, slot, &set) != STATUS_FILE_CORRUPT_ERROR_) // any file a listing shows, also one titles cannot see
            return (NTSTATUS)0xC0000101; // STATUS_DIRECTORY_NOT_EMPTY
    }
}

// Delete a file's entry set and free its clusters; the FCB no longer has any.
NTSTATUS EXFATDeleteDirent(HDDFS_VOLUME *v, HDDFS_FCB *f) {
    NTSTATUS status = EXFATRemoveDirent(v, f);
    if (NT_SUCCESS(status))
        status = EXFATFreeFile(v, f);
    f->FirstCluster = 0;
    f->FileSize = f->FileSizeHigh = 0;
    f->HintCluster = 0;
    f->EXFATFlags = 0;
    f->EXFATAllocClusters = 0;
    return status;
}

// --- Folder trees: usage of the cache folders, and emptying one when a title formats it

bool EXFATIsCacheFolder(HDDFS_VOLUME *v) {
    return v->PartitionNumber >= 3 && v->PartitionNumber <= 5;
}

bool EXFATMayAllocate(HDDFS_VOLUME *v, ULONG Count) {
    return !EXFATIsCacheFolder(v) || ((ULONGLONG)v->UsedClusters + Count) << v->ClusterShift <= 0x2EE00000;
}

// What the walk's temporary FCBs have of an FCB: everything before the name, which HDDFS_FCB keeps last and nothing reads of a file or folder that is only
// walked. The name is most of an FCB's size.
constexpr ULONG EXFAT_WALK_FCB_BYTES = __builtin_offsetof(HDDFS_FCB, Name);

// A directory's or file's allocation as a temporary FCB (from its entry set); f has room for EXFAT_WALK_FCB_BYTES.
static void EXFATFcbFromSet(HDDFS_VOLUME *v, const EXFAT_SET *s, HDDFS_FCB *f) {
    memset(f, 0, EXFAT_WALK_FCB_BYTES);
    InitializeListHead(&f->ChildList);
    f->Flags = (*(const USHORT *)(s->e[0] + 4) & FILE_ATTRIBUTE_DIRECTORY) ? FCB_DIRECTORY : 0;
    // A set whose clusters cannot be the volume's owns nothing here: nothing of it is walked or freed.
    if (!EXFATSetAllocation(v, s->e[1], &f->FirstCluster, &f->EXFATAllocClusters, &f->EXFATFlags)) {
        f->FirstCluster = 0;
        f->EXFATAllocClusters = 0;
        f->EXFATFlags = 0;
    }
}

static NTSTATUS EXFATAllocationOf(HDDFS_VOLUME *v, HDDFS_FCB *f, ULONG *Clusters) {
    *Clusters = 0;
    if (!f->FirstCluster)
        return STATUS_SUCCESS;
    *Clusters = f->EXFATAllocClusters; // the length decides, also for a FAT chain (spec 07)
    return STATUS_SUCCESS;
}

// Count (Delete = false) or delete (true) everything below dir; Used counts the clusters seen. Set is the one entry set's room of the whole walk.
// A level's frame holds its sub-folder's FCB without the name and no entry set: under 200 bytes of stack a level, where each took about a kilobyte. The
// first open of a cache folder runs this in the title's thread, whose stack may be 12 KB, and a tree eight folders deep ran off it.
static NTSTATUS EXFATWalkLevel(HDDFS_VOLUME *v, HDDFS_FCB *dir, bool Delete, ULONG Depth, ULONG *Used, EXFAT_SET *Set) {
    if (Depth > 32)
        return STATUS_FILE_CORRUPT_ERROR_;
    for (ULONG slot = 0;; slot++) {
        PUCHAR e;
        LONGLONG block;
        NTSTATUS status = EXFATMapSlot(v, dir, slot, &e, &block);
        if (status == STATUS_END_OF_FILE || (NT_SUCCESS(status) && e[0] == EXFAT_ENTRY_END))
            return STATUS_SUCCESS;
        if (!NT_SUCCESS(status))
            return status;
        if (e[0] != EXFAT_ENTRY_FILE)
            continue;
        status = EXFATReadSet(v, dir, slot, Set);
        if (status == STATUS_FILE_CORRUPT_ERROR_)
            continue;
        if (!NT_SUCCESS(status))
            return status;
        alignas(HDDFS_FCB) UCHAR childBytes[EXFAT_WALK_FCB_BYTES];
        auto child = (HDDFS_FCB *)childBytes;
        EXFATFcbFromSet(v, Set, child);
        if (child->Flags & FCB_DIRECTORY) {
            status = EXFATWalkLevel(v, child, Delete, Depth + 1, Used, Set);
            if (NT_SUCCESS(status))
                status = EXFATReadSet(v, dir, slot, Set); // the levels below used the room: this entry's set again
            if (!NT_SUCCESS(status))
                return status;
        }
        ULONG clusters;
        status = EXFATAllocationOf(v, child, &clusters);
        if (!NT_SUCCESS(status))
            return status;
        *Used += clusters;
        if (Delete) { // the set cleared first, then its clusters freed: a power cut in between leaves clusters no file owns, not a file in free clusters
            for (ULONG i = 0; i < Set->Count; i++)
                Set->e[i][0] &= 0x7F;
            status = EXFATWriteSlots(v, dir, slot, Set);
            if (NT_SUCCESS(status))
                status = EXFATFreeFile(v, child);
            if (!NT_SUCCESS(status))
                return status;
        }
        slot += Set->Count - 1;
    }
}

NTSTATUS EXFATWalk(HDDFS_VOLUME *v, HDDFS_FCB *dir, bool Delete, ULONG *Used) {
    EXFAT_SET set;
    return EXFATWalkLevel(v, dir, Delete, 0, Used, &set);
}

NTSTATUS EXFATCountFolder(HDDFS_VOLUME *v) {
    ULONG used = 0, own;
    NTSTATUS status = EXFATWalk(v, &v->RootFcb, false, &used);
    if (NT_SUCCESS(status))
        status = EXFATAllocationOf(v, &v->RootFcb, &own);
    if (NT_SUCCESS(status)) {
        v->UsedClusters = used + own;
        v->OwnClusters = own;
    }
    return status;
}

// The directory operations of an exFAT volume (HDDFS_VOLUME::Format).
const HDDFS_FORMAT EXFATFormat = {EXFATLookup, EXFATReadEntry, EXFATNextEntry, EXFATInitDirectory, EXFATRemoveDirent, EXFATCreateDirent, EXFATFlushFcb,
                                   EXFATDeleteDirent, EXFATIsDirectoryEmpty};

} // namespace xk::filesystems
