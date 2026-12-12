# 61. The disk check

A check of a hard disk volume for what a power cut in the middle of a write leaves behind, and its repair. User, 2026-12-11: the console finds out at
power-on that the disk was not closed properly, asks whether to check it, and an app scans and mends it.

## 1. What a power cut leaves
OXOS's file system driver orders its writes so that a cut at any point leaves one of two things and nothing else (spec 07 §2.0d for exFAT, spec/stock/04b
for FATX; `make -C kernel test_power_cut` and the host tests cut every operation after each of its writes):

| Left by a cut | What it costs | Mended by |
|---|---|---|
| Clusters marked used that no file or folder owns | their space, until a check frees them | freeing them |
| A file or folder under its old and its new name, after a rename or move | deleting one name frees the other's clusters | removing one of the two entries |

- **exFAT** records that the volume was in use when the power went: the dirty flag in its boot sector (spec 07 §2.0g). A flag found set at a cold boot is
  left set until a check clears it.
- **FATX** has no such flag in its format, and the stock kernel never checks a volume: the same leftovers stay until something looks for them.
- Anything else found on a volume (a file's chain that runs into free space or off the volume, two different files in one cluster) was not left by a cut
  on OXOS. The check counts it as damage and then changes nothing, so a tool that can mend it finds the volume as it was.

## 2. The check
A kernel module (`kernel/modules/disk_check.cpp`, spec 43): it costs titles no memory, and is mapped for the one call. `CheckDisk(Volume, Options, Report)`
takes a volume's device path (`\Device\Harddisk0\Partition1`), opens its root folder (which mounts it) and works on the mounted volume through the driver's
own layers, with the driver's lock held from start to end: no file is read or written meanwhile.

| Step | FATX | exFAT |
|---|---|---|
| What is checked | the volume named | the whole exFAT disk, whichever of its folder partitions is named: they are folders of one volume |
| 1. The volume's own clusters | the root directory's chain | the root directory's chain, the allocation bitmap's and the up-case table's (the root's entries of types 0x81 and 0x82 name them) |
| 2. First walk | every entry from the root down, a folder's entries before the entries after it; each entry's chain is followed and its clusters marked as owned in a bitmap of the check's own, one bit per cluster | the same; a file whose entry set says its clusters are consecutive owns that run |
| 3. Second walk, only when step 2 found entries that start in an owned cluster | finds the entry that owns that cluster: the same length and kind makes the later entry a second name, anything else damage | the same |
| 4. Compare | a cluster the FAT has in use and nothing owns is lost; one marked bad is neither | a cluster the allocation bitmap has in use and nothing owns is lost; one that is owned and not marked is unmarked |

- **A chain is damage** when it leaves the volume, reaches a cluster the FAT has free, runs into a cluster another chain owns after its first, or is
  shorter than the entry's length needs. A chain longer than the length needs is not. Only an empty file has no first cluster.
- **A folder is entered once:** the first walk enters only folders whose whole chain it took, so a folder under two names, or a chain that runs in a
  circle, cannot make it walk for ever. The second walk runs only when the first found no damage, and enters no entry that shares its clusters.
- **At most 16 entries** may start in an owned cluster (a cut leaves one); more are counted as damage.
- **Memory:** the bitmap (a 2 TB disk with 128 KB clusters: 2 MB) and one folder description per level of depth, from the pool, freed at the end.

## 3. The repair
Only with `OXOS_DISK_CHECK_REPAIR` in Options, and only when the check found no damage:

| Found | Repair |
|---|---|
| A second name | its entry is removed (FATX: the entry marked deleted; exFAT: its entry set marked not in use); the clusters stay with the entry met first |
| Lost clusters | freed: the FAT entry cleared (FATX), the bitmap bit cleared (exFAT); the driver's count of free clusters goes up |
| Unmarked clusters (exFAT) | marked used in the bitmap, before anything can allocate them |
| The exFAT dirty flag | after a repair, or a check with repair that found the volume whole: the flag is this console's from then on and is cleared on the disk at once |

A check without repair, and one that found damage, write nothing; the dirty flag then stays as it was.

## 4. The report
`OXOS_DISK_CHECK_REPORT` (`sdk/include/oxos_sdk.h`); the caller sets Size.

| Field | Meaning |
|---|---|
| Entries | files and folders looked at; it counts up while the check runs, so another thread can show how far it is |
| LostClusters | clusters marked used that nothing owns |
| SecondNames | entries that name what another entry names |
| UnmarkedClusters | exFAT: owned clusters the bitmap has free |
| Damage | findings no repair is made for |
| Repaired | 1 when a repair was asked for and changed the volume |
| WholeDisk | 1 for an exFAT disk's volume: the check covered every volume of the disk, so a caller that goes through the partitions stops there |
| NotClosed | 1 for an exFAT disk whose dirty flag was found set at this power-on and that no check has mended since: the power went during a write |

**Options:** `OXOS_DISK_CHECK_REPAIR` (1) mends; `OXOS_DISK_CHECK_STATE_ONLY` (2) checks nothing and only fills in WholeDisk and NotClosed, so an app
can tell at once why it was started.

## 4a. The export
`oxos_disk_check(Volume, Options, Report)`, export 417 (cdecl; an ordinal no release used before): for extensions by name, for apps by its ordinal in the
kernel's export table. The kernel's part that stays in memory is a stub: it maps the kernel modules for the call (from their cache file while a title
runs, spec 43), in a critical region so that the calling thread cannot be suspended with them mapped, calls the module's `CheckDisk` and unmaps them.
`STATUS_DRIVER_UNABLE_TO_LOAD` without the kernel modules (no cache file after a format), `STATUS_INVALID_PARAMETER` above PASSIVE_LEVEL or for a
report whose Size is too small, the open's status for a volume that is not there.
- The stub is 60 bytes. They were the last the kernel had before its tables reach into another page: titles get 16 212 pages with it, the floor, where
  they had 16 213 (2026-12-11).
- The call returns when the check is done; an app shows its progress from another thread, which reads Entries.

## 5. Tests
Host tests on the driver's harness (`tests/unit/test_hddfs_fatx.cpp`, `test_hddfs_exfat.cpp`, the `TheDiskCheck...` tests): a volume is made through the
driver, the leftovers are written into the disk image, the check runs on the mounted volume, and the harness's own, separate volume checker judges the
result.
- FATX: a clean volume (nothing found, nothing written); a chain nothing owns (found without repair and left; freed with repair, the file intact); a
  file's entry made a second name of another (removed, the first name's data intact, the clusters it gave up freed); two files in one cluster and a chain
  into a free cluster (damage: nothing changed).
- exFAT: a clean volume; a lost cluster and an unmarked one (both mended, a chained and a consecutive file intact); an entry set written into a second
  folder (removed); the dirty flag found set (kept by a check without repair and by one that only asks for the state, cleared by one with repair, kept
  when the check found damage).
- In xemu (`make -C kernel test_extensions`): the test extension calls the export for C: without repair during a title. The check finds the volume's
  entries and exactly the clusters the test's own disk writer lost when it deleted a file (it marks the entry deleted and leaves the clusters), which the
  boot test counts with its Python checker (`tests/fatx.py`) on the same disk; a report with a Size too small is refused.

## 6. Status (2026-12-11)
The module, the export and their tests are in. Still to come, in this order: the app, `C:\OXOS\apps\oxos_disk_check.xbe`, whose first screen asks
whether to check and repair (A yes, B no); the start of that app at a cold boot that finds the exFAT flag set, before the dashboard.
