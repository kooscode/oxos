# Spec 16 — Volume dismount, Fsc cache control, Ethernet PHY

Evidence: batch_decompile `ev_b6f63e48…` (FscGetCacheSize, FscInvalidateIdleBlocks, FscSetCacheSize, IoDismountVolume, IoDismountVolumeByName, PhyGetLinkState,
PhyInitialize) and `ev_45147092…` (MII read/write, link state, link wait). **Status: implemented (milestone 5d-1).**

## Dismount
- **IoDismountVolume(device):**
  - nothing mounted → STATUS_VOLUME_DISMOUNTED (0xC000026E)
  - the volume driver has no DriverDismountVolume → STATUS_INVALID_DEVICE_REQUEST
  - otherwise reference the volume device, call DriverDismountVolume(volume), dereference it
- IoDismountVolumeByName opens the device object by name, then dismounts.
- **Reference:** the file systems' DriverDismountVolume (4627 FATX 0x800283DD, XDVDFS 0x8002AEA1, UDF 0x8002C6CF, RAW 0x800267D8) answer
  STATUS_VOLUME_DISMOUNTED for a volume already dismounted; otherwise they mark it dismounted and detach it (MountedOrSelfDevice = NULL; RAW also drops
  its device reference), and when no file of the volume is open they free its state, drop its blocks from the cache and its target reference and
  delete the volume device (IoDeleteDevice) at once; else the close of its last file does that. A marked volume answers STATUS_VOLUME_DISMOUNTED to
  create and read (XDVDFS, UDF, and their device controls) and to create, read, write, flush, device control and volume queries (RAW); the disc file
  systems' information, volume and directory queries still answer. None of the kernel's driver objects has a DriverDeleteDevice: the volume device
  object goes with the I/O manager's plain dereference (spec 11 §2).
- **Ours:** FATX marks the volume dismounted (below); XDVDFS, UDF and RAW only detach the volume and delete its device, with no mark. Its
  DriverDeleteDevice frees the volume state and drops the target reference when the last file object goes.
  - A hard disk volume (FATX, and an exFAT disk's folders) that is dismounted serves nothing more to the handles still open on it: every request but
    their cleanup and close is refused with STATUS_VOLUME_DISMOUNTED (spec 04b's read/write checks have that status), a second dismount through the
    same handle too, and the cleanup writes nothing: no directory entry, and no deletion of a file marked for it. Until 2026-12-11 such a handle was
    still served from the old layout and its close wrote by it, into whatever a format through the volume handle had put there since.
  - A write through a FATX volume's own handle drops what the block cache holds of the range first, so the next read sees a format's new tables.

## Fsc (file system cache; milestone 13)
Evidence: `ev_f30ee26f…` (0x8001ceca FscGetCacheSize, 0x8001d09e FscInvalidateIdleBlocks, 0x8001d2b2 FscSetCacheSize), `ev_3cf013b7…` (0x8001cd34 init,
0x8001cd7b list rebuild, 0x8001cdd6 grow, 0x8001ced0 lookup, 0x8001cf28 element from PFN, 0x8001cf5b cached-or-direct decision, 0x8001cfc9 invalidate range,
0x8001d117 shrink), `ev_5ddf102a…` (0x8001d318 take idle, 0x8001d379 set writable, 0x8001d3b2 map empty, 0x8001d452 unmap, 0x8001d4ba discard, 0x8001d52c fill,
0x8001d6a8 map, 0x8001d8c2 write, 0x8001d9b9 direct read, 0x8001daba cached read), objdump of the boot call (0x8001e96a) and the XDVDFS caller
(0x8002b4e0–0x8002b52a). Names are ours (inferred from behaviour).

**Reference behaviour.**
- **Structure (observed):** element array in pool (tag 'FscA'), 0x14 bytes each: {block number = byte offset >> 12, cache extension (the volume's {device,
  partition length, sector size}; 0 = empty), buffer VA | low byte = map count
  | 0x100 read in progress | 0x200 read waiters | 0x400 being discarded, LIST_ENTRY}. One list (head 0x8003AB90):
  empty elements first, then least to most recently used; lookups walk from the most recent end and stop at the first empty element; a hit moves to the tail.
  Count at 0x8003AB98, array at 0x8003AB9C.
- **Pages (observed):** system-PTE pages of usage 8 (file cache, counted in MmQueryStatistics.CachePagesCommitted and the per-usage counts, i.e. against the
  title's budget), mapped **read-only**; a writer's map makes the PTE writable until unmap. The page database entry holds the element index in bits 17–27 (used
  to find the element from the VA and to move the page). At boot the kernel reserves 8 system PTEs for a fill window and calls FscSetCacheSize(16): 16 pages
  from the start; the dashboard raises it to 256 (measured).
- **Eviction (observed):** a miss takes the first element in the list with map count 0 (empty ones first, then least recently used); if every buffer is mapped
  the thread waits (event 0x800360a4) until one is unmapped. A buffer being read is marked; other threads asking for it wait for the read (event 0x80036094).
  FscSetCacheSize: > 0x800 invalid; growing allocates the new pages and a bigger array; shrinking marks idle buffers for discard (waiting for mapped ones),
  frees their pages and compacts the array. FscInvalidateIdleBlocks empties every unmapped buffer; dismount empties a volume's unmapped buffers.
- **Reads (observed):** a miss reads the whole 4 KB block, or up to the partition end for the last block. Cached read (XDVDFS, UDF) of a file: if the file is
  opened for random access, or the offset or buffer is not aligned to the device's alignment requirement, everything is copied out of cache buffers. Otherwise
  reads of less than a page, or without a whole page after the start is rounded up, are copied from the cache; larger ones read the unaligned head through the
  cache, the whole pages directly into the caller's buffer, and the short tail through the cache. When the caller's length covers the file's end rounded up to a
  sector (0x8002b4e0), the direct part is rounded up to whole sectors (the device fills the buffer to the sector's end). Non-cached opens bypass the cache
  (spec/stock/04c).
- FATX maps FAT and directory blocks (map, modify, write the covering sectors from the buffer, unmap); file data in whole sectors goes straight to the device,
  except a cached read of a file opened for random access, which is copied out of cache buffers (observed 2026-11-17 on the 4627 kernel in xemu: a title reads
  16 KB of such a file into pages it reserved but has not committed; the read returns STATUS_SUCCESS with 0x4000 bytes, the pages are committed afterwards by
  the title's exception handler, and physical page 0, where a transfer to an uncommitted page would land, is unchanged: the processor copied the data).

**Ours.** `src/filesystems/cache.cpp` has the same structure, page accounting (16 cache pages at boot, usage 8, read-only mapping, element index in the page
database, relocatable), eviction order, size changes, read-or-direct decision and sector rounding; FATX, XDVDFS (file data and directory entries) and UDF
(file data) use it. Differences: a passive-level lock (KEVENT) instead of DISPATCH_LEVEL; a buffer turns read-only when its last map goes (the reference: at
every unmap); invalidation also takes mapped buffers out of lookups, because our FATX keeps up to 12 blocks mapped while it holds its lock (the reference
unmaps at once); FscSetCacheSize with fewer than 16 pages succeeds and keeps 16, as those 12 blocks and the disc volumes' own need up to 15 at once and a
thread waited for ever with fewer; UDF descriptors (file entries) are still read directly. Until milestone 13 only FATX had a cache (its own, allocated on
first use, counted as system memory) and XDVDFS read every directory entry and partial sector from the drive.

## PHY (NIC MMIO 0xFEF00000)
- **MII registers:** control +0x190 (`register | 0x20` for PHY 1; 0x400 = write; 0x8000 = busy), data +0x194. Busy waits are 50 µs steps up to 8 ms.
- **Link state:** 1 link up (status register bit 2), 2 = 100 Mbit, 4 = 10 Mbit (advertised & partner 0x180 / 0x60), 8 = full duplex, 0x10 = half duplex (0x140 /
  0xA0).
- **PhyInitialize(forceReset, …)** (5838 0x8002DBB3, 4627 0x8002D718; the same steps in both; the second argument is not read; re-studied 2026-11-27):
  1. A call already in progress → 0x800700AA.
  2. Already initialized and not forced: refresh the link state (registers 4, 5, 1) and return 0, read failures included. No reset, no waits.
  3. Forced: clear the initialized flag and the link state, write control ← 0x8000 (reset) and wait for bit 15 to clear (1000 × 500 µs; a failed read or a
     timeout → failure). **Not forced and not initialized** (a title's first `PhyInitialize(FALSE)`): no reset, straight to 4.
  4. Wait for auto-negotiation to complete (status bit 5, 6000 × 500 µs, about 3 s). A failed read → failure; a timeout carries on.
  5. **Vendor register 0x18, bit 8 cleared**, when the MCPX revision (`XboxHardwareInfo` +5, PCI 0:1:0 byte 0x08, read at cold boot) is not 0xA1: read
     register 0x18, and only if that read worked, write it back with bit 8 clear; the write's result is not checked, no delay around it (5838 0x8002DC80,
     4627 0x8002D7E5). Every retail console (MCPX 0xB2, 0xD4, 0xD5) and the known debug kits get it; 0xA1 is no shipped part.
  6. Read control; a failed read → failure. Control bit 9 (0x200) clear: wait for link (status bit 2, 1000 × 500 µs, result ignored) and compute the link
     state from registers 4, 5 and 1. Bit 9 set: force 100 or 10 Mbit half duplex from the status abilities kept from step 4, write control back, wait for
     link.
  7. Initialized ← 1 (kept across quick reboots: a later title's `PhyInitialize(FALSE)` only refreshes), return 0. Failure → 0x801F0001.
- **Elsewhere:** the kernel never calls `PhyInitialize` or `PhyGetLinkState` itself (titles do), and touches the NIC only through the MII registers and the
  cold-boot PCI set-up of device 0:4 (spec 23 §3.1): no NIC or MAC reset, power or clock change, and nothing at title launch, quick reboot or power-off.
- **OXOS:** `kernel/src/hardware/ethernet/phy.cpp` follows these steps; step 5 was added 2026-11-27, after the Xcalibur 1.6 sometimes got no network address
  after a netboot (9 of 10 boots got one without it, 20 of 20 with it).
- **PhyGetLinkState(verify):** refresh when unknown or asked to verify, then return the state.

## FSCTL_DISMOUNT_VOLUME (0x90020) (0x8002859c FATX, 0x8002aef5 RAW/XDVDFS; milestone 10)
- FATX: FILE_SYSTEM_CONTROL with 0x90020 runs the volume dismount; 0x9411C and 0x98120 go to another routine (0x800284bc, not reproduced); anything else
  STATUS_INVALID_DEVICE_REQUEST. Information = 0.
- RAW / XDVDFS (and our UDF): 0x90020 calls the driver's DriverDismountVolume; anything else invalid.
- Why it matters: XAPI formats a utility drive (X/Y/Z) by writing new FATX metadata through the volume handle and then dismounting; without the dismount the old
  mount's free-space view stays and the title sees DISK_FULL (Halo failed to size its map cache files and stalled on a black screen).
