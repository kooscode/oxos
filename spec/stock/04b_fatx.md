# Spec 04b — FATX file system (stock behaviour)

On-disk format (publicly documented; confirmed against the test image with `tests/fatx.py`) plus the driver behaviour taken from the reference FATX driver.
Evidence: batch_decompile `ev_484d7415…` (FatxMountVolume, RAW mount), `ev_0590f4f8…` (volume device creation, boot-sector processing), `ev_c176be65…`
(FatxFsdCreate), and the FATX driver object at 0x80012470. **Status: implemented (milestone 3c-2).**

## 1. On-disk format
- **Superblock** (partition offset 0, 4 KB reserved): 'FATX', serial number, sectors per cluster, root directory cluster (1). Layout and cluster arithmetic:
  spec/stock/04 §6. Data cluster N (N ≥ 1) sits at data start + (N−1) × cluster size.
- **FAT:** entries are 16-bit (FATX16, fewer than 0xFFF0 clusters) or 32-bit. The kernel (chain walk 4627 0x800270DB, 5838 0x80027599) knows two
  values only: 0 = free, and 0xFFFFFFFF (16-bit 0xFFFF; 16-bit entries of 0xFFF0 and above are sign-extended) = end of chain, which it also writes.
  A link is a cluster number 1 … cluster count; anything else (0xFFF7, 0xFFF8–0xFFFE, …) in a chain is STATUS_FILE_CORRUPT_ERROR. (The public
  format notes call 0xFFF8 and above end of chain and 0xFFF7 bad.)
- **Directory entry** (64 bytes):
  - FileNameLength — 0x00 or 0xFF ends the directory; 0xE5 marks a deleted entry
  - Attributes (READONLY 1, HIDDEN 2, SYSTEM 4, DIRECTORY 0x10, ARCHIVE 0x20)
  - Name[42]: the kernel writes 0x00 in the unused bytes (the entry is zeroed first, 4627 0x8002A0F9) and reads only FileNameLength bytes; the public
    format notes and other tools use 0xFF
  - FirstCluster, FileSize (0 for directories)
  - Creation/LastWrite/LastAccess timestamps
- **Directories** are cluster chains of entries, at most 4096 per directory. A new directory gets one cluster filled with 0xFF.
- **Timestamps:** high word = date (day, month << 5, (year − 2000) << 9), low word = time (seconds / 2, minute << 5, hour << 11).
- **Names:**
  - 1–42 bytes; "." and ".." are invalid; an illegal name is STATUS_OBJECT_NAME_INVALID on open, create and rename (test 0x8002A8F0)
  - refused in 0x00–0x7F: the control characters and `" * + , / : ; < = > ? \ |`; 0x7F is taken
  - 0x80–0xFF: 4627 reads the byte as signed, so these index the four dwords in front of its table (the FATX driver object's last dispatch pointers):
    88 are taken, these 40 refused: 84 86 87 89 8B 8F 91 9F A0 A1 A2 A5 A6 A9 AA AD AE B0 BF C0 C1 C2 C5 C6 C9 CA CD CE D0 DF E0 E1 E4 E5 E6 E7 E9 EF
    F1 FF. 5838 reads it unsigned and finds zeros after its table: all 128 are taken. OXOS takes them all, and `+ , ; =` too (`HDDFSIsValidName`)
  - an entry already on the disk whose name fails the test (or whose attributes have a bit of 0xC8, or whose name would make the path longer than 250)
    is passed over by listings and by the empty-folder test of a delete or rename (scan 4627 0x800285F2)
  - case-insensitive compare, case preserved
  - whole path ≤ 250 characters

## 2. Driver behaviour
- Volume device: FILE_DEVICE_DISK_FILE_SYSTEM (8), extension = volume control block. StackSize = target + 1; alignment = max(own, target); sector size from the
  drive geometry. It holds a reference on the partition device. Free clusters are counted at mount.
- **Create:**
  - dismounted volume → STATUS_VOLUME_DISMOUNTED
  - FILE_OPEN_BY_FILE_ID → STATUS_NOT_IMPLEMENTED
  - allocation size above 4 GB → STATUS_INVALID_PARAMETER
- **Opening the volume itself** (empty name, no related file):
  - only FILE_OPEN / FILE_OPEN_IF are allowed (otherwise ACCESS_DENIED)
  - FILE_DIRECTORY_FILE → NOT_A_DIRECTORY; DELETE_ON_CLOSE → CANNOT_DELETE
  - shared volume share-access; Information = FILE_OPENED
- **Path walk:**
  - an invalid element → OBJECT_NAME_INVALID
  - a doubled separator (`dir\\name`) is accepted **once** (reference create 0x8002a37a, name splitter 0x80021709, which drops one leading `\`): the walk
    through already-open directory FCBs stops at the first `\\` or at the first directory not open; the slower walk that continues splits the rest again
    (dropping the extra `\`) and from then on rejects a rest that starts with `\` (OBJECT_NAME_INVALID). Brute Force opens
    `z:\splash_screen\\textures-splash_screen.tex`; rejecting it left its menu textures unloaded (garbage). Ours (2026-12-12): every doubled (or
    longer) run of separators is taken as one, whatever is open: a title that saves its profile as `U:\<save folder>\\Profiles` found the profile
    "damaged" when its save folder was not open (seen on a debug kit).
    At the end of a name too (2026-12-28): a title opens its save folders as `U:\<save folder>\\`. The reference opens them: its create drops one `\` and
    its name splitter the other.
  - a missing or non-directory intermediate → OBJECT_PATH_NOT_FOUND
  - a missing final element:
    - DELETE_PENDING if the parent is being deleted
    - NAME_NOT_FOUND for OPEN / OVERWRITE
    - otherwise create the entry (a directory if FILE_DIRECTORY_FILE) → FILE_CREATED
  - an existing final element:
    - file + FILE_CREATE → NAME_COLLISION
    - file + trailing `\` or FILE_DIRECTORY_FILE → NOT_A_DIRECTORY
    - directory with anything but OPEN/OPEN_IF → NAME_COLLISION
    - directory + NON_DIRECTORY_FILE → FILE_IS_A_DIRECTORY
- **Access and sharing on open:**
  - access check (4627 0x8002a047; the create path passes whether the file is new): ACCESS_DENIED for the attribute bits 0xC8 or access bits 0xFEE0FE00 (after
    the generic mapping); on a read-only file, write access (0xFEE0FE46: write data, append, write EA and the bits above) → ACCESS_DENIED only when the file
    already exists (a new file may be created read-only with write access: UnleashX extracts its read-only skin files to X: this way), and DELETE_ON_CLOSE →
    CANNOT_DELETE whether new or not
  - share access is checked per file; SUPERSEDE / OVERWRITE(_IF) truncate → FILE_OVERWRITTEN. Observed on the 4627 kernel with OXOS's conformance title
    (2026-12-10, -11): Information is 3 for a supersede of an existing file too; and all three on a file that is open through another handle are
    STATUS_SHARING_VIOLATION whatever sharing both handles allow, the file keeping its length
  - DELETE_ON_CLOSE marks a file delete-pending
- **Read / write:**
  - a read at or past EOF → END_OF_FILE; reads stop at EOF
  - writes extend the cluster chain; FILE_WRITE_TO_END_OF_FILE appends; above 4 GB → DISK_FULL
  - unbuffered handles need sector-aligned offsets and lengths
  - volume handles pass reads and writes to the partition
- **Information:**
  - Query (4627 0x80028BDE): Internal ({FCB address, volume extension address}), Position, NetworkOpen; any other class STATUS_INVALID_PARAMETER;
    on the volume handle only Position. Ours also answers Basic, Standard, Ea, Name and All.
  - Set: Basic, Disposition (directories must be empty → DIRECTORY_NOT_EMPTY; read-only → CANNOT_DELETE), Position, EndOfFile, Allocation,
    Rename (4627 0x80028E0A): the new name is the last element of the name given (a trailing `\` dropped) and must pass the name test
    (OBJECT_NAME_INVALID), as must the target path (≤ 250); the root → FILE_CORRUPT_ERROR; a folder with anything open below it → ACCESS_DENIED; an
    existing target needs ReplaceIfExists and must not be read-only or a folder (else OBJECT_NAME_COLLISION) and must not be open (else
    ACCESS_DENIED); it is then deleted and its entry slot reused. Ours: the renamed file's entry is written over the target's first, then its old
    entry is cleared, then the target's clusters are freed, so a power cut never leaves the name without a file (spec oxos_internal/07 §2.0d); an
    empty new name is STATUS_INVALID_PARAMETER, as on the stock kernel (spec 34 §5.7 (g))
  - **Answers observed on the 4627 kernel** with OXOS's conformance title (2026-12-10; its checks `io.attributes`, `io.directory.record`,
    `io.set_information.sizes`, `io.times`, `io.volume.values`), on a volume with 16 KB clusters:

    | What | The stock kernel's answer |
    |---|---|
    | The attributes of a file made with none, after a write | 0x80 (FILE_ATTRIBUTE_NORMAL): a write does not set the archive attribute. A file made with the archive attribute keeps it |
    | Set Basic with the directory attribute, on a file | STATUS_INVALID_PARAMETER, the attributes unchanged. Attributes of 0 leave them as they are; FILE_ATTRIBUTE_NORMAL clears them |
    | A file's AllocationSize (NetworkOpen, and a folder listing's record) | its length: 10 for 10 bytes, 4 after a cut to 4, 0x5000 after growing to 0x5000. A folder's is 0 |
    | Set Allocation above the length (0x8000 on 0x5000 bytes) | success; the length and the reported AllocationSize stay 0x5000 |
    | Set Allocation below the length (0x1000 on 0x5000 bytes) | success; the length becomes 0x4000, the whole clusters that the size needs. 0 empties the file |
    | A listing record's FileIndex | 0, for files and folders |
    | Set Basic with a time between two of the entry's two-second steps | stored as the later step: 01:02:03 reads back as 01:02:04, 12:34:57.123 as 12:34:58; a time on a step is stored as it is. ChangeTime reads as the write time |
    | Set Basic with a write time of -1 | success, the stored time unchanged (as with 0); a later write through another handle sets the time |
    | Set Basic with a write time in 1999 or 2200, or of 1 or -2 | STATUS_INVALID_PARAMETER, the stored time unchanged |
    | Volume attribute information of the data partition | attribute flags 0, longest name 42, name "FATX" |
    | A file deleted (`NtDeleteFile`) while another handle has it open, then opened again (`io.delete_file`) | the delete and the open succeed; the file is gone once the last handle is closed (OBJECT_NAME_NOT_FOUND from then on) |
    | `NtDeleteFile` on a folder, full or empty | success, and nothing is deleted: the folder and its file open afterwards |
- **Directory query:**
  - FileDirectoryInformation and FileNamesInformation, ANSI names
  - mask with `*` and `?` (default `*`), RestartScan
  - first empty result → NO_SUCH_FILE; afterwards → NO_MORE_FILES
  - **The search template** (the name a title passes with its first query of a handle; one context routine 0x80030D33, one validator 0x80030CE4 and one
    matcher 0x80030DBA serve FATX, the game disc's file system and UDF; checked on a console, tests/conformance_title `io.directory.patterns`):
    - none, an empty one, or the single `*`: every entry is listed, the matcher is not called. The handle keeps its template: later queries ignore theirs.
    - stored with `a`-`z` as `A`-`Z`, every other byte unchanged (0x80-0xFF too; no table). A `*` must be the last byte or be followed by `.`, else
      STATUS_INVALID_PARAMETER (`a*c`, `*a*`, `*x`, `**`). No other character is refused: `<`, `>`, `"` are ordinary bytes.
    - **OXOS refuses no template** (from 2026-12-11; for a day before it refused those four as the stock kernel does): a `*` that is neither last nor
      followed by `.` takes any run of bytes, as short as lets the rest of the template fit, so `*a*` lists the names with an `a` in them and `*x` the
      names that end in `x`. Everything else is matched as below.
    - matching, left to right: a last `*` takes whatever is left; `*.` takes the name up to and including its first `.`, or all of it when it has none;
      `?` takes exactly one byte, a `.` too, never the end; any other byte must equal the name's (its `a`-`z` read as `A`-`Z`). The whole name must be
      taken. An empty name never matches.
    - so `*.*` and `*.*.*` list every name, `*.` the names without a dot, `*.txt` not `a.b.txt`, `beta.` not `beta`.
- **Volume information** (4627 0x800289DA): Volume (serial number; Information 17), Size (clusters, free clusters, sectors per cluster, bytes per
  sector), Device (the partition's device type), Attribute ("FATX", 42-character components; below 16 bytes STATUS_BUFFER_OVERFLOW with 12); any
  other class, FullSize included, STATUS_INVALID_PARAMETER. Ours also answers FullSize.
- **Delete:** at the last cleanup of a delete-pending file, the entry is marked 0xE5 and the chain is freed.

## Implementation notes
- Our driver uses a 32 × 4 KB write-through block cache for the FAT and directories. Sector-aligned data runs go straight to the disk, except a cached read
  of a file opened for random access, which is copied through the block cache as the reference copies it out of cache buffers (spec 16, reads). One lock for
  all hard-disk volumes (volume.cpp), held inside a critical region.
  Allocating or freeing clusters writes each changed block once at the end (spec/oxos_internal/07_exfat_driver.md §2.0b).
- Scatter/gather (`NtReadFileScatter` / `NtWriteFileGather`): each FILE_SEGMENT_ELEMENT is one page of the transfer; offset and length must be sector multiples.
  Ours since milestone 6e (volume handles still reject segment arrays). The Fsc exports, dismount and RAW are covered by specs 16 and 04c.

## Read/write argument checks (reference read/write dispatch 0x80029a01)
- Read: length 0 → success with 0 bytes; offset at or past the end of the file → STATUS_END_OF_FILE; the length is clipped to the end of the file. Only then do
  non-cached (IRP_NOCACHE) and scatter/gather reads require the offset and the requested length to be sector multiples (else STATUS_INVALID_PARAMETER). The
  stock dashboard reads a non-cached file in 64 KB pieces until it gets STATUS_END_OF_FILE, at an unaligned position; rejecting that read makes it show error
  21.
- Write: the reference grows the cluster chain (allocation) first and checks alignment afterwards; the file size itself only changes after the data is written.
  Ours rejects a misaligned non-cached write up front, without extending the file (deviation).

## Asynchronous completion (pending)
Evidence: 4627 read/write dispatch 0x80029a01; asynchronous transfer 0x800298a0, its run issuer 0x8002982f and completion routine 0x800297a6; synchronous
non-cached transfer 0x80029398 (completion routine 0x800292f5) and its tail 0x8002930a; cached transfers 0x80029516 / 0x800296d4 (choice 0x8001cf5b); volume
completion routine 0x8002929f. NtReadFile 0x80017467, NtReadFileScatter 0x80017633, IopSynchronousServiceTail 0x800181bb. 5838: dispatch 0x80029ea2,
asynchronous transfer 0x80029d33, run issuer 0x80029cc2, completion routine 0x80029c39, volume completion routine 0x80029748: same logic.

**Rule.** The dispatch returns STATUS_PENDING in exactly one case: a file (not the volume) whose file object does not have FO_SYNCHRONOUS_IO (flag 0x01), an IRP
with IRP_NOCACHE, a length > 0, an offset and requested length that are sector multiples, for a read an offset inside the file, for a write an end at or below
the current file size, and the transfer context allocated and every cluster run mapped. The decision is made before the disk is touched: once the first run is
sent, STATUS_PENDING is returned whatever the disk does, also when the disk finishes at once or fails. Every other request finishes inside the dispatch, which
sets IoStatus.Status and completes the IRP itself (IofCompleteRequest, no boost) and returns that status. The volume handle is the exception: it returns what
the disk driver returned.

Where the flags come from:
- IRP_NOCACHE (Irp->Flags 0x01) is set by NtReadFile/NtWriteFile when the file object has FO_NO_INTERMEDIATE_BUFFERING (0x04), i.e. FILE_FLAG_NO_BUFFERING (4627
  0x80017467: Flags |= 0x91 instead of 0x90).
- NtReadFileScatter/NtWriteFileGather require FO_NO_INTERMEDIATE_BUFFERING and always set 0x491 (NOCACHE + scatter/ gather). So a segment array always takes the
  non-cached path; the dispatch has no separate scatter/gather branch.
- IRP_SYNCHRONOUS_API, IRP_DEFER_IO_COMPLETION, FO_ALERTABLE_IO and the file's data alignment play no part. The file size only matters for writes (see the
  table).

| Path | Condition | Returned status | How completed |
|---|---|---|---|
| Directory FCB | FCB flag 0x02 | STATUS_INVALID_DEVICE_REQUEST | synchronously, Information untouched |
| Zero length | Length 0 (checked before anything else but the directory test) | STATUS_SUCCESS | synchronously, Information 0 |
| Volume dismounted | volume flag | STATUS_VOLUME_DISMOUNTED | synchronously |
| Cleaned-up file | file object flag 0x10 | STATUS_FILE_CLOSED | synchronously |
| Read at/after end | offset high part ≠ 0 or offset ≥ file size | STATUS_END_OF_FILE | synchronously, Information untouched (0) |
| Non-cached, misaligned | offset or the requested (unclipped) length not a sector multiple | STATUS_INVALID_PARAMETER | synchronously |
| Write overflow | offset + length wraps or offset high part ≠ 0 | STATUS_DISK_FULL | synchronously |
| Write, corrupt sizes | file size > allocation size | STATUS_FILE_CORRUPT_ERROR | synchronously |
| Cached (no IRP_NOCACHE), read or write | any file object | the transfer's status | synchronously: copied through the Fsc cache, or the middle sector-aligned part sent straight to the disk with the synchronous helper and the unaligned head/tail through the cache. Never pends; nothing is posted to a worker thread. |
| Non-cached, FO_SYNCHRONOUS_IO set | aligned | the transfer's status | synchronously: one disk request per contiguous run, each waited for (below) |
| Non-cached write that extends the file | end > file size (also FILE_WRITE_TO_END_OF_FILE, offset −1) | the transfer's status | synchronously, even on an asynchronous file object; then the file size and the directory entry are updated |
| **Non-cached, asynchronous file object** | aligned; read inside the file, or write not past the file size | **STATUS_PENDING** | asynchronously (below) |
| Async setup failure | transfer context allocation fails / a cluster run cannot be mapped | STATUS_INSUFFICIENT_RESOURCES / the mapping error | synchronously |
| Volume handle (FCB flag 0x01) | offset < partition length; length clipped to the partition end | what IofCallDriver to the disk returned (pending for a normal transfer) | passed down on the same IRP (below), on any file object |
| Volume handle, offset ≥ partition length | | STATUS_END_OF_FILE | synchronously |

Asynchronous (pending) path, 4627 0x800298a0:
- The FCB lock (shared for reads, exclusive for writes) and the volume's outstanding-request count stay held when the dispatch returns; the dispatch only leaves
  its critical region.
- A non-paged context (tag 'FtAd') holds: major function, clipped length, sector-rounded length still to do, buffer offset, run index, FCB, then one {disk
  offset, length} pair per contiguous run. All runs are mapped before anything is sent; a mapping error frees the context and fails synchronously.
- The disk length is the clipped length rounded up to the sector size (the caller's aligned length leaves room). For writes the matching Fsc cache pages are
  invalidated first.
- It sets SL_PENDING_RETURNED in its own stack location (IoMarkIrpPending), then sends the first run.
- Each run is sent on the same IRP (no associated or new IRPs): the next stack location gets the major function, run length, buffer offset (bytes already done)
  and disk byte offset; completion routine set for success, error and cancel (Control 0xE0); IofCallDriver to the partition device. Its return value is ignored.
- The completion routine: if the status is a success and runs remain, it sends the next run and returns
  STATUS_MORE_PROCESSING_REQUIRED. When all are done: for a write, unless the FCB has flag 0x08, record the current time as the last-write time and mark the FCB
  dirty (0x40); set Information to the clipped length. On an error it stops, leaving the disk's status and Information. Either way it drops the outstanding
  count, releases the FCB lock, frees the context and returns STATUS_SUCCESS, so normal completion continues (the caller's I/O status block, event, APC or
  completion port).
- The asynchronous path never moves the file object's CurrentByteOffset and never changes the file size.

Synchronous non-cached helper (4627 0x80029398): for each contiguous run it sets the next stack location like the asynchronous path, with a completion routine
that sets a local notification event and returns STATUS_MORE_PROCESSING_REQUIRED; when IofCallDriver returns STATUS_PENDING it waits (Executive, KernelMode, not
alertable) and takes Irp->IoStatus.Status; it stops at the first error. Then (0x8002930a): a write past the file size raises the file size and writes the
directory entry (on failure the old size is restored and that error is returned); a write also updates the last-write time and dirty flag as above; when the
file object has FO_SYNCHRONOUS_IO, CurrentByteOffset = offset + clipped length; Information = clipped length.

Volume handle path: the current stack location is copied to the next one, the user buffer is locked, for a write the Fsc cache range is invalidated, the next
Length is set to the clipped length, and completion routine 0x8002929f is set (Control 0xE0). The volume lock (shared for reads) stays held until that routine
runs. The routine propagates the pending flag (if PendingReturned, mark the stack location pending), on success of a read/write sets the file object's
CurrentByteOffset = ByteOffset + Information when it has FO_SYNCHRONOUS_IO, releases the volume lock and returns STATUS_SUCCESS. The dispatch returns
IofCallDriver's status unchanged.

I/O manager side (IopSynchronousServiceTail, 4627 0x800181bb): the IRP is queued on the thread and sent. If the driver did not return STATUS_PENDING, the
request is completed inline (deferred completion). For a file object with FO_SYNCHRONOUS_IO and a STATUS_PENDING return, it waits on the file object's Event
(+0x38) — Executive, KernelMode, not alertable, no timeout (0x80018241) — and returns FinalStatus (+0x10); then releases the file object lock. For an
asynchronous file object STATUS_PENDING goes back to the caller, and the result arrives later through the I/O status block, event, APC or completion port.
Titles depend on it (observed 2026-11-07: an overlapped no-buffering streaming loop advances only when ReadFile reports the read pending; XMV playback requires
ERROR_IO_PENDING).

Ours: transfers synchronously, then completes the IRP as a pended one in the reference's case (asynchronous file object, IRP_NOCACHE, length > 0,
aligned, a read inside the file or a write not past its end), whatever the transfer returned. Difference from the reference: the transfer is done
before the dispatch returns.
