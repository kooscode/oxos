# Spec 04c — DVD drive, XDVDFS, RAW file system

Evidence: batch_decompile `ev_db951e21…` (DVD init 0x80055d55), `ev_1ba14b9d…` (CdRom0 creation 0x80026457), the CD-ROM driver object at 0x800123d8, its READ
dispatch (0x80025d9a) and the DEVICE_CONTROL code list (objdump at 0x80026289). XDVDFS on-disk format: public documentation, checked against images built by
`tests/mkxiso.py`. **Status: implemented (milestone 3c-3).**

## 1. DVD drive (ATAPI, IDE device 1)
- Init: select the slave (0xB0) and wait for BSY to clear (600 × 50 ms, otherwise fatal error 10). SET FEATURES transfer mode PIO 4 then UDMA 2 (fatal 12).
  IDENTIFY PACKET DEVICE (fatal 11).
- `\Device\CdRom0`: type CD_ROM (2), no extension, flags |= 0x44, sector size 0x800, alignment 1, plus the link `\??\CdRom0:`. Driver: StartIo, CREATE/CLOSE
  succeed, READ, DEVICE_CONTROL; everything else is invalid.
- READ:
  - the buffer must be 2-byte aligned, and the offset and length 2048-aligned
  - the request must lie inside the media length (READ CAPACITY), otherwise STATUS_INVALID_PARAMETER
  - LBA = offset >> 11; queued on the shared IDE channel
- IOCTLs (DEVICE_CONTROL dispatch 4627 0x80026289; StartIo selector 0x8002636C / 0x800263E2; 5838 0x80026836 / 0x800268A4); every one but 0x24080 is
  marked pending and started through the IDE channel:
  - SCSI pass-through direct 0x4D014; IDE pass-through 0x4D028 (the disk's pass-through routine, the DVD's own interrupt routine)
  - READ_TOC 0x24000 (READ TOC, MSF form) and GET_LAST_SESSION 0x24038 (READ TOC, session format, LBA form), one routine: output length non-zero
    and even, buffer 2-byte aligned (else STATUS_INVALID_PARAMETER), clamped to 0x324 = Information; a data overrun counts as success
  - RAW_READ 0x2403E (READ CD): 16-byte input {DiskOffset, SectorCount, TrackMode}, 2352 bytes a sector, at most 0x38 sectors and 128 KB, inside
    the media; TrackMode 0 YellowMode2, 1 XAForm2, 2 CDDA, else STATUS_INVALID_PARAMETER; no retries
  - GET_DRIVE_GEOMETRY 0x2404C (READ CAPACITY); 0x24084 set spindle speed (below); CHECK_VERIFY 0x24800 (TEST UNIT READY, no retries)
  - 0x24080: the disc authentication of spec 04 §3a, synchronous in the dispatch
  - DVD: START_SESSION 0x335000, READ_KEY 0x335004, SEND_KEY 0x335008, END_SESSION 0x33500C, READ_STRUCTURE 0x335140, SEND_KEY2 0x33D018
    (handled as SEND_KEY)
  - others → STATUS_INVALID_DEVICE_REQUEST
- Cold boot, unless boot flag 0x40 is set: CHECK_VERIFY every 200 ms while the drive reports NOT_READY. On IO_DEVICE_ERROR, retry at most 5 times.
- **Sense handling** (4627 0x8002530B, 5838 0x80025579): a command that fails with STATUS_IO_DEVICE_ERROR gets REQUEST SENSE (18 bytes; a failed
  REQUEST SENSE → 0xC0000185); a time-out gets the DVD reset of spec 29 §4 instead. Key / ASC → status, retried or not:
  - NO SENSE: ILI → STATUS_INVALID_BLOCK_LENGTH 0xC0000173, not retried; otherwise retried at once (0xC0000185 when none is left)
  - RECOVERED ERROR: ILI → 0xC0000173; ASC 0x80 → retried slowed down (below); otherwise success
  - NOT READY: ASC 0x04 → STATUS_DEVICE_NOT_READY, retried after 800 ms (8 × 100 ms, the channel timer restarts it); ASC 0x30 →
    STATUS_UNRECOGNIZED_MEDIA; ASC 0x3A → STATUS_NO_MEDIA_IN_DEVICE; any other ASC → STATUS_DEVICE_NOT_READY; those three not retried
  - MEDIUM ERROR: ASC 0x30 → UNRECOGNIZED_MEDIA; ASC 0x80 → STATUS_DEVICE_DATA_ERROR 0xC000009C, retried (the first retry at the same speed, later
    ones slowed down); otherwise 0xC000009C, not retried
  - ILLEGAL REQUEST: ASC 0x21 → STATUS_NONEXISTENT_SECTOR; 0x30 → UNRECOGNIZED_MEDIA; 0x6F, 0x80 → STATUS_TOO_MANY_SECRETS; 0x81 →
    STATUS_INVALID_DEVICE_REQUEST, retried; otherwise INVALID_DEVICE_REQUEST, not retried
  - UNIT ATTENTION (the disc changed): retried at once; ASC 0x2E ("insufficient time") retried slowed down
  - HARDWARE ERROR and every other key: STATUS_IO_DEVICE_ERROR, retried at once (5838: HARDWARE ERROR only with ASC 0)
  - a retry is made while the request's count is below its limit: 4 for most requests, 0 for CHECK_VERIFY and RAW_READ, which therefore see
    UNIT ATTENTION, NOT READY etc. at once; with no retry left the request ends with the status above
  - a slowed-down retry that cannot slow down (level 0, or a request other than READ) ends the request at once with that status, retries left or not
  - SCSI pass-through direct with an output buffer: when it ends with an error, the 18 sense bytes go to the output buffer and the request succeeds
    with Information 18
  - 5838 also: UNIT ATTENTION ASC 0x29 right after its own DVD reset restarts the request once without counting (spec 29 §4); a first 0x2E failure
    at level 0 is retried at the same speed
- **Drive speed on reads** (5838 0x800254e7, 0x8002544d, 0x80025518; 4627 the same at 0x80025266, 0x800251cc, 0x800252aa):
  - A speed level 0–2 (vendor MODE SELECT(10) `55 00 20 00 00 00 00 00 14 00 00 00`, 20 bytes out: header `00 12 00 00 00 00 00 00`, page
    `20 0A <level> 00` and zeros); 2 at boot, never sent at start-up.
  - **Slow down**: a read failing with UNIT ATTENTION/0x2E or RECOVERED ERROR/0x80, or with MEDIUM ERROR/0x80 after a first failure of the request,
    with the level above 0: level − 1, the select sent, the window starts at the failing LBA, then the read is retried after 300 ms (a retry counted).
    At level 0, or for a request other than READ, the request ends at once with its sense status (STATUS_IO_DEVICE_ERROR, or STATUS_DEVICE_DATA_ERROR
    for MEDIUM ERROR/0x80).
  - **Speed up**: before each read chunk while the level is below the highest allowed level (2 at boot; IOCTL 0x24084 sets it): the chunk's sectors
    come off a budget (the window's size: 0x1000 sectors at level 0, 0x2000 at level 1); a chunk outside [window start, start + window) or with the
    budget used up raises the level by one (the select sent) and starts a new window at its LBA.
  - IOCTL 0x24084 (4-byte input, value 0–2, else STATUS_INVALID_PARAMETER) sets the highest allowed level and sends the select with that level, which
    becomes the current one (not implemented by OXOS).
  - Seen on a console (a debug kit's drive, 2026-11-08 and 2026-12-10): a sector answered 06/2E at levels 2, 1 and 0, each select accepted.
- Ours: UNIT ATTENTION and NOT READY/0x04 retried as above (polled packet commands stall 800 ms; DMA reads use a timer DPC); the drive speed on DMA reads as
  above (slow down, speed up); NOT READY maps 0x30 and 0x3A as above and every other ASC to STATUS_DEVICE_NOT_READY, as the reference (until 2026-12-12
  STATUS_IO_DEVICE_ERROR for the others); the other keys map without the finer ASC distinctions.
- **Disc change in xemu:** after a disc is loaded, xemu's drive answers the first command with NOT READY/0x3A ("removed") and the next with UNIT ATTENTION; only
  then do commands work. The reference's XDVDFS mount sends the authentication MODE SENSE first and ignores its result, so that command takes the "removed"
  answer and the geometry request's UNIT ATTENTION is retried. Ours sends the MODE SENSE to the drive too, even when it emulates the security page (the drive's
  answer is dropped). Without that, the geometry request got "no media", the mount fell back to RAW, and the MS dashboard reported an inserted disc as
  unrecognised until a reset.
- Our transfers: packet commands are polled PIO; READ(10) uses bus-master DMA in 128 KB chunks.

### 1.1 SCSI pass-through direct (IOCTL 0x4D014)
Studied 2026-12-12 (4627 handler 0x80025BDB, completion 0x80025BB9, sense 0x800254C1 / 0x8002530B; 5838 0x80025EA0). The input is the 0x2C-byte
SCSI_PASS_THROUGH_DIRECT (Length +0, ScsiStatus +2, CdbLength +6, DataIn +8, DataTransferLength +0xC, TimeOutValue +0x10, DataBuffer +0x14,
SenseInfoOffset +0x18, Cdb +0x1C). The dispatch only marks the request pending; the handler checks at the start of every attempt:

| # | Check | Refused (STATUS_INVALID_PARAMETER, nothing sent, Information 0) when |
|---|---|---|
| 1 | the output buffer's length | not 0 and below 18 |
| 2 | the input buffer's length | below 0x2C |
| 3 | Length | not 0x2C |
| 4 | DataTransferLength | above 0x20000 |
| 5 | DataBuffer | odd (also with no data) |
| 6 | DataTransferLength | odd |

- Not read: CdbLength (12 CDB bytes are always sent), TimeOutValue (the channel's time-out, §1 and spec 29 §4), SenseInfoLength, SenseInfoOffset,
  PathId, TargetId, Lun. DataIn 0 is data out, any other value data in.
- **Nothing is written into the caller's structure**, on success or failure: ScsiStatus and DataTransferLength stay as the caller set them.
- Success: Information 0, never the byte count.
- A command that fails and gets a REQUEST SENSE (the sense handling above; retries as for most requests, limit 4): with an output buffer, its 18 sense
  bytes go there and the request succeeds with Information 18, whatever the sense maps to; without one, the mapped status. No sense copy after a
  time-out (the DVD reset, then STATUS_DISK_RESET_FAILED 0xC000016B when the retries are used up), a failed REQUEST SENSE (0xC0000185) or a short
  transfer, which ends with STATUS_DATA_OVERRUN 0xC000003C.
- **Ours** (2026-12-12): the same answers (no stores, Information 0, the 18 sense bytes and success); refused only what OXOS must refuse, an input
  shorter than the structure and an output buffer of 1 to 17 bytes (the sense would not fit); the other checks of the table and the short-transfer
  failure are not taken: OXOS's polled transfer serves those requests. A disc image answers a command it does not support with the sense a drive gives
  (ILLEGAL REQUEST, ASC 0x20) when there is an output buffer. Until 2026-12-12 OXOS wrote ScsiStatus and DataTransferLength back (a caller resending the
  same structure after a failure then asked for nothing) and never returned the sense bytes.

## 2. XDVDFS
- Volume descriptor at sector 32: "MICROSOFT*XBOX*MEDIA" at +0 and +0x7EC, root directory sector +20 and size +24, creation time +28.
- Directory = a binary search tree of entries: {u16 left, u16 right (dword offsets, 0 = none), u32 start sector, u32 size, u8 attributes, u8 name length, name},
  4-aligned, never crossing a sector; the rest of a sector is 0xFF. Ordered by case-insensitive (upper-case) byte compare, prefix first.
- Read-only:
  - an open-target-directory request (a rename target), access in 0x50156 (write data, append, write EA, delete child, write attributes, DELETE,
    WRITE_DAC) or a disposition other than OPEN/OPEN_IF → STATUS_ACCESS_DENIED (also `NtDeleteFile`); FILE_OPEN_BY_FILE_ID → STATUS_NOT_IMPLEMENTED;
    a missing last element → OBJECT_NAME_NOT_FOUND whatever the disposition (4627 0x8002B766; UDF 0x8002D2E4 the same; observed on the 4627 kernel
    with OXOS's conformance title, `io.disc_file.answers`, 2026-12-10; OXOS answered STATUS_MEDIA_WRITE_PROTECTED to all of them until 2026-12-11)
  - a missing name → NAME_NOT_FOUND; a missing directory on the path → PATH_NOT_FOUND
- Files are contiguous from their start sector. Every time is the volume time.
- **A listing** gives the entries in the order they lie in the directory's table (4627 0x8002AF32: byte order, 0xFFFF/0xFFFF padding skips to the next
  sector, entries 4-aligned), not in the tree's (name) order: observed with the same check, where five
  entries laid out root first, then the left side, then the right came back in exactly that order. (Until 2026-12-11 this section said "in tree order",
  and OXOS listed by name, finding each entry by a walk from the tree's root: for a folder of a few thousand entries, millions of entry reads.)
- **Other answers observed** with that check: a file's attributes read 1 (read-only) whatever its entry holds, so a title sees the same attributes
  whichever tool made the disc image (OXOS reported the entry's own attributes, 0x80 when they were 0, until 2026-12-11; it now reports read-only, and
  a folder's own bit with it); its AllocationSize is its length; volume attribute information fits in 16 bytes and reports flags 0, a longest name of
  255 and the name "GDFX".
- Read (reference dispatch 0x8002b430): dismounted volume → STATUS_VOLUME_DISMOUNTED; directory → STATUS_INVALID_DEVICE_REQUEST; length 0 → success with 0
  bytes; offset at or past the end of the file → STATUS_END_OF_FILE; otherwise the length is clipped to the end of the file. Non-cached reads go to the device
  with the transfer rounded up to whole sectors and the clipped length reported: **the length need not be a multiple of 2048** (Halo 2 reads its map files'
  tails with lengths such as 0x27600 and shows "disc dirty or damaged" when that fails). Ours checks only the offset's sector alignment for non-cached reads,
  and only after the end-of-file test: after a non-cached read of a file's tail the position is the unaligned file size, and the next read must return
  STATUS_END_OF_FILE (Brute Force copies its .tgz archives to Z: until it sees it; an invalid parameter there ended its copy threads and left it on "Loading"
  for ever).
- **Read completion: which reads return STATUS_PENDING** (4627 XDVDFS read 0x8002b430, CdRom READ 0x80025d9a, completion routine 0x8002ce39; 5838
  0x8002b941, 0x8002605f, 0x8002b90a; the same in both). The file system never decides to pend. A read that passes the checks above and is **non-cached**
  (IRP_NOCACHE: NtReadFile sets it for a file object with FO_NO_INTERMEDIATE_BUFFERING, NtReadFileScatter always) or is on the **volume** handle is passed
  down on the same IRP to `\Device\CdRom0`: the disc offset is the file's first sector × 2048 + the offset, the transfer is the clipped length rounded up to
  2048, and the dispatch returns what IofCallDriver returns. The CdRom READ dispatch returns **STATUS_PENDING for every non-zero read it accepts**: it marks
  the IRP pending and queues it on the IDE channel before any data moves, so a later drive error arrives through the completed IRP (status block, event,
  APC), never as the return value. Cached reads never pend.

  | Read | Returned | Completed |
  |---|---|---|
  | dismounted, directory, length 0, at or past the end of the file | the error (success with 0 bytes for length 0) | in the dispatch |
  | cached (no IRP_NOCACHE), any file object | the copy's status | in the dispatch, through the file system cache (a direct middle part is waited for) |
  | non-cached or volume, refused by the CdRom (odd buffer, offset not a 2048 multiple, past the media) | STATUS_INVALID_PARAMETER | by the CdRom, at once |
  | **non-cached or volume, accepted** | **STATUS_PENDING**, synchronous file objects too | by the IDE channel (a synchronous caller waits, spec 04b) |

  - The completion routine is installed only when the length was clipped or the file object has FO_SYNCHRONOUS_IO, and runs on success only: it passes the
    pending mark up, sets Information to the clipped length and, for FO_SYNCHRONOUS_IO, CurrentByteOffset to offset + clipped length. Without it
    (asynchronous file object, length not clipped) Information is the CdRom's: the transfer rounded up to 2048.
  - Titles depend on it: a title copies a disc archive to its Z: cache with asynchronous non-cached reads of 0x20000 bytes and an event, and advances only on
    a read that returns STATUS_PENDING. A read completed at once with success stalled its copy after the first 1 MB; the cache it had already marked valid then
    held zeros, and the title restarted itself on every launch.
  - **Ours:** XDVDFS and UDF reads non-cached data synchronously, then complete the request as a pended one (STATUS_PENDING returned, the result in the
    IRP) when the file object is asynchronous; a synchronous file object gets the final status, as the I/O manager's wait gives the reference's caller. The
    virtual disc that stands in for `\Device\CdRom0` (spec/oxos_internal/16) returns STATUS_PENDING for every non-zero read it accepts, as the CdRom.
- **Mounting (reference 0x800183a3):** CD_ROM devices try **XDVDFS first** (0x8002aca0), then UDF (0x8002c0dc, spec
  04d) only when XDVDFS returns STATUS_UNRECOGNIZED_VOLUME; any other failure, with a whole-device open, mounts
  RAW. (Earlier versions of this spec had the order reversed.)
- XDVDFS mount: authenticate (IOCTL 0x24080, result ignored), drive geometry (0x2404C; failure fails the mount), then the volume descriptor at sector 32. No
  TEST UNIT READY.

## 3. RAW file system
- Mounted when a whole device is opened and no file system recognises it: always for the RAW_MOUNT_ONLY whole disk (Partition0). Only the empty name opens, with
  disposition OPEN/OPEN_IF and per-volume share access. Reads, writes, flush and device controls go to the device unchanged.

## Object manager fix found here
- A trailing backslash after a device name reaches the parse procedure as `\` (root directory); without it the name is empty (volume open).
