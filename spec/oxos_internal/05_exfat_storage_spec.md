# exFAT storage for OXOS: design spec

Status: implemented, except memory units (the plan's last phase); the driver is `07_exfat_driver.md`. This is the design it follows. Companion plan:
`06_exfat_storage_plan.md`. The title behaviour below was traced with OXOS's kernel call tracer (Halo,
2026-10-18, §8).

## 1. Goal
A hard disk that any PC can format, read and write over USB: one **exFAT** volume holding everything, with the Xbox's fixed partitions presented to titles as
**folders**. No FATX tools, no FTP, no 2 TB / 4 GB limits. Titles keep using the same kernel calls and see the same devices as on a retail disk.

Memory units come last (§9). Out of scope: changing what titles do.

## 2. Disk layout
- **Partition table: GPT and MBR** (decided). GPT is the layout OXOS documents and its tools create: 64-bit sector numbers, so no partition-table size limit,
  and a backup table at the end of the disk. MBR is read as well, so a disk or USB stick formatted with a PC's default settings works without repartitioning
  (MBR is limited to 2 TiB with 512-byte sectors). Reading MBR adds one sector check and four 16-byte entries.
- **The OXOS volume:** the first GPT entry whose boot sector says exFAT (`EXFAT   ` at byte 3), whatever its type GUID (PC tools write "basic data",
  EBD0A0A2-B9E5-4433-87C0-68B6B72699C7; Linux tools may leave "Linux filesystem"; 2026-11-24, before which only basic data was read). With MBR: the first entry
  of any type holding exFAT (0x07 from Windows, 0x83 from Linux tools); only a 0x07 entry marks a disk without an exFAT volume as a PC disk (recognition rule 3
  below).
- **Reading GPT** (once, at boot):
  1. sector 0 must hold a protective MBR (an entry of type 0xEE) and the 0x55AA signature;
  2. sector 1 holds the header: signature `EFI PART`, revision, header size, header CRC32, its own sector number, the backup header's sector number, first and
     last usable sectors, disk GUID, the entry array's first sector, entry count and entry size (128), entry-array CRC32;
  3. check the header CRC32 (computed with its CRC field zeroed) and the entry-array CRC32 (usually 128 entries of 128 bytes = 32 sectors); entries hold the
     type GUID, a unique GUID, the first and last sector (64-bit), attributes and a UTF-16 name;
  4. if the primary header or its array fails a check, use the backup header (normally the last sector of the disk) and its array;
  5. if both arrays fail their CRC (2026-11-02), use a header that checks out with its array unchecked, provided a partition it names starts with
     an exFAT boot sector (whose own checksum the mount checks). The case seen: a kernel that took the disk for FATX wrote its refurbishment record into sector
     3, inside the primary array, and the tool that partitioned the disk had placed the backup array one sector after where its header says. The serial log then
     says "GPT entry array at header N fails its CRC; using it". Otherwise the disk is not used as an OXOS disk (rule 3 below).
  OXOS never rewrites the table; partitioning is done on a PC or by our host tool.
- **Cost on the Xbox:** the table is read and checked once at boot (about 33 sectors and two CRC32 passes over 16 KB). After that a partition is only a 64-bit
  starting sector added to each request; the kernel already carries 64-bit offsets (NtReadFile/NtWriteFile byte offsets, file sizes) and sector sizes are powers
  of two, so there are shifts, not divisions. Disks above 128 GiB need 48-bit LBA commands (spec 04), whatever the layout.
- **Recognition:** at boot the IDE driver reads sector 0. Order:
  1. a retail or PARTINFO FATX disk (stock spec 04 table, or oz_paulb's `****PARTINFO****` in sector 0 / near the end, EvoX spec 03 §3) →
     today's FATX path, unchanged;
  2. GPT (protective MBR) or MBR with an exFAT OXOS volume → the exFAT layout below;
  2a. no partition table, exFAT on the whole disk (sector 0 says `EXFAT   `, as a PC formats a bare disk) → the
     exFAT layout too, when the volume's FAT starts at sector 2048 or later (FatOffset, boot sector byte 80;
     mkfs.exfat places it at 2048) and the volume fits the disk. Sectors 24 to FatOffset-1 are unused by exFAT
     (after the two 12-sector boot regions), so the reserved-area copy (§4, sectors 1024–2047) lives there. With
     an earlier FAT the disk is not used as an exFAT disk. Sector 3 of such a disk is in exFAT's main boot region
     but is also where a kernel that takes the disk for a FATX disk (stock, or an OXOS without rule 2a)
     writes its refurbishment record (Partition0 offset 0x600), which breaks the main region's checksum. So the
     volume is mounted from the backup boot region (sectors 12–23) when the main one fails its checksum; the disk
     is then repaired by copying the backup's 12 sectors over the main region, as `fsck.exfat` does (the backup
     itself is never written, so an interrupted repair is simply repeated at the next mount; a failed repair still
     mounts from the backup);
  3. a PC partition table (a protective MBR, or an MBR entry of type 0x07) without a usable exFAT volume (2026-11-02) → **no partitions, all writes refused**
     (STATUS_MEDIA_WRITE_PROTECTED): no dashboard is found, so fatal error 14. Such a disk is never taken for a FATX disk: the FATX layout's fixed partitions
     and the refurb record (sector 3) would write into the PC's data;
  4. anything else → the FATX path (fatal error for an unusable disk).
- **Layout reads at boot are retried** (three tries, 10 ms apart), so one failed read at power-on does not change the layout. And the power-cycle count (the
  refurb record, written at each cold boot) is only written on an exFAT disk (to the reserved-area copy) or on a FATX disk whose C: or E: starts with a FATX
  header: a disk whose layout could not be read keeps sector 3 untouched.
- **Folders** at the root of the exFAT volume, created at boot when missing:

  | Folder | Xbox device | Retail letter | Notes |
  |---|---|---|---|
  | `/E` | `\Device\Harddisk0\Partition1` | E: | saves (UDATA), title data (TDATA), apps |
  | `/C` | `\Device\Harddisk0\Partition2` | C: | dashboard |
  | `/X`, `/Y`, `/Z` | Partition3, 4, 5 | X:, Y:, Z: | title cache partitions (§5) |
  | `/F` | Partition6 | F: | games and apps: the rest of the disk (§2.1) |
  | `/C/OXOS` | in Partition2 | `C:\OXOS` | OXOS's own files (settings, logs, caches, extensions): always addressed as titles would, `C:\OXOS`, so the same paths work on FATX and exFAT; never a folder at the root |

  Folder names are matched case-insensitively. A user can copy a title's folder to `/F/Titles/Halo` from a PC and launch it from a dashboard as
  `F:\Titles\Halo\default.xbe`.

### 2.1 F: is the only extra drive (decided)
On FATX disks the extended partitions (F:, G:, ...) exist because each partition has a size limit. On one exFAT volume every folder shares the
same free space, so a single F: already offers the whole disk:
- **F:** (Partition6) is the `/F` folder and reports the volume's full free space (§6). It is a folder, not the volume root, so dashboards don't see the system
  folders (`/E`, `/C`, `/X`–`/Z`) as part of F:.
- **G: and up** (Partition7+) are not created on an exFAT disk; opening them fails as for a missing partition.
  Dashboards that offer G: simply don't list it.

## 3. Devices titles see
- `\Device\Harddisk0\Partition0` (the whole disk) and `\Device\Harddisk0\Partition1…N` exist as on a retail disk.
- Each `PartitionN` (N ≥ 1) is a **virtual partition**: a device whose file system is the exFAT driver rooted at that partition's folder. Opening
  `\Device\Harddisk0\Partition1\TDATA\4d530004` opens `/E/TDATA/4d530004`.
- Symbolic links (`\??\T:`, `\??\U:`, `\??\Z:`, `\??\D:` …) work unchanged: they point at those device paths.
- **File names follow exFAT's rules, not FATX's** (user, 2026-11-14: no FATX limits on exFAT): up to 255 characters, any character from 0x20 up but
  `" * / : < > ? \ |`, case-insensitive, case-preserving, for titles, the dashboard and extensions alike. ANSI names are stored as UTF-16 (Latin-1 mapping); a
  name with characters beyond Latin-1 (written from a PC) cannot be shown through the kernel's 8-bit names and stays hidden (spec 07 §2).
- **Timestamps:** exFAT keeps 10 ms resolution and a UTC offset; the driver converts to and from the FATX/NT times the kernel APIs return, writes its own
  stamps as UTC, and does not apply the offset of a stamp a PC wrote.
- **File sizes:** up to the exFAT limit; the APIs already carry 64-bit sizes and offsets.

### 3.1 The file system's name (2026-11-27)
`NtQueryVolumeInformationFile(FileFsAttributeInformation)` on a hard-disk volume answers {attributes 2 (case-preserved names), the longest name (42 on
FATX, 255 on exFAT), the name's length, the name}. The name is `FATX` on a FATX disk and `exFAT` (5 characters) on an exFAT disk, so titles and SDKs see
the real file system (user, 2026-11-27). A buffer too small for the name gets the 12-byte fixed part and STATUS_BUFFER_OVERFLOW (0x80000005).
- **Override:** `[compatibility] show_exfat_as_fatx = yes` (`[storage]` until 2026-12-09, user) in `C:\OXOS\oxos_settings.ini` makes an exFAT disk answer
  `FATX`, as a retail disk does, for a title that refuses anything else. Default `no`. Read at a cold boot by the kernel settings module (spec 43) with the
  other cold-boot switches; not in safe mode, where the default holds.

## 4. The whole-disk device (Partition0)
Titles open `\Device\Harddisk0\partition0` raw to keep the cache database (traced: one 512-byte read and one write at byte offset 0x800, sector 4, §8). On an
exFAT disk the real sector 4 belongs to the partition table, so:
- byte offsets **0 to 0x7FFFF** (the retail reserved area before X: at sector 0x400) are kept in **disk sectors 1024–2047**, between the partition table and the
  exFAT partition, which must therefore start at sector 2048 or later (the usual 1 MiB alignment), or leave those sectors unused: a partition that starts
  earlier is used when its two 12-sector boot regions end by sector 1024 and its FAT starts at disk sector 2048 or later (partition start + FatOffset, boot
  sector byte 80). Sectors 24 to FatOffset-1 of an exFAT volume are unused, so the copy lives there. Seen 2026-11-24: Ubuntu's Disks app put the partition at
  sector 34 and mkfs.exfat its FAT at 2014 sectors into it (disk sector 2048), its cluster heap on a 4 KB disk boundary too. The file system reads and writes
  clusters in 4 KB blocks of the volume device, so that device starts on the 4 KB disk boundary at or before the partition (sector 32 for one at 34) and the
  volume's offsets are taken from there (`storage::EXFATVolumeBias`); a volume whose cluster heap is still not on a 4 KB boundary is not mounted. Any other disk
  whose partition starts earlier is not used as an exFAT disk;
- other raw reads and writes of Partition0 fail with STATUS_INVALID_PARAMETER;
- geometry and partition-info queries describe a disk of the real size.
The kernel's own uses of the reserved area (for example the refurb record in sector 3) go through Partition0 by name and see the same sectors. tests/exfat.py
copies a FATX disk's reserved area there when it converts a disk. (Kept outside the file system so the disk driver needs no file I/O; a PC that repartitions the
disk may lose it, which costs only the cache database and the power-cycle count.)

## 5. Cache partitions and title formatting
A title formats its cache partition itself, through kernel calls (traced, §8). On a virtual partition the kernel recognises that sequence and turns it into
"empty the folder":
1. **Raw open** of `\Device\Harddisk0\PartitionN` (no file name, exclusive share access) → succeeds; the handle is a raw-volume handle on the virtual partition.
2. **IOCTL 0x70000** (geometry) and **IOCTL 0x74004** (partition information) → describe the virtual partition at its retail size (X/Y/Z: 0x177000 sectors = 750
   MB; others as reported in §6), 512-byte sectors.
3. **Raw write at offset 0** whose data starts with `FATX` → **format**: record the header (signature, serial number at +4, sectors per cluster at +8, root
   cluster at +12) as the partition's current header, and empty the folder (as built: emptied in place, synchronously, spec 07; the design first had it renamed
   to a trash folder in `C:\OXOS` and deleted in the background).
4. **Raw writes after it** inside the metadata area (the allocation table and the root directory: up to the end of the first root cluster, 0x1D000 bytes for a
   750 MB partition with 16 KB clusters) → accepted and dropped.
5. **FSCTL 0x90020** (dismount) → succeeds; open file handles on the partition are invalidated as for a FATX dismount.
6. The next open of the partition mounts the (empty) folder.
- **Raw reads** of a virtual partition: offset 0 returns the recorded header (or a generated one with a fixed serial if none was written); the rest of the
  metadata area returns what a freshly formatted FATX volume holds; beyond it, zeros. (Not seen in the trace; defined so a title that verifies its format gets
  consistent data.)
- **Any other raw write** (outside the metadata area, or not starting with `FATX` at offset 0) fails with STATUS_ACCESS_DENIED and is logged.
- The recorded header (its serial and cluster size, for X, Y and Z) lives in `C:\OXOS\cache\oxos_cache_partitions.cache` (exFAT: `/C/OXOS/cache/`), a
  binary file the kernel writes after each such format and reads at a cold boot, so it survives a power-off (user, 2026-11-14: a cache file next to the
  extension loader's, not an ini file: nobody edits it). Its layout: `XOCP` magic, version 1, then the 7 serials and the 7 sectors-per-cluster values by
  partition number (64 bytes).

## 6. Size and free-space reporting
Every virtual partition shares the one exFAT volume, so each reports its own size and free space (decided):

| Partitions | Reported free space | Reported total size |
|---|---|---|
| **E:, C:** (Partition1, 2: legacy, present on every retail disk) | the volume's real free space, **capped at 2 TB** | the volume's size, **capped at 2 TB** |
| **X:, Y:, Z:** (Partition3–5: legacy cache drives) | retail size minus the folder's used space | the **retail 750 MB** (0x177000 sectors), always |
| **F:** (Partition6: added by modders, never on retail disks; the only extra drive, §2.1) | the volume's real free space, **no cap** | the volume's size |

- **Why the cap on E: and C::** games and the stock dashboard look at these and were only ever tested with a few GB; free space kept in 32-bit variables wraps
  around. At 2 TB, counts in 16 KB blocks or clusters (128 M) still fit in 31 bits; code that counts bytes in 32 bits wraps at 4 GB, which only a cap below 4 GB
  would avoid. The cap is fixed in the driver (a constant in `EXFATVolumeSize`, `volume_exfat.cpp`), not a setting; it is lowered there if a title or the
  stock dashboard is found to need a lower one.
- **Why X/Y/Z stay at retail size:** a title sizes the FATX allocation table it writes from the partition size it is given (§5); a 2 TB cache drive would mean
  about 512 MB of table writes, and titles expect a 750 MB cache.
- **Why no cap on F::** titles never use it; dashboards and homebrew that do already handle large disks.
- **Cluster size reported:** 16 KB (retail FATX), whatever the exFAT cluster size; sizes are rounded to it. X/Y/Z report the cluster size of their last format
  instead (titles choose it: Halo 2 uses 64 KB and checks it), with the cluster count and free space a FATX mount of that format shows (driver spec 07 §2.1).
- Usage per folder is computed at mount (a directory walk) and kept up to date on writes.

## 7. What stays FATX
- **FATX hard disks**: retail and PARTINFO disks keep the current driver, so a disk can move between OXOS and other BIOSes.
- **FATX memory units** keep working; exFAT ones are added in §9.

## 8. Trace evidence (Halo, OXOS trace build, fresh disk, 2026-10-18)
The calls of the title's start-up, in order (handles and buffers omitted):

| # | Call | Target / arguments | Result |
|---|---|---|---|
| 10 | NtOpenFile | `\Device\Harddisk0\partition1\` | ok; volume query |
| 13 | IoCreateSymbolicLink | `\??\D:` (the disc) | ok |
| 14–19 | NtCreateFile ×2, link | `…partition1\TDATA`, `…TDATA\4d530004`, then `\??\T:` | ok |
| 20–189 | NtCreateFile, writes | `…partition1\UDATA`, `…UDATA\4d530004`, TitleMeta.xbx, TitleImage.xbx, SaveImage.xbx; `\??\U:` | ok |
| 190–193 | NtOpenFile, NtReadFile, NtWriteFile | `\Device\Harddisk0\partition0`: read 0x200 at 0x800, write 0x200 at 0x800 | ok |
| 196 | NtOpenFile | `\Device\Harddisk0\Partition5`, no file name, share 0 | ok |
| 197–198 | NtDeviceIoControlFile | 0x70000 (geometry), 0x74004 (partition info) | ok |
| 200 | NtWriteFile | 0x1000 at 0, data begins `FATX` | ok |
| 201–224 | NtWriteFile ×24 | 0x1000 each at 0x1000–0x18000: allocation table (first entries 0xFFFFFFF8, then zeros) | ok |
| 225–228 | NtWriteFile ×4 | 0x1000 each at 0x19000–0x1C000, filled with 0xFF (empty root directory) | ok |
| 229 | NtFsControlFile | 0x90020 (dismount) | ok |
| 231–234 | NtOpenFile, volume query, link | `\Device\Harddisk0\Partition5\`, then `\??\Z:` | ok |
| 288+ | NtOpenFile / NtCreateFile | `z:\cache000.map` … `z:\cache019.map` | not found, then created |

Resulting data on the disk image: sector 4 of the disk holds the dwords 0x97315286, 2, 0x4D530004 (Halo's title ID), 2, 1, then zeros (before Halo ran, its
first dword was 0x00000202); Partition5 starts with `FATX`, serial 0xB4D06030, 32 sectors per cluster (16 KB), root cluster 1. The record's field meanings
(beyond the title ID) are not needed: the kernel only has to store the bytes.

## 9. Memory units (last phase; not traced yet)
Goal: a memory unit, or a USB stick used as one through a controller-port adapter, formatted exFAT on a PC so saves can be copied directly.

What is expected, to confirm with the tracer before this phase (an xemu memory-unit image, a title saving to it, and the dashboard's memory-unit screen):
- The USB stack and the memory-unit driver are XDK library code linked into each title, not kernel code: they find the unit, create its device and do the block
  I/O, then the kernel mounts a file system on that device. The file system is therefore the kernel's choice.
- The dashboard (and possibly titles) format a memory unit by writing FATX structures raw, like the cache partitions in §5.
- The unit's name (set in the dashboard) is kept in the FATX header area and read and written raw.

Design, once confirmed (user, 2026-11-15): **everything about a memory unit is on the unit itself**; nothing is kept on the console's hard disk.
- **Standard memory units (FATX):** unchanged, with today's FATX driver: an old unit with its saves keeps working, and units stay usable on other consoles.
- **USB sticks as memory units:** a stick formatted on a PC as **exFAT, FAT32 or FAT16** (no partition table, or MBR/GPT with one partition) is shown to
  titles as a memory unit **rooted at its `/OXOS` folder**: inside it the unit's usual folders, `/OXOS/UDATA` (saves), `/OXOS/TDATA` and anything else a
  memory unit holds. The rest of the stick is untouched and unseen by the console, so the stick can carry other files. (A `/OXOS` folder at a stick's root is
  the stick's own: the rule that OXOS keeps no folder at a hard disk's root is about the hard disk, spec 30.)
- **The unit's description: `/OXOS/oxos_memory_unit.ini`** on the stick, plain text, written by OXOS when the stick is first used as a unit, renamed or
  formatted, and editable on a PC. Titles never see it (the driver leaves it out of the unit's listing).

  ```ini
  ; the name the dashboard shows and edits (on a FATX unit it is in the unit's header)
  name = Koos's MU
  ; the FATX serial titles see, kept when the stick is edited on a PC
  serial = 1A2B3C4D
  ; the size titles are told, in MB (an official unit is 8 MB; capped so old titles' free-space arithmetic is safe)
  size_mb = 1024
  ```

  Missing (a new stick, or deleted on a PC): written again with defaults: the volume label as the name, the volume's serial, the default size.
- **What titles see:** FATX name rules as on the hard disk (§3); size and free space in the units titles expect (16 KB blocks), within `size_mb`; a FATX
  header generated from the ini when a title reads the unit raw.
- **Formatting from the dashboard:** a FATX format written raw empties `/OXOS/UDATA`, `/OXOS/TDATA` and the unit's other folders (as for the cache partitions,
  §5), keeps the ini and its name, and leaves the rest of the stick alone; other raw writes are refused and logged.
- **The file systems:** exFAT has a driver (spec 07); FAT32 and FAT16 need one (close to FATX, which FAT inspired).
- **Compatibility:** a stick set up this way works as a unit only under OXOS; for other consoles the dashboard can still format a unit as FATX.

## Open
- Other titles' sequences (a title that uses X: or Y:): expected to be the same runtime code, to confirm with the tracer. Halo 2 (2026-10-21) uses two cache
  partitions (Z: and one more, linked as N:), formats with 64 KB clusters and checks the formatted volume's cluster size and free space (§6).
- The dashboard's formatting and "clear cache" paths, and homebrew dashboards that format partitions.
- Whether any title reads raw sectors of E: or C:.
- Memory units: the trace of §9 (device creation, raw name and format accesses, where the mount happens).
- exFAT driver details are the driver's own spec, written from the published exFAT specification. Two points already fixed by the console's 64 MB: the
  allocation bitmap (one bit per cluster: 8 MB for 8 TB at 128 KB clusters) is read and cached in pieces, never held whole; and files stored contiguously (the
  "no FAT chain" flag) need no allocation-table lookups, so the driver allocates contiguously where it can.
