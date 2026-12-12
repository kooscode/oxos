// The volume layer both formats share: the lock, the block cache, FAT access, cluster allocation, file sizes, names and timestamps (spec/stock/04 §6,
// spec/stock/04b).
#include <filesystems/hddfs/hddfs.h>
#include <filesystems/filesystems.h>
#include <diagnostics/diagnostics.h>
#include <io/io.h>

namespace xk::filesystems {

static KEVENT HDDFSLock;
// Blocks mapped under the lock; unmapped when it is released (the oldest earlier if many are mapped).
constexpr ULONG HDDFS_MAX_HELD = 12;
static struct {
    PVOID Buffer;
    HDDFS_VOLUME *Volume;
    LONGLONG Block;
} HDDFSHeld[HDDFS_MAX_HELD];
static ULONG HDDFSHeldCount;
static ULONG HDDFSChangedHeld; // bit N: HDDFSHeld[N] was changed in a batch and is not written yet
// Above 0 while clusters are allocated or freed: HDDFSWriteBlockRange then only marks the block changed, and HDDFSEndBatch writes each changed block once,
// not a sector per cluster. Halo 2 formats its cache partition at every start and creates 80 MB files there: one cluster at a time, emptying the folder
// took 7 s and creating the files 17 s (2026-11-15).
static ULONG HDDFSBatchDepth;

void HDDFSInitialize() {
    KeInitializeEvent(&HDDFSLock, SynchronizationEvent, TRUE);
    HDDFSHeldCount = 0;
}

// The lock is held inside a critical region (normal kernel APCs off), as NT's file systems hold theirs: a thread suspended while it holds the lock (a
// launch's or a screenshot's pause of the title, spec/oxos_internal/22 §9.3) would leave every other file call waiting for ever.
void HDDFSAcquireVolume(HDDFS_VOLUME *) {
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&HDDFSLock, Executive, KernelMode, FALSE, nullptr);
}

void HDDFSReleaseVolume(HDDFS_VOLUME *) {
    while (HDDFSHeldCount)
        UnmapCacheBuffer(HDDFSHeld[--HDDFSHeldCount].Buffer);
    KeSetEvent(&HDDFSLock, 0, FALSE);
    KeLeaveCriticalRegion();
}

NTSTATUS HDDFSDeviceIo(HDDFS_VOLUME *v, UCHAR Major, LONGLONG Offset, PVOID Buffer, ULONG Length) {
    LARGE_INTEGER o;
    o.QuadPart = Offset;
    return IoSynchronousFsdRequest(Major, v->TargetDevice, Buffer, Length, &o);
}

// --- Blocks (4 KB, through the file system cache; written through, never dirty once a batch ends). The lock is held.

// The HDDFSHeld entry HDDFSMapBlock returned last.
static ULONG HDDFSMappedIndex;

// Write a held block that a batch changed: the whole block. Safe: a block holds what the disk holds (every change is written, a direct transfer invalidates
// the blocks it covers), and blocks never overlap (HDDFSMapBlock aligns them on the disk).
static NTSTATUS HDDFSWriteChanged(ULONG Index) {
    auto &h = HDDFSHeld[Index];
    if (!(HDDFSChangedHeld & (1u << Index)) || !h.Volume) // unchanged, or invalidated: a direct transfer rewrites it
        return STATUS_SUCCESS;
    EXFATNoteChange(h.Volume);
    return HDDFSDeviceIo(h.Volume, IRP_MJ_WRITE, h.Block, h.Buffer, HDDFS_BLOCK_SIZE);
}

NTSTATUS HDDFSMapBlock(HDDFS_VOLUME *v, LONGLONG Offset, PUCHAR *Data) {
    LONGLONG block = Offset & ~(LONGLONG)(HDDFS_BLOCK_SIZE - 1);
    for (ULONG i = HDDFSHeldCount; i--;) { // already held under this lock (FAT scans map the same block repeatedly)
        if (HDDFSHeld[i].Volume == v && HDDFSHeld[i].Block == block) {
            HDDFSMappedIndex = i;
            *Data = (PUCHAR)HDDFSHeld[i].Buffer + (ULONG)(Offset - block);
            return STATUS_SUCCESS;
        }
    }
    if (HDDFSHeldCount == HDDFS_MAX_HELD) { // the oldest block makes room, written first if a batch changed it
        NTSTATUS status = HDDFSWriteChanged(0);
        if (!NT_SUCCESS(status))
            return status;
        UnmapCacheBuffer(HDDFSHeld[0].Buffer);
        memmove(HDDFSHeld, HDDFSHeld + 1, (HDDFS_MAX_HELD - 1) * sizeof(HDDFSHeld[0]));
        HDDFSHeldCount--;
        HDDFSChangedHeld >>= 1;
    }
    PVOID p;
    NTSTATUS status = MapCacheBuffer(v->Cache, block, TRUE, &p);
    if (!NT_SUCCESS(status))
        return status;
    HDDFSMappedIndex = HDDFSHeldCount;
    HDDFSHeld[HDDFSHeldCount++] = {p, v, block};
    *Data = (PUCHAR)p + (ULONG)(Offset - block);
    return STATUS_SUCCESS;
}

// Write back the sectors [Start, Start+Length) of a mapped block; in a batch, the block is written when the batch ends.
NTSTATUS HDDFSWriteBlockRange(HDDFS_VOLUME *v, LONGLONG BlockOffset, ULONG Start, ULONG Length) {
    PUCHAR data;
    NTSTATUS status = HDDFSMapBlock(v, BlockOffset, &data);
    if (!NT_SUCCESS(status))
        return status;
    if (HDDFSBatchDepth) {
        HDDFSChangedHeld |= 1u << HDDFSMappedIndex;
        return STATUS_SUCCESS;
    }
    ULONG mask = v->SectorSize - 1, first = Start & ~mask, end = (Start + Length + mask) & ~mask;
    EXFATNoteChange(v);
    return HDDFSDeviceIo(v, IRP_MJ_WRITE, BlockOffset + first, data + first, end - first);
}

void HDDFSBeginBatch() {
    HDDFSBatchDepth++;
}

NTSTATUS HDDFSEndBatch(NTSTATUS Status) {
    if (--HDDFSBatchDepth)
        return Status;
    for (ULONG i = 0; i < HDDFSHeldCount; i++) {
        NTSTATUS written = HDDFSWriteChanged(i);
        if (NT_SUCCESS(Status))
            Status = written;
    }
    HDDFSChangedHeld = 0;
    return Status;
}

void HDDFSInvalidateRange(HDDFS_VOLUME *v, LONGLONG Offset, ULONG Length) {
    for (ULONG i = 0; i < HDDFSHeldCount; i++) { // held blocks of the range are not reused either
        if (HDDFSHeld[i].Volume == v && HDDFSHeld[i].Block + HDDFS_BLOCK_SIZE > Offset && HDDFSHeld[i].Block < Offset + Length)
            HDDFSHeld[i].Volume = nullptr;
    }
    InvalidateCacheRange(v->Cache, Offset, Length);
}

// The volume is going away: its blocks must not match a later volume allocated at the same address. An exFAT folder volume's key is the disk's, which outlives
// it (and its blocks stay valid: every write goes through).
void HDDFSForgetVolume(HDDFS_VOLUME *v) {
    if (v->Cache == &v->CacheExtension)
        InvalidateCacheDevice(v->Cache);
}

// --- FAT

bool HDDFSIsValidCluster(HDDFS_VOLUME *v, ULONG Cluster) {
    return Cluster >= v->FirstClusterNumber && Cluster - v->FirstClusterNumber < v->NumberOfClusters;
}

LONGLONG HDDFSClusterOffset(HDDFS_VOLUME *v, ULONG Cluster) {
    return v->DataByteOffset + ((LONGLONG)(Cluster - v->FirstClusterNumber) << v->ClusterShift);
}

// The block holding Cluster's FAT entry, and the entry's place in it (the FAT may start at any sector).
static void HDDFSFatLocation(HDDFS_VOLUME *v, ULONG Cluster, LONGLONG *Block, ULONG *Within) {
    LONGLONG byte = (LONGLONG)v->FatByteOffset + ((LONGLONG)Cluster << v->FatEntryShift);
    *Block = byte & ~(LONGLONG)(HDDFS_BLOCK_SIZE - 1);
    *Within = (ULONG)(byte - *Block);
}

NTSTATUS HDDFSGetFatEntry(HDDFS_VOLUME *v, ULONG Cluster, ULONG *Value) {
    LONGLONG block;
    ULONG within;
    HDDFSFatLocation(v, Cluster, &block, &within);
    PUCHAR data;
    NTSTATUS status = HDDFSMapBlock(v, block, &data);
    if (!NT_SUCCESS(status))
        return status;
    if (v->FatEntryShift == 1) {
        ULONG e = *(USHORT *)(data + within);
        *Value = e >= 0xFFF0 ? e | 0xFFFF0000 : e; // special values keep their FATX32 meaning
    } else {
        *Value = *(ULONG *)(data + within);
    }
    return STATUS_SUCCESS;
}

NTSTATUS HDDFSSetFatEntry(HDDFS_VOLUME *v, ULONG Cluster, ULONG Value) {
    LONGLONG block;
    ULONG within;
    HDDFSFatLocation(v, Cluster, &block, &within);
    PUCHAR data;
    NTSTATUS status = HDDFSMapBlock(v, block, &data);
    if (!NT_SUCCESS(status))
        return status;
    if (v->FatEntryShift == 1)
        *(USHORT *)(data + within) = (USHORT)Value;
    else
        *(ULONG *)(data + within) = Value;
    return HDDFSWriteBlockRange(v, block, within, 1u << v->FatEntryShift);
}

static bool HDDFSIsLast(ULONG e) {
    return e >= 0xFFFFFFF8;
}

static NTSTATUS HDDFSFreeInBatch(HDDFS_VOLUME *v, ULONG First, ULONG Limit);

// Allocate Count clusters chained together, linked to nothing yet. In a batch.
static NTSTATUS HDDFSAllocateInBatch(HDDFS_VOLUME *v, ULONG Count, ULONG *First) {
    if (Count > v->Alloc->FreeClusters || (v->IsEXFAT && !EXFATMayAllocate(v, Count)))
        return (NTSTATUS)0xC000007F; // STATUS_DISK_FULL
    ULONG prev = 0, c = v->Alloc->AllocationHint;
    for (ULONG n = 0, scanned = 0; n < Count; scanned++) {
        if (scanned > v->NumberOfClusters) {
            // Every cluster looked at and too few free: the count was wrong (a damaged volume). It is put right, so the scan is not made again, and what
            // was taken is given back; without the bound this loop never ended, holding the file system's lock.
            v->Alloc->FreeClusters = 0;
            if (prev)
                HDDFSFreeInBatch(v, *First, n);
            return (NTSTATUS)0xC000007F; // STATUS_DISK_FULL
        }
        if (!HDDFSIsValidCluster(v, c))
            c = v->FirstClusterNumber;
        ULONG e = 1;
        NTSTATUS status = STATUS_SUCCESS;
        bool free;
        if (v->IsEXFAT) {
            free = EXFATClusterFree(v, c, &status);
        } else {
            status = HDDFSGetFatEntry(v, c, &e);
            free = e == HDDFS_CLUSTER_FREE;
        }
        if (!NT_SUCCESS(status))
            return status;
        if (free) { // exFAT: the allocation bitmap says which clusters are free; the FAT links them
            if (v->IsEXFAT)
                status = EXFATMarkCluster(v, c, true);
            if (NT_SUCCESS(status))
                status = HDDFSSetFatEntry(v, c, HDDFS_CLUSTER_LAST);
            if (NT_SUCCESS(status) && prev)
                status = HDDFSSetFatEntry(v, prev, c);
            if (!NT_SUCCESS(status))
                return status;
            if (!prev)
                *First = c;
            prev = c;
            v->Alloc->FreeClusters--;
            v->UsedClusters++;
            n++;
        }
        c++;
    }
    v->Alloc->AllocationHint = c;
    return STATUS_SUCCESS;
}

// Allocate Count clusters and link them after PreviousLast (0 = new chain). The link is written after the batch: the new clusters are on the disk before a
// chain reaches them, so a power cut leaves at most clusters no file owns, never a chain into clusters marked free.
NTSTATUS HDDFSAllocateClusters(HDDFS_VOLUME *v, ULONG PreviousLast, ULONG Count, ULONG *First) {
    HDDFSBeginBatch();
    NTSTATUS status = HDDFSEndBatch(HDDFSAllocateInBatch(v, Count, First));
    if (NT_SUCCESS(status) && PreviousLast)
        status = HDDFSSetFatEntry(v, PreviousLast, *First);
    return status;
}

// Free a chain: at most Limit clusters (exFAT: the file's length decides where its chain ends). In a batch.
static NTSTATUS HDDFSFreeInBatch(HDDFS_VOLUME *v, ULONG First, ULONG Limit) {
    ULONG c = First;
    for (ULONG guard = 0; HDDFSIsValidCluster(v, c) && guard <= v->NumberOfClusters && guard < Limit; guard++) {
        ULONG next;
        NTSTATUS status = HDDFSGetFatEntry(v, c, &next);
        if (!NT_SUCCESS(status))
            return status;
        // A cluster that is free already (two entries name it, or the chain runs into free space: a damaged volume) ends the chain and is not counted
        // again: a count above what the volume has promised clusters that did not exist.
        if (v->IsEXFAT ? EXFATClusterFree(v, c, &status) : next == HDDFS_CLUSTER_FREE)
            break;
        if (!NT_SUCCESS(status))
            return status;
        status = v->IsEXFAT ? EXFATMarkCluster(v, c, false) : HDDFSSetFatEntry(v, c, HDDFS_CLUSTER_FREE);
        if (!NT_SUCCESS(status))
            return status;
        v->Alloc->FreeClusters++;
        v->UsedClusters--;
        if (c < v->Alloc->AllocationHint)
            v->Alloc->AllocationHint = c;
        if (HDDFSIsLast(next))
            break;
        c = next;
    }
    return STATUS_SUCCESS;
}

NTSTATUS HDDFSFreeChain(HDDFS_VOLUME *v, ULONG First, ULONG Limit) {
    HDDFSBeginBatch();
    return HDDFSEndBatch(HDDFSFreeInBatch(v, First, Limit));
}

NTSTATUS HDDFSChainLength(HDDFS_VOLUME *v, ULONG First, ULONG *Count, ULONG *Last) {
    ULONG n = 0, c = First, last = 0;
    while (HDDFSIsValidCluster(v, c)) {
        n++;
        last = c;
        if (n > v->NumberOfClusters)
            return (NTSTATUS)0xC0000032; // STATUS_DISK_CORRUPT_ERROR
        NTSTATUS status = HDDFSGetFatEntry(v, c, &c);
        if (!NT_SUCCESS(status))
            return status;
    }
    *Count = n;
    *Last = last;
    return STATUS_SUCCESS;
}

// exFAT: a file's or directory's allocation is its DataLength rounded up to clusters (EXFATAllocClusters); FAT entries past it mean nothing (another file may
// own those clusters now), so a chain is never followed beyond it. Only the root directory has no length: its chain ends at the end-of-chain mark, as on FATX.
static bool HDDFSChainIsBounded(HDDFS_VOLUME *v, const HDDFS_FCB *f) {
    return v->IsEXFAT && !(f->Flags & FCB_EXFAT_DISK_ROOT);
}

// The length of f's chain and its last cluster (Count = 0 for no allocation).
NTSTATUS HDDFSFileChain(HDDFS_VOLUME *v, HDDFS_FCB *f, ULONG *Count, ULONG *Last) {
    if (!f->FirstCluster) {
        *Count = *Last = 0;
        return STATUS_SUCCESS;
    }
    if (!HDDFSChainIsBounded(v, f)) {
        // FATX: from the last position looked up, which a growing file's writes keep near its end. From the first cluster, each write that grows a file
        // walked its whole chain, and a 4 GB upload slowed to 3 MB/s by 1 GB (console, 2026-11-24).
        if (!f->HintCluster)
            return HDDFSChainLength(v, f->FirstCluster, Count, Last);
        NTSTATUS status = HDDFSChainLength(v, f->HintCluster, Count, Last);
        if (NT_SUCCESS(status))
            *Count += f->HintClusterIndex;
        return status;
    }
    *Count = f->EXFATAllocClusters;
    if (!*Count) { // a first cluster without a length: owns nothing
        *Last = 0;
        return STATUS_SUCCESS;
    }
    NTSTATUS status = HDDFSClusterAtIndex(v, f, *Count - 1, Last);
    return status == STATUS_END_OF_FILE ? (NTSTATUS)0xC0000032 : status; // chain shorter than the length: corrupt
}

// Cluster number of the Index-th cluster of a file; STATUS_END_OF_FILE past the chain.
NTSTATUS HDDFSClusterAtIndex(HDDFS_VOLUME *v, HDDFS_FCB *f, ULONG Index, ULONG *Cluster) {
    if ((f->EXFATFlags & EXFAT_NOFATCHAIN) || HDDFSChainIsBounded(v, f)) {
        if (Index >= f->EXFATAllocClusters)
            return STATUS_END_OF_FILE;
    }
    if (f->EXFATFlags & EXFAT_NOFATCHAIN) { // consecutive clusters
        *Cluster = f->FirstCluster + Index;
        return STATUS_SUCCESS;
    }
    ULONG i = 0, c = f->FirstCluster;
    if (f->HintCluster && f->HintClusterIndex <= Index) {
        i = f->HintClusterIndex;
        c = f->HintCluster;
    }
    while (i < Index) {
        if (!HDDFSIsValidCluster(v, c))
            return STATUS_END_OF_FILE;
        NTSTATUS status = HDDFSGetFatEntry(v, c, &c);
        if (!NT_SUCCESS(status))
            return status;
        i++;
    }
    if (!HDDFSIsValidCluster(v, c))
        return STATUS_END_OF_FILE;
    f->HintClusterIndex = Index;
    f->HintCluster = c;
    *Cluster = c;
    return STATUS_SUCCESS;
}

// The cluster after Cluster in f's allocation (HDDFS_CLUSTER_LAST at the end).
NTSTATUS HDDFSNextCluster(HDDFS_VOLUME *v, HDDFS_FCB *f, ULONG Cluster, ULONG *Next) {
    if (f->EXFATFlags & EXFAT_NOFATCHAIN) {
        *Next = Cluster + 1 < f->FirstCluster + f->EXFATAllocClusters ? Cluster + 1 : HDDFS_CLUSTER_LAST;
        return STATUS_SUCCESS;
    }
    return HDDFSGetFatEntry(v, Cluster, Next);
}

// FileFsSizeInformation: total and free allocation units and sectors per unit.
void HDDFSVolumeSize(HDDFS_VOLUME *v, ULONG *Total, ULONG *Free, ULONG *SectorsPerUnit) {
    if (v->IsEXFAT)
        return EXFATVolumeSize(v, Total, Free, SectorsPerUnit);
    *Total = v->NumberOfClusters;
    *Free = v->Alloc->FreeClusters;
    *SectorsPerUnit = v->BytesPerCluster / v->SectorSize;
}

// --- Names and timestamps

// FATX: 1-42 characters. exFAT: 1-255 characters (the names are Latin-1). Both: any byte from 0x20 up (the stock kernels take the bytes from 0x7F up in a
// FATX name too, 4627 all but 40 of them; OXOS takes them all), but not " * / : < > ? \ |, "." or "..". The stock kernels also refuse + , ; = on FATX; OXOS
// takes them, so a name made on a PC stays reachable.
bool HDDFSIsValidName(const HDDFS_VOLUME *v, const OBJECT_STRING *Name) {
    if (Name->Length < 1 || Name->Length > (v->IsEXFAT ? HDDFS_MAX_NAME : FATX_MAX_NAME))
        return false;
    if (Name->Buffer[0] == '.' && (Name->Length == 1 || (Name->Length == 2 && Name->Buffer[1] == '.')))
        return false;
    for (ULONG i = 0; i < Name->Length; i++) {
        UCHAR c = (UCHAR)Name->Buffer[i];
        if (c < 0x20)
            return false;
        for (const char *bad = "\"*/:<>?\\|"; *bad; bad++) {
            if (c == (UCHAR)*bad)
                return false;
        }
    }
    return true;
}

bool HDDFSNameEqual(const CHAR *a, ULONG alen, const CHAR *b, ULONG blen) {
    return alen == blen && strncasecmp(a, b, alen) == 0;
}

// FAT-style stamp: date (high word: day, month, year-2000) and time (low word: seconds/2, minute, hour). A time between two of its two-second steps
// becomes the later one, as the stock kernel stores it (the conformance title's io.times): a file's time is then never before the moment it names. A time
// outside the years a stamp holds (2000-2127) becomes the first or the last time it holds.
ULONG HDDFSTimeToTimestamp(const LARGE_INTEGER *Time) {
    TIME_FIELDS f;
    LARGE_INTEGER t;
    t.QuadPart = Time->QuadPart + 19999999; // one tick less than two seconds
    RtlTimeToTimeFields(&t, &f);
    if (f.Year < 2000)
        return (1 << 5 | 1) << 16; // 2000-01-01
    if (f.Year > 2127)
        return 0xFF9FBF7D; // 2127-12-31 23:59:58
    ULONG date = ((ULONG)(f.Year - 2000) << 9) | ((ULONG)f.Month << 5) | (ULONG)f.Day;
    ULONG time = ((ULONG)f.Hour << 11) | ((ULONG)f.Minute << 5) | ((ULONG)f.Second >> 1);
    return (date << 16) | time;
}

void HDDFSTimestampToTime(ULONG Stamp, PLARGE_INTEGER Time) {
    TIME_FIELDS f = {};
    f.Year = (SHORT)(2000 + (Stamp >> 25));
    f.Month = (SHORT)((Stamp >> 21) & 15);
    f.Day = (SHORT)((Stamp >> 16) & 31);
    f.Hour = (SHORT)((Stamp >> 11) & 31);
    f.Minute = (SHORT)((Stamp >> 5) & 63);
    f.Second = (SHORT)((Stamp & 31) * 2);
    if (!RtlTimeFieldsToTime(&f, Time))
        Time->QuadPart = 0;
}

ULONG HDDFSCurrentTimestamp() {
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    return HDDFSTimeToTimestamp(&now);
}

// --- File size

// Grow or shrink the cluster chain to cover NewSize bytes. FATX sizes are 32-bit; exFAT files may be 4 GB or more (spec/oxos_internal/07_exfat_driver.md §2).
// STATUS_DISK_FULL for a size the format or the volume cannot hold.
// The order of the writes is what a power cut may leave: growing, the clusters are allocated before the entry names them; shrinking, the entry is written
// before the chain is cut and its clusters freed. Either way a cut leaves at most clusters no file owns, never an entry that names free clusters (which the
// next file to be written would take).
NTSTATUS HDDFSSetFileSize(HDDFS_VOLUME *v, HDDFS_FCB *f, ULONGLONG NewSize) {
    ULONGLONG clusters = (NewSize + v->BytesPerCluster - 1) >> v->ClusterShift;
    if ((!v->IsEXFAT && NewSize > 0xFFFFFFFFull) || clusters > v->NumberOfClusters)
        return (NTSTATUS)0xC000007F; // STATUS_DISK_FULL
    if (f->EXFATFlags & EXFAT_NOFATCHAIN) { // exFAT: chain the clusters before the allocation changes
        NTSTATUS status = EXFATMakeChain(v, f);
        if (!NT_SUCCESS(status))
            return status;
    }
    ULONG need = (ULONG)clusters;
    ULONG have = 0, last = 0;
    NTSTATUS status = HDDFSFileChain(v, f, &have, &last);
    if (!NT_SUCCESS(status))
        return status;
    ULONG keep = 0, cut = 0; // shrinking: the last cluster kept (0: none), and the first one cut off
    if (need > have) {
        ULONG first;
        status = HDDFSAllocateClusters(v, last, need - have, &first);
        if (!NT_SUCCESS(status))
            return status;
        if (!f->FirstCluster)
            f->FirstCluster = first;
    } else if (need < have) {
        cut = f->FirstCluster;
        if (need) {
            status = HDDFSClusterAtIndex(v, f, need - 1, &keep);
            if (NT_SUCCESS(status))
                status = HDDFSGetFatEntry(v, keep, &cut);
            if (!NT_SUCCESS(status))
                return status;
        } else {
            f->FirstCluster = 0;
        }
        f->HintCluster = 0;
    }
    f->EXFATUnwritten = 0; // a size the console sets counts as written to its end (spec/oxos_internal/07_exfat_driver.md §2.0h)
    f->FileSize = (ULONG)NewSize;
    f->FileSizeHigh = (ULONG)(NewSize >> 32);
    f->EXFATAllocClusters = need;
    f->Flags |= FCB_DIRENT_DIRTY;
    status = HDDFSFlushFcb(v, f);
    if (need < have && NT_SUCCESS(status)) {
        if (keep)
            status = HDDFSSetFatEntry(v, keep, HDDFS_CLUSTER_LAST);
        if (NT_SUCCESS(status))
            status = HDDFSFreeChain(v, cut, have - need);
    }
    return status;
}

} // namespace xk::filesystems
