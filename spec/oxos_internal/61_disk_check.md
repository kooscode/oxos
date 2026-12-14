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
- **A broken file** is a file (not a folder) with such a chain, or one that starts in a cluster another file owns: damage that a cut at the break
  makes whole (§3a). The check counts them (BrokenFiles) and names the first eight with their paths. A chain that could not be read, a folder's
  broken chain and damage to the volume's own tables are not broken files: nothing is offered for them.
- **A folder is entered once:** the first walk enters only folders whose whole chain it took, so a folder under two names, or a chain that runs in a
  circle, cannot make it walk for ever. The second walk runs only when the first found no damage, and enters no entry that shares its clusters.
- **At most 16 entries** may start in an owned cluster (a cut leaves one); more are counted as damage.
- **Memory:** the bitmap (a 2 TB disk with 128 KB clusters: 2 MB) and one folder description per level of depth, from the pool, freed at the end.

## 3. The repair
Only with `OXOS_DISK_CHECK_REPAIR` in Options:

| Found | Repair | When |
|---|---|---|
| A second name | its entry is removed (FATX: the entry marked deleted; exFAT: its entry set marked not in use); the clusters stay with the entry met first | no damage is left |
| Lost clusters | freed: the FAT entry cleared (FATX), the bitmap bit cleared (exFAT); the driver's count of free clusters goes up | no damage is left |
| Unmarked clusters (exFAT) | marked used in the bitmap, before anything can allocate them | always: no file loses by a mark |
| The exFAT dirty flag | the flag is this console's from then on and is cleared on the disk at once | no damage is left, or the caller acknowledges it (§3b) |

While damage is left nothing is freed and nothing is removed: what looks lost may be the rest of a damaged file, which a tool on a PC could still
bring back. A check without repair writes nothing.

### 3a. Cutting a broken file
With `OXOS_DISK_CHECK_TRUNCATE` beside the repair, the files the caller names are cut at their break, before the repairs of the table: each cut is
one piece of damage less, and with none left the rest is mended in the same call. The user decides, file by file (user, 2026-12-11: "Give the user
the option to truncate the file (name the file) or leave it damaged"); the kernel never cuts unasked.

| Step | What |
|---|---|
| Naming | a check fills in `Files` (the paths) and `FileKeys` (where each file's entry is: its folder's first cluster and its place in the folder) |
| Asking | the caller sets a bit of `TruncateMask` for each file to cut and calls again with the same report. A file is cut only when a key passed in is its own: a volume that changed in between cuts nothing wrong |
| The cut | the file keeps the clusters before the break. Its last cluster's FAT entry becomes the chain's end where the chain led on (not for a file of consecutive clusters, which has no FAT entries). Its length becomes what those clusters hold, or stays when it was less; on exFAT the unwritten end is cut with it. A file with no cluster left is an empty file. The entry is written back through the driver (`FlushFcb`) |
| Afterwards | what the chain led to past the break belongs to nothing: with no damage left it is freed as lost clusters. `Truncated` counts the cuts; `Files` holds the broken files still left |

A file left as it is stays damaged, and every later check names it again with the same choice.

### 3b. Acknowledging what is left
`OXOS_DISK_CHECK_ACKNOWLEDGE` (with or without a check): the caller has told the user what the check left. An exFAT disk found in use when the
power went then counts as checked: its flag is taken as this power-on's own and cleared, so the next power-on does not ask for a check again. The
flag asks for a check, not for a disk without damage: a console whose disk holds a file its owner chose to leave is not held at every power-on.

## 4. The report
`OXOS_DISK_CHECK_REPORT` (`sdk/include/oxos_sdk.h`); the caller sets Size.

| Field | Meaning |
|---|---|
| Entries | files and folders looked at; it counts up while the check runs, so another thread can show how far it is |
| LostClusters | clusters marked used that nothing owns |
| SecondNames | entries that name what another entry names |
| UnmarkedClusters | exFAT: owned clusters the bitmap has free |
| Damage | findings no repair is made for unasked; while any is left nothing is freed or removed |
| Repaired | 1 when a repair was asked for and changed the volume |
| WholeDisk | 1 for an exFAT disk's volume: the check covered every volume of the disk, so a caller that goes through the partitions stops there |
| NotClosed | 1 for an exFAT disk whose dirty flag was found set at this power-on and that no check has mended since: the power went during a write |
| BrokenFiles | of Damage: files a cut makes whole (§2, §3a) |
| Truncated | files this call cut |
| TruncateMask | in, with `OXOS_DISK_CHECK_TRUNCATE`: bit n for `Files[n]` |
| FileKeys, Files | eight keys and eight paths of 260 bytes: the broken files named. A path starts at the volume's root (`\folder\file`; on an exFAT disk with the partition's folder, `\E\...`); one too long keeps its end, after `..` |

**Options:** `OXOS_DISK_CHECK_REPAIR` (1) mends; `OXOS_DISK_CHECK_STATE_ONLY` (2) checks nothing and only fills in WholeDisk and NotClosed, so an app
can tell at once why it was started; `OXOS_DISK_CHECK_TRUNCATE` (4) cuts the files of TruncateMask (§3a); `OXOS_DISK_CHECK_ACKNOWLEDGE` (8) takes
the disk's flag as answered (§3b).

## 4a. The export
`oxos_disk_check(Volume, Options, Report)`, export 417 (cdecl; an ordinal no release used before): for extensions by name, for apps by its ordinal in the
kernel's export table. The kernel's part that stays in memory is a stub: it maps the kernel modules for the call (from their cache file while a title
runs, spec 43), in a critical region so that the calling thread cannot be suspended with them mapped, calls the module's `CheckDisk` and unmaps them.
`STATUS_DRIVER_UNABLE_TO_LOAD` without the kernel modules (no cache file after a format), `STATUS_INVALID_PARAMETER` above PASSIVE_LEVEL or for a
report whose Size is too small, the open's status for a volume that is not there.
- The stub is 60 bytes. They were the last the kernel had before its tables reach into another page: titles get 16 212 pages with it, the floor, where
  they had 16 213 (2026-12-11).
- The call returns when the check is done; an app shows its progress from another thread, which reads Entries.

## 4b. The app
`apps/oxos_disk_check` (XODK), on the console `C:\OXOS\apps\oxos_disk_check.xbe`; `make -C kernel oxos_disk_check`, and in the release zip's
`OXOS\apps\`. It is one dialog after another over the OXOS Boot Manager's background, XODK's own (`xodk::ui`: `Ask`, `Notify`, `Wait`) in OXOS's theme
(`apps/oxos_theme/`), as the Boot Manager's are, so the two look the same. The Boot Manager's TOOLS tab starts it by hand (spec 54 §12.1).

| Step | What happens |
|---|---|
| 1. Start | finds the export by its ordinal (another kernel: it ends at once) and asks for the state of `\Device\Harddisk0\Partition1` (`OXOS_DISK_CHECK_STATE_ONLY`): NotClosed says the check is required (the disk was in use when the power went), else the app was started by hand |
| 2a. Required | the notice DISK CHECK REQUIRED, "The console was not safely powered off. A disk check is required.", with A OK and nothing else: the check cannot be declined (user, 2026-12-11: as a PS5 does). The notice is the widgets' (`ui::Notify`), which B closes as A does: either way the check starts. Without a press the app goes on by itself after 10 s (the dialog's own time limit), so a console with no controller gets through its power-on; with no screen (no AV pack) it goes on at once |
| 2b. By hand | the question RUN A DISK CHECK?, A YES and B NO. B ends the app: nothing is checked |
| 3. The check | the box for work under way (CHECKING THE DISK, a sweeping bar, DON'T TURN THE CONSOLE OFF). A second thread calls the export with `OXOS_DISK_CHECK_REPAIR` for partitions 1 to 7 in turn, while the screen's thread keeps drawing; a report with WholeDisk ends the round (an exFAT disk is one volume); a partition that cannot be opened is one the disk does not have or never formatted, except partitions 1 and 2, which every disk has |
| 3a. A broken file | for each file the volume's report names: the question REPAIR/TRUNCATE THE DAMAGED FILE? (the user's words, 2026-12-11) with the file's path under it (its drive letter in front; a long one keeps its end), A YES and B NO. After the last, the files answered with A are cut by a second call for that volume (`OXOS_DISK_CHECK_TRUNCATE`), which also mends the rest when no damage is left. On a required check a question goes on as NO after 10 s without a press (the widgets count the seconds down beside NO): nothing is cut that nobody asked for. One round a volume: a ninth broken file waits for the next check |
| 4. The result | a notice with A OK: DISK REPAIRED (something was mended and nothing is left), NO PROBLEMS FOUND, or DISK NOT REPAIRED (damage is left: a file the user left as it is, damage nothing is offered for, or partition 1 or 2 could not be checked). After a required check it goes on by itself after 10 s, as step 2a. With damage left after a required check the app acknowledges it (§3b): the next power-on does not ask again, and a check started by hand finds the damage as it is |
| 5. End | the screen and the controllers are closed and the app quick-reboots (`HalReturnToFirmware(2)`) without touching the launch data page: the kernel goes on with the title the power-on chose, or, started from a dashboard, the dashboard comes back |

Each step is a line on the debug log (`disk check app: required` or `asking`, `checking`, `N damaged files`, `truncating PATH` or `leaving PATH`,
`declined`, `disk repaired`, `no problems found`, `not repaired`, `ended`).

**The power button during a required check** does not make the requirement go away. An orderly power-off clears only a flag this console set itself
(spec/oxos_internal/07 §2.0g, spec 58 §3 step 2a); a flag found set at power-on stays until a check with repair has found the volume whole or mended it
(§3), and that write is the check's last. Pressed at the notice or in the middle of the check, the button powers the console off with the flag still
set, and the next power-on shows the notice again.

## 4c. At a cold boot
`LaunchAtColdBoot` (`kernel/src/titles/title_loader.cpp`, boot-only code: no cost to titles), before anything the power-on would start (user,
2026-12-12: the check comes first, whatever the clock, the region or the settings say, save `skip_disk_check` below): when the exFAT disk's boot sector as the kernel read it has the
dirty flag and the flag is not this console's own (`EXFATDirtyIsOurs` is false: it was found set, not set by this power-on's first write), the app is
loaded in place of the title, as the boot video's player is (spec 38 §2), with the place of what the power-on chose. Its quick reboot then starts that:

| The power-on chose | After the app |
|---|---|
| any title (boot flag 4, a manufacturing unit) or, with no first-boot reason, a tray opened at power-on (boot flag 0x40) | the disc, else the dashboard (`LaunchTitle(0)`) |
| a first-boot reason (the clock not set, as after the power was gone long enough; no language; no time zone) | the dashboard with that reason (`LaunchTitle(reason)`) |
| the dashboard with reason 5 (boot flag 0x80) | the same |
| none of these | the cold boot's title: the dashboard (boot flag 0x08), or the disc, else the dashboard |

Until 2026-12-12 the app was loaded only in the last case, so a console whose clock went with the power (a first-boot reason) skipped the check and went
straight to the dashboard (found on a debug kit).
- Not in safe mode (B at power-on), not on the File Manager's or a netboot title's power-on, and not when the app is not on the disk: the boot goes on
  as before, and the flag stays. These are the ways past a required check: for a console whose app or disk is in a state the check cannot run on.
- Not with `[compatibility]` `skip_disk_check = yes` in `oxos_settings.ini` (read at a cold boot by the kernel settings module, `XK_SKIP_DISK_CHECK`;
  user, 2026-12-14). Shipped `no`. The release's xemu disk has `yes`: a reset of xemu is a power cut, and since every cold boot writes to the disk
  (the kernel modules' cache), almost every start of xemu after a reset would begin with the check. The boot goes on as before, and the flag
  stays: the app started by hand still finds it.
- Such a power-on plays no boot video.
- A FATX disk has no flag, so nothing starts the app there: it is started by hand.
- The log line: `disk check: the exFAT disk was in use when the power went; app STATUS`.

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
- Broken files (`DiskCheckTruncate`, `DiskCheckTruncateShared`, `DiskCheckAcknowledge`): FATX: a chain into a free cluster and a chain that ends
  early are named in the walk's order, nothing is cut unasked, one is cut and the other named again with nothing freed, then the second: the volume
  whole, the first file's data before the break as written; a file starting in another's cluster becomes an empty file, and a key that is not the
  file's cuts nothing. exFAT: a chained file whose chain ends early and a file of consecutive clusters whose length runs on into another file's
  cluster, both cut, the other file untouched, the flag cleared; damage acknowledged clears the flag and is found again by the next check.
- In xemu (`make -C kernel test_extensions`): the test extension calls the export for C: without repair during a title. The check finds the volume's
  entries and exactly the clusters the test's own disk writer lost when it deleted a file (it marks the entry deleted and leaves the clusters), which the
  boot test counts with its Python checker (`tests/fatx.py`) on the same disk; a report with a Size too small is refused.

- From a power-on (`make -C kernel test_disk_check`, `tests/disk_check_test.py`; a phase of the regression): an exFAT disk made from xemu's dashboard
  disk, with the app on it, one free cluster's bit set in the allocation bitmap and the dirty flag set, on the serial-log kernel with a virtual
  controller. First round: the kernel's line and the app's notice appear, A is pressed, the app reports the disk repaired, A again, the app ends;
  the disk then has no lost cluster and nothing else wrong, and the app was started once. A round with an EEPROM that holds no language (a first-boot
  reason): the app still starts first, mends the disk, and the dashboard follows. Second round: B is pressed at the notice and nothing after
  it: the app does not take it as a refusal, starts the check by itself, reports the disk repaired and ends by itself; the disk is mended and its
  flag clear. Third and fourth round, on a disk that also holds a file of three clusters whose chain ends after one: the app names it and asks; A
  has it cut (the file one cluster long afterwards, nothing lost, the flag clear), B leaves it (the file and the lost cluster as they were, the notice
  that the disk is not repaired, and the flag clear all the same). A last round, the first disk with `skip_disk_check = yes`: the kernel's settings
  line says the check is skipped, the app does not start, the dashboard does, and the disk keeps its lost cluster and its flag.

## 6. Status (2026-12-11)
All of it is in: the module, the export, the app and its start at a cold boot, with their tests. Not built: a marker of OXOS's own for FATX disks
(a bit in the clock chip's memory, set at the first write and cleared at an orderly end), which would let a FATX console ask at power-on too; it would
cost resident bytes, and the user has not asked for it.
