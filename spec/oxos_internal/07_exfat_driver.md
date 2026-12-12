# exFAT driver

Status: phases 1–5 of the plan work (GPT/MBR, read-write exFAT, folder partitions with bounded sizes, cache-partition formatting through the volume handle with
X/Y/Z usage limits, FATX and exFAT disks side by side; `make test_exfat` passes). Retail titles run from exFAT disks since 2026-10-21, when Halo 2 ran from an
exFAT USB disk (§2.1); exFAT is the format new disks get (spec 30). Memory units are the last phase, not started. The storage design (layout, virtual
partitions, cache formatting, size reporting) is `05_exfat_storage_spec.md`; this document is the driver: the on-disk format it reads and writes, and how it
fits the kernel. The format facts come from Microsoft's published exFAT specification (2019) and the UEFI specification (GPT); nothing here comes from another
implementation's code.

## 1. On-disk format (the parts the driver uses)
All values little-endian. A *sector* is 2^BytesPerSectorShift bytes, a *cluster* 2^(BytesPerSectorShift + SectorsPerClusterShift) bytes.

### 1.1 Boot region
Sectors 0–11 of the volume are the main boot region, 12–23 its backup:

| Sector | Content |
|---|---|
| 0 | boot sector (below) |
| 1–8 | extended boot sectors: each ends with the dword 0xAA550000 |
| 9 | OEM parameters (zero) |
| 10 | reserved (zero) |
| 11 | boot checksum: the 32-bit checksum of sectors 0–10, repeated to fill the sector |

Boot sector fields: 0 `EB 76 90`; 3 `EXFAT   `; 11–63 zero; 64 PartitionOffset (u64, sectors); 72 VolumeLength
(u64, sectors); 80 FatOffset (u32, sectors); 84 FatLength (u32, sectors); 88 ClusterHeapOffset (u32, sectors); 92 ClusterCount (u32); 96
FirstClusterOfRootDirectory (u32); 100 VolumeSerialNumber (u32); 104 FileSystemRevision (u16, 0x0100); 106 VolumeFlags (u16: bit 0 active FAT, bit 1 volume
dirty, bit 2 media failure); 108 BytesPerSectorShift (u8, 9–12); 109 SectorsPerClusterShift (u8; the two shifts add up to at most 25); 110 NumberOfFats (u8, 1
or 2); 111 DriveSelect (0x80); 112 PercentInUse (u8, 0xFF = unknown: what OXOS's formatter writes since 2026-12-11, as the driver does not keep the byte; a PC's
value is left as it is and goes stale); 510 0xAA55.

**Boot checksum:** over every byte of sectors 0–10 except bytes 106, 107 (VolumeFlags) and 112 (PercentInUse): `sum = (sum >> 1 | sum << 31) + byte` (32-bit
rotate right, then add).

### 1.2 FAT and cluster heap
- The FAT holds one u32 per cluster: entries 0 and 1 are 0xFFFFFFF8 and 0xFFFFFFFF; for cluster c (2 … ClusterCount + 1) the entry is the next cluster of its
  chain, 0xFFFFFFFF at the end, 0xFFFFFFF7 for a bad cluster.
- Cluster c starts at sector ClusterHeapOffset + (c − 2) × sectors per cluster.
- The FAT is only meaningful for chains: a file marked **NoFatChain** occupies consecutive clusters and its FAT entries are not read (and need not be written).
  Free space is tracked by the allocation bitmap, not the FAT.

### 1.3 Directory entries (32 bytes)
Byte 0 is the entry type: bit 7 in use, bit 6 secondary, bit 5 benign, bits 0–4 the type code. 0x00 ends the directory (no in-use entries follow); a type with
bit 7 clear is a deleted entry.

| Type | Entry | Fields |
|---|---|---|
| 0x81 | allocation bitmap (root only) | 1 BitmapFlags; 20 FirstCluster; 24 DataLength (u64) |
| 0x82 | up-case table (root only) | 4 TableChecksum; 20 FirstCluster; 24 DataLength |
| 0x83 | volume label (root only) | 1 CharacterCount; 2 label (11 UTF-16) |
| 0x85 | file (primary of a file's entry set) | 1 SecondaryCount; 2 SetChecksum (u16); 4 FileAttributes (u16); 8 CreateTimestamp; 12 LastModifiedTimestamp; 16 LastAccessedTimestamp; 20 Create10msIncrement; 21 LastModified10msIncrement; 22–24 UTC offsets |
| 0xC0 | stream extension (first secondary) | 1 GeneralSecondaryFlags (bit 0 allocation possible, bit 1 NoFatChain); 3 NameLength; 4 NameHash (u16); 8 ValidDataLength (u64); 20 FirstCluster; 24 DataLength (u64) |
| 0xC1 | file name (following secondaries) | 1 GeneralSecondaryFlags; 2 up to 15 UTF-16 characters |

- A file's **entry set** is the file entry, the stream extension and ceil(NameLength / 15) name entries, in consecutive slots of its directory. Other
  secondaries may follow (a vendor's entries; no desktop system writes any): a set of up to 19 entries in all is read with them, a longer one is not read.
  They are not kept: the first time the driver writes the set again it writes the file, stream and name entries only, in a new place because the count
  changed, and clears the old set with its extra entries; clusters that a vendor's entry named stay allocated until a check on a PC frees them, also when
  the file is deleted. (Until 2026-12-11 this section said that they are kept, which the driver never did.)
- **SetChecksum:** over all bytes of the set except bytes 2–3 of the file entry: `sum = (sum >> 1 | sum << 15) + byte` (16-bit).
- **NameHash:** over the up-cased name, each UTF-16 character as its low byte then its high byte, with the same 16-bit formula.
- **Directories** are files with attribute 0x10; their DataLength is a multiple of the cluster size and equals ValidDataLength. The root directory has no entry
  set: its size comes from its FAT chain.
- **Attributes:** 0x01 read-only, 0x02 hidden, 0x04 system, 0x10 directory, 0x20 archive (the FATX values). The driver sets the archive attribute when a
  file's data changes (a write, an overwriting open), as a PC does on exFAT and as its backup tools expect; on a FATX volume it leaves the attributes alone,
  as the stock kernel does there (since 2026-12-11; spec stock/04b §2).
- **Timestamps:** bits 0–4 seconds / 2, 5–10 minute, 11–15 hour, 16–20 day, 21–24 month, 25–31 year − 1980; the 10 ms increment adds 0–199 × 10 ms; a UTC offset
  byte with bit 7 clear means "local time".
  - **Written** (since 2026-12-11): each of a set's three stamps with the offset byte 0x80 (bytes 22–24: offset valid, 0), since the kernel's clock is UTC
    and has no time zone; a PC then shows a console's files in its own zone. Before, the bytes were 0 ("local time of the reader"), and a PC showed them
    shifted by its zone. The 10 ms increments are written 0.
  - **Read:** the three stamps as they are; an offset a PC wrote is not applied, so a PC's local time reads as UTC on the console.

### 1.4 Allocation bitmap and up-case table
- **Bitmap:** bit (c − 2) of the bitmap (byte (c − 2) / 8, bit (c − 2) % 8) is set when cluster c is in use.
- **Up-case table:** u16 values, the up-case of character i at position i; the value 0xFFFF followed by a count n means "the next n characters map to
  themselves". TableChecksum is the 32-bit boot-checksum formula over its bytes.

### 1.5 Partition tables
- **GPT:** sector 0 a protective MBR (an entry of type 0xEE, 0x55AA); sector 1 the header: 0 `EFI PART`; 8 revision; 12 header size (92); 16 header CRC32
  (computed with this field zeroed); 24 its own LBA; 32 the backup header's LBA; 40 first usable LBA; 48 last usable LBA; 56 disk GUID; 72 entry array LBA; 80
  entry count; 84 entry size (128); 88 entry array CRC32. Entry: 0 type GUID; 16 unique GUID; 32 first LBA; 40 last LBA; 48 attributes; 56 UTF-16 name. The
  basic-data type GUID is EBD0A0A2-B9E5-4433-87C0-68B6B72699C7 (stored as A2 A0 D0 EB E5 B9 33 44 87 C0 68 B6 B7 26 99 C7). CRC32 is the standard reflected
  CRC-32 (polynomial 0xEDB88320).
- **MBR:** four 16-byte entries at byte 446: 4 type; 8 first LBA (u32); 12 sector count (u32); 0x55AA at 510.

## 2. Driver design
- **One dispatcher.** The FATX request dispatcher (create, cleanup, close, read/write, information, directories, volume queries, dismount) serves both formats.
  It already defines the behaviour titles rely on; the on-disk details sit behind the volume and directory layers, which have a FATX and an exFAT implementation
  chosen per volume.
- **Neutral entries.** The layers exchange an entry (`HDDFS_ENTRY`: attributes, first cluster, size, FATX-style timestamps, exFAT's entry-set fields and a
  name of up to 255 characters, last so the other fields keep short offsets) so the dispatcher stays unchanged; the FCB holds the same, its name last too.
- **Names: exFAT's own rules on exFAT** (user, 2026-11-14: no FATX limits on exFAT): 1–255 characters, any character from 0x20 up except
  `" * / : < > ? \ |`; FATX volumes keep FATX's (1–42 characters, 0x20–0x7E). The kernel's names are 8-bit, so an exFAT name is shown when all its characters
  are Latin-1 (below 0x100); one with others is skipped when enumerating and not found by lookups (it stays on the disk untouched). No path limit on exFAT
  (FATX's is 250 characters). `FileFsAttributeInformation` reports 255 as the longest name on exFAT.
- **Sizes:** 64-bit (`HDDFS_FCB::FileSizeHigh` holds the high dword). Files of 4 GB or more, such as disc images (spec 16 §4), are read, written, grown, shrunk,
  overwritten, renamed, moved and deleted like any other file; growing past 4 GB is refused only on FATX (STATUS_DISK_FULL), whose sizes are 32-bit. The entry
  set keeps the 64-bit length; a file holds at most 2^32 − 1 clusters. Directories stay below 4 GB.
- **Clusters:** the dispatcher numbers clusters as the format does; the layer maps a cluster to its byte offset. Allocation prefers consecutive clusters; a
  NoFatChain file that cannot grow in place gets its FAT chain written and the flag cleared.

### 2.0a Allocation equals length (2026-11-02)
- **A file's allocation is its DataLength rounded up to clusters**, also for a FAT chain: the driver follows a chain only that far
  (`filesystems::HDDFSFileChain`, `filesystems::HDDFSClusterAtIndex`, and `filesystems::HDDFSFreeChain` with a count). FAT entries past it mean nothing: a PC's
  check frees those clusters and anybody may own them later. Only the root directory, which has no length, ends at its end-of-chain mark
  (`FCB_EXFAT_DISK_ROOT`).
- **No preallocation on exFAT:** an allocation size at create, or FileAllocationInformation above the file size, allocates nothing (it succeeds); clusters come
  with the writes. On FATX both preallocate as the stock driver does. An exFAT entry set cannot hold clusters past its length.
- **Why:** until 2026-11-02 the driver preallocated (Z:\cache*.map files are created with an allocation size) and wrote the entry with the shorter length, then
  trusted the FAT chain past it. A PC check (and our clean-up on 2026-11-01) freed those "unowned" clusters; later allocations gave them out, and freeing or
  extending the cache file through its stale chain freed or took clusters of other files. On the 500 GB disk a game's new cache file and a disc image on F:
  ended up sharing 1282 clusters. Files already on a disk with such tails are safe now: the tail stays marked in the bitmap and is simply unused (a PC check
  reclaims it).
- **Shared state:** all virtual partitions of an exFAT disk share one exFAT state (geometry, up-case table, free count, allocation hint) and one block cache key
  (the exFAT partition), under the FATX layer's lock. The one key matters: with a key per folder volume (the code until 2026-10-30), each kept its own cached
  copy of the allocation bitmap and FAT, and a volume writing back its stale copy of a bitmap sector cleared bits another volume had set. Those clusters were
  later given out again: on a 2 TB disk, directories created on E: and Y: were overwritten by thumbnail files XBMC4Gamers wrote while a downloader used Z:.
  `make test_exfat` covers it (allocations through E: and Y: in turn, then a full volume check).

### 2.0b Allocation writes each changed block once (2026-11-15)
- **Allocating or freeing clusters is a batch** (`filesystems::HDDFSBeginBatch` / `HDDFSEndBatch` in `filesystems/hddfs/volume.cpp`, around
  `HDDFSAllocateClusters`, `HDDFSFreeChain`, `EXFATMakeChain` and the NoFatChain branch of `EXFATFreeFile`): inside it `HDDFSWriteBlockRange` only marks the
  held 4 KB block changed; the end of the batch, or a changed block leaving the held list to make room, writes each changed block once, whole. FATX volumes get
  the same. Outside a batch every write goes straight to the disk as before.
- **The link to the new clusters comes last:** `HDDFSAllocateClusters` writes the link from the file's old last cluster after the batch, one write of its
  own. The batch writes blocks in the order they were mapped, not changed, and the old last cluster's block is usually mapped first; a power cut between
  the two would leave a FATX chain (its length is the chain itself) running into a cluster still marked free, later given to another file. With the link
  last, a power cut leaves at most clusters no file owns, as before batches.
- **Whole blocks are safe:** blocks sit on the disk's 4 KB grid (`HDDFSMapBlock` aligns them), so two blocks never share a sector, and a block holds what the
  disk holds (every change is written; a direct data transfer invalidates the blocks it covers).
- **Why:** before, each cluster cost a 512-byte synchronous write of its bitmap byte, one of its FAT entry and one of the link from the cluster before. Halo 2
  formats its cache partition (X:) at every start, without reading it first, and then creates 80 MB cache files there: on the Modxo console's exFAT disk
  emptying X: took 7.3 s and creating the files about 17 s, a 25 s black screen (about 23,000 one-sector writes). With batches: 9 ms and under 1 s; the game
  reads its controllers 9.4 s after the launch instead of 33 s.

### 2.0c An entry set is written at once, and one with a stale checksum is still read (2026-12-07)
- **Seen on a 1.6:** a title appending to `pacbro.log` when the console hung. Afterwards its folder listed as empty, `DELE pacbro.log` answered "no such
  file" and `RMD` "folder not empty". The folder's directory, read through the debugger, held an in-use set for `pacbro.log` whose checksum (0xB985) was not
  the sum of its slots (0x2D84). Each of a set's slots went to the disk in a write of its own; the file entry, with the checksum of the new length, was
  written, and the stream entry with that length was not. The lookup and the listing skip a set whose checksum fails; the emptiness check counted any file
  entry.
- **Writes:** a set's slots are written in one batch (§2.0b, `EXFATWriteSlots`): each block the set touches goes to the disk once, whole, so a set inside one
  block can no longer be half written. Marking a set deleted is batched the same way.
- **Reads:** a set whose checksum fails is still read when its stream entry and every name entry are in place (`EXFATReadSet`); it is listed, opened and
  deleted as any other, with the length its stream entry holds (the last one written). A set without them stays unreadable.
- **The checksum is put right at once** (since 2026-12-11; before, by the set's next change): reading such a set writes it back with the checksum of what
  it holds. A PC's check (Windows, `fsck.exfat` with repair) deletes a set whose checksum fails, and with it a file the console shows and reads. What the
  set holds is sound either way round: a file entry written without its stream entry leaves the old length, whose clusters the file had; a stream entry
  written without its file entry names clusters that were allocated before it was written (§2.0d).
- **The emptiness check** counts only sets the listing shows, so the two cannot disagree: a set that cannot be read no longer keeps its folder from being
  deleted (its clusters stay allocated until a PC's check frees them).
- **Checked by** `test_exfat`: `E:\XkTorn\stuck.torn` (`tests/exfat.py` gives a `*.torn` file the checksum of 99 bytes more, as the 1.6's disk had it) is
  listed, read, deleted, and then its folder; `E:\XkTornKept\kept.torn`, a set of the same kind, is only read, and the checker and `fsck.exfat` then
  find the volume consistent, that set's checksum included.

### 2.1 Volume handle (cache formatting, storage spec §5)
- **Cluster size:** a folder partition shows the FATX cluster size of its last format (the header's sectors per cluster, 8 to 128: 4 to 64 KB), 16 KB until it
  has been formatted. Titles choose it: Halo 2 formats Z: with 64 KB clusters and then checks that the volume it mounts has that cluster size and only its root
  directory in use; with 16 KB units it took the disk for a damaged one and sent the console to the dashboard's "requires service" screen (error 2, invalid hard
  disk). Fixed 2026-10-21.
- **Reads** of a folder partition's volume handle return a freshly formatted FATX volume of the reported size: the header (signature, the serial of the last
  format or the volume's own, the cluster size above, root cluster 1), the allocation table with entries 0 and 1 set (2-byte entries below 0xFFF0 clusters, else
  4-byte), one root cluster of 0xFF, zeros elsewhere.
- **A FATX header written at offset 0** of X, Y or Z empties the folder (every entry set below it is deleted and its clusters freed) and keeps the header's
  serial and cluster size for later mounts. Refused (STATUS_ACCESS_DENIED) while a file on that partition is open, and always on E, C and F.
- **Other writes** inside the metadata area (up to the end of the first root cluster) are accepted and dropped; writes past it are refused.
- **Size reported (FileFsSizeInformation):** X/Y/Z report what a FATX mount of a 750 MB volume with that cluster size reports: (750 MB − 4 KB header − the
  allocation table rounded to 4 KB) / cluster size clusters (11 999 at 64 KB, 47 993 at 16 KB), and as free that count less one (the root directory) less the
  folder's contents rounded up to the cluster size; never more than the exFAT volume's real free space. The exFAT folder's own directory clusters are not
  counted.
- **Usage:** X/Y/Z count their folder's clusters at mount and on each allocation and free; an allocation that would take a folder past 750 MB fails with
  STATUS_DISK_FULL, as a full FATX partition would.
- **Differences from the storage spec, for now:** the folder is emptied in place, synchronously (no trash folder, no background delete). The recorded serial
  and cluster size are kept in memory across quick reboots (title to title) and in `C:\OXOS\cache\oxos_cache_partitions.cache` across a power-off (spec 05
  §5): written after the format once the driver's lock is released (the file is on C:, a folder of the same volume), read by the boot-only
  `filesystems::ReadCachePartitions` at a cold boot. `make test_exfat` checks it with two boots: the self-tests format X:, then the release kernel cold-boots
  the disk they left and the kernel test title finds X:'s serial and cluster size (`boot_test.py --kept-cache-format`).

### 2.0d The order of the writes: what a power cut may leave (2026-12-10)
A file operation is several writes, and the console can lose power (or be reset) between any two of them. The driver orders them so that every state in
between is one of two that lose nothing: clusters marked used that no file owns (a leak, which a check on a PC reclaims), or one file under two names. It is never
an entry that names free clusters (the next file written would take them: two files in the same clusters), nor a file without an entry. FATX and exFAT share
the code (`filesystems/hddfs/`), so the rules hold for both.

| Operation | Order of the writes | A cut leaves at worst |
|---|---|---|
| Growing a file | the new clusters allocated and chained, the link from the old last cluster (§2.0b), then the entry | a leak |
| Shrinking, truncating, an overwriting open (`HDDFSSetFileSize`) | the entry with the new size (and no first cluster when nothing is kept), then the chain's new end mark, then the clusters freed | a leak |
| A rename whose name needs another number of exFAT name entries (`EXFATFlushFcb`) | the new entry set in a free place, then the old set cleared; a folder with no room keeps the old set | two names |
| A move to another folder (`HDDFSRename`) | an empty entry under the new name, the file's own entry over it, then the old entry cleared | an empty file beside the old one, then two names |
| A rename or move onto an existing file, with replace (`HDDFSRename`) | the file's own entry over the replaced file's, then the old entry cleared, then the replaced file's clusters freed | two names, then a leak |
| A FATX folder that needs another cluster (`FATXMapDirent`) | the cluster allocated, filled with end markers, then linked into the folder's chain | a leak |
| Emptying a cache folder (`EXFATWalk` with Delete) | each entry set cleared, then its clusters freed | a leak |

Until 2026-12-10 the shrinking paths freed the clusters first, the rename cleared the old set first, the move wrote the first cluster without the length and
cleared the old entry before the length, and the FATX folder linked its new cluster before filling it; until 2026-12-12 a rename with replace deleted the
replaced file first (for two writes no file had its name, so a title that saves to a new file and renames it over the old save found no save after a cut
there); each left a state the table excludes. Not covered by these rules: a single write request is taken as whole (a torn 4 KB block is not modelled). A file left under two names is whole under both, but the two entries
share its clusters: deleting one of them frees clusters the other still names, so the pair should be checked on a PC (its check keeps one name and empties
the other); the driver has no repair of its own. Tests: §3's host unit tests cut the power after every write of each operation and class the volume left
(`tests/unit/test_hddfs_exfat.cpp`, `test_hddfs_fatx.cpp`), and `make test_power_cut` kills xemu at random moments inside the same operations and checks
the disk with `tests/exfat.py`, `tests/fatx.py` and `fsck.exfat`.

### 2.0e An entry set's clusters are checked before they are used (2026-12-10)
A set's stream entry names a first cluster and a length, and for a file without a FAT chain the driver computes every cluster from those two numbers alone.
Read from a damaged directory they can point anywhere, so `EXFATSetAllocation` (`filesystems/hddfs/directory_exfat.cpp`) checks them wherever a set
becomes an entry or a file control block:
- a length of 0 owns no cluster, whatever first cluster the set names (a set left by an interrupted move could name one);
- the first cluster must be inside the cluster heap, the cluster count the length needs must not exceed the heap's, and a run without a FAT chain must
  end inside the heap.

A set that fails is damage: the file is not listed, cannot be opened, and nothing is freed through it, so a delete, an overwrite or a cache-folder format
never clears "bitmap bits" beyond the bitmap or writes "FAT entries" beyond the FAT (which were other files' data, the up-case table and the root
directory before this check). The set itself stays on the disk for a PC's check to deal with; it does not keep its folder from being deleted. A folder
whose set has a length of 0 and no cluster (allowed by the format) gets its first cluster recorded when it first grows.
Tests: §3's host unit tests with a first cluster and with a length outside the heap, each deleted and overwritten, compare every byte written with what
the operation may touch.


### 2.0f Counts and walks on a damaged volume (2026-12-11)
- **A cluster is counted free once.** A free (a chain's, or a consecutive run's) first tests the cluster: one that is free already (two entry sets name
  it, or a chain runs into free space) ends the chain and is not counted again. A count above what the bitmap holds promised clusters that did not exist.
- **The allocation scan looks at each cluster once.** With every cluster looked at and too few found, the count is set to 0, what was taken is given back
  and the request is STATUS_DISK_FULL; the scan used to go round for ever, holding the file system's lock (FATX the same).
- **A directory ends at 256 MB** (the exFAT specification's limit): a slot past it is past the directory's end (`EXFATMapSlot`), and a directory does not
  grow past it. This ends the mount's scan of a root whose chain loops without an end mark, and the walk of a directory whose length is damaged.

### 2.0g The volume's dirty flag (2026-12-11)
VolumeDirty is bit 1 of the boot sector's VolumeFlags (§1.1), which the boot region's checksum leaves out. The exFAT specification asks that it be set
before the file system's metadata is changed and cleared afterwards: after a power cut a PC then knows the volume was in use (Windows offers to check
it, Linux logs a warning). Until 2026-12-11 the driver never wrote it, and after a cut nothing said that the volume might hold leaked clusters (§2.0d).

| When | What the driver does |
|---|---|
| The volume is mounted | keeps the boot sector (512 bytes) with its flags. Found dirty and not by this console (below): a line in the debug log, nothing else |
| The first change of the volume's metadata since it was clean (every write of a FAT, bitmap or directory block goes through `EXFATNoteChange`) | sets the flag in the kept sector and writes that sector, before the change itself. One sector write; later changes write nothing more |
| An orderly end: the kernel's power-off (the power button, `HalInitiateShutdown`), a reset or power cycle the kernel makes, and the hand-over to a kernel from the disk | when no file system request is in progress: clears the flag in the kept sector and writes it, before the disk's cache is flushed |
| A power cut, a fatal error, a reset that does not go through the kernel's flush | nothing: the flag stays set, which is its purpose |

- **Whose flag it is.** A quick reboot starts the driver again, which then finds the flag set by the title before. `EXFATDirtyIsOurs` (kept across quick
  reboots) says that this console set it since its cold boot: only then is it cleared at the end. A flag found set at a cold boot was left by a power cut
  or by a PC: the driver neither clears it nor writes the sector at all, and it stays until a check on a PC clears it.
- **Between the first change and the end the flag stays set**, also while the console sits idle: a power cut then marks a volume dirty that holds
  nothing unfinished. Clearing it after some idle time would need a thread or a timer of the driver's own and was left out.
- **What does not change:** data writes into a file's existing clusters do not set the flag (they change no metadata). FATX has no such flag.
- **Cost:** the kept sector is 512 bytes of the disk's pool block; one sector write at the first change of a console's run and one at its end.
- **Tests.** Host (§3): the flag is clear after the mount and after reads, set by the first change, written once, cleared by the orderly end and set again
  by the next change; a volume found dirty stays dirty and its sector is not written; the flag this console set is still cleared after the driver
  started again. xemu (`make test_power_cut`): the flag is set on the disk after every power cut, and clear, with the volume consistent and nothing
  leaked, after a reset and after a power-off that the kernel makes while the test extension is changing files.

### 2.0h The end of a file that was never written (2026-12-11)
A stream entry has two lengths (§1.3): DataLength, the file's size, and ValidDataLength, how much of it was written. A PC program that sets a file's size and
fills it later (a download, a copy that was interrupted) leaves ValidDataLength below DataLength: the clusters behind hold whatever was there before, and the
exFAT specification has every reader return zeros for them. Until 2026-12-11 the driver read only DataLength, returned those clusters' content, and wrote
ValidDataLength = DataLength with every entry set, so that after a rename on the console a PC showed the old content too.

| When | What the driver does |
|---|---|
| An entry set is read | keeps DataLength − ValidDataLength with the file (`EXFATUnwritten`; 0 when ValidDataLength is not below DataLength, and for folders) |
| A read | what lies past the written part is zeros in the caller's buffer, whatever the transfer brought (`HDDFSTransfer`; scatter reads too) |
| The entry set is written again with the data unchanged (a rename, a move, new times or attributes) | ValidDataLength = DataLength − the kept count: as it was |
| The console writes to the file or changes its size | the whole file counts as written from then on: the count is 0, and the next entry set says ValidDataLength = DataLength |

- **What the console adds counts as written at once.** A file the console makes longer (a write past its end, a new end of file) gets ValidDataLength =
  DataLength in the entry set that goes to the disk before the data (§2.0d), as before. The specification's other way, raising ValidDataLength only once the
  data is on the disk, needs the entry set written a second time after every write that grows a file; without that second write a power cut would turn
  everything appended since the set was last written into zeros. As it is, a cut leaves the file with its length and with the data that reached the disk, as
  on FATX.
- **No zeros are written to the disk.** A write into a file whose end was never written makes all of it count as written, and what the console did not
  write then reads as its clusters hold, as the same place in a FATX file does. Writing zeros there would stall a write far into a large file for as long
  as they take, and an exact account of the written part through every write and size change took twice the resident code (384 bytes against 192), for
  files that only a PC leaves and that the console then writes into.
- **Cost:** 8 bytes in each open file's record and 192 bytes of resident code.
- **Tests.** Host (§3): the unwritten end reads as zeros (through the block cache and straight from the disk) and a read changes nothing on the disk; a
  rename keeps ValidDataLength, with the set in place and moved; a write and a size change make ValidDataLength = DataLength; a file the console grows
  has ValidDataLength = DataLength on the disk while its handle is still open. xemu (`make test_exfat`): `E:\XkPartly.partly`, built with 100 of its
  3 000 bytes written, reads as 100 bytes and zeros in the kernel, is renamed there, and its entry set on the disk afterwards still says 100 of 3 000.

### 2.0i The boot sector's fields are checked, and volumes past 16 TiB (2026-12-12)
A boot region whose checksum is right can still hold fields that do not agree: a formatter's bug, or a disk made to harm. The mount used them as they were,
so the FAT's reads and writes could land in the boot regions or in files. And a volume larger than 16 TiB, which a disk of 18 TB or more gives, mounted
and lost data: the file system cache (spec/stock/16, the cache) numbered its 4 KB blocks in 32 bits, as the stock kernel does, and 32 bits of 4 KB blocks
end at 16 TiB. A block past it took the number of the block 16 TiB lower: it was read from there, and two blocks 16 TiB apart shared one cache buffer.
The folders, the FAT, the bitmap and every partial-sector file transfer go through the cache, so a folder stored past 16 TiB lost its files.

**The mount refuses** (STATUS_UNRECOGNIZED_VOLUME, as for the checks it made already: the shifts, the FAT count, a heap inside the partition and on a 4 KB
boundary, a valid root cluster) a boot sector that fails one of these, the checks Linux's driver and `fsck.exfat` make:

| Field (§1.1) | Must be |
|---|---|
| FileSystemRevision | major version 1 |
| Bytes 11–63 | zero (a FAT volume's parameters are there: a FAT volume under the name "EXFAT" is not taken for one) |
| FatOffset | 24 or more: after the main and the backup boot regions |
| FatLength | at least (ClusterCount + 2) × 4 bytes: an entry for every cluster |
| ClusterHeapOffset | at least FatOffset + NumberOfFats × FatLength: the heap after the FATs |
| ClusterCount | at most 0xFFFFFFF5: the values above it are a FAT entry's marks (bad cluster, end of chain) |

**Large volumes:** the cache numbers blocks in 64 bits (its element is 24 bytes, the stock kernel's 20; nothing outside the cache reads it), and the FAT's
byte offset is 64 bits (a second FAT on a large volume may start past 4 GB). The IDE driver already sent 48-bit sector numbers, and the formatter takes up to
0xFFFFFFF5 clusters (512 TiB with its 128 KB clusters). No size limit is added: a volume of any size the format allows mounts.

- **Cost:** 264 bytes of resident code (about 160 for the checks and the 64-bit FAT offset, about 100 for the 64-bit block numbers) and 4 bytes of
  pool per cache page; the pages a title gets are unchanged (16 212).
- **Tests.** Host (§3): each check, with the field changed alone and the checksum made to match, leaves the volume unmounted; on a 20 TiB disk (sparse), a
  file whose cluster is past 16 TiB reads and writes a few bytes there and not 16 TiB lower, and a folder given clusters past 16 TiB keeps its file after the
  disk is put back in. Each failed before the change. xemu (`make test_exfat_large`): `test_exfat`'s run on a 20 TiB disk whose root, folders and files
  `tests/exfat.py --data-past 16T` puts 16 TiB into the volume, so the dashboard's files and everything the self-tests read and write lie past 16 TiB, at
  disk sectors past 32 bits, with FAT entries past 4 GB into the FAT; `tests/exfat.py`'s checker reads the volume afterwards (the host's `fsck.exfat` is
  skipped: a copy of the volume would be larger than a file on ext4 can be).

## 3. Tests
- `tests/exfat.py` builds GPT disks with an exFAT volume from host folders (the writer) and checks a volume completely (the checker: boot checksums, entry-set
  checksums, name hashes, FAT chains, the bitmap against every allocation, free count).
- `make test_exfat` boots the self-test BIOS on such a disk and checks what the kernel reads and writes, then runs the checker on the disk afterwards. The
  kernel side includes a title-style format of X: (a file created first, then the header, table and root writes and a dismount, with 64 KB clusters as Halo 2
  uses): X: must be empty afterwards and report 11 998 of 11 999 units of 64 KB free and the new serial, and E: must refuse the same format. It also grows
  `E:\XkStale.stale`, which the image builder gives a FAT chain running two clusters past its length into clusters free in the bitmap (the driver must allocate
  3 new clusters, not reuse the stale ones), and creates `E:\XkPre.bin` with a 256 KB allocation size (nothing may be allocated past its 100 bytes). The checker
  then finds any cluster used but free, or marked but unowned.
- Host unit tests (`tests/unit/test_hddfs_exfat.cpp`, `tests/unit/README.md`): the driver on a disk in memory that the kernel's formatter made. Create,
  write, append, delete, overwrite, truncate, rename, move, replace and a move that replaces, each with the power cut after every one of its writes and the
  volume checked (and given to `fsck.exfat`; a replaced name must name the file it had or the renamed one); a rename to an empty name, refused with
  STATUS_INVALID_PARAMETER as on the stock kernel; contiguous files as a PC writes them; entry sets with a first cluster or a length outside the cluster heap.
