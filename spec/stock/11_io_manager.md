# Spec 11 — I/O manager (xboxkrnl 1.0.4627.1)

Clean-room behavioural spec. Evidence: batch_decompile `ev_6c1985b0…` (IoCreateFile, IopParseDevice, NtReadFile), `ev_96a78746…` (IopCompleteRequest, file
Close/Delete/Parse, IopSynchronousServiceTail, IopMountDevice), `ev_be4317fc…` (IoCheckShareAccess, IoDeleteDevice, IoStartPacket/IoStartNextPacket,
IoSetIoCompletion, NtRemoveIoCompletion, IoSynchronousDeviceIoControlRequest, IoBuildAsynchronousFsdRequest), `ev_1d6a3bf8…` (NtUserIoApcDispatcher,
NtQueryInformationFile, NtSetInformationFile, NtDeviceIoControlFile), plus the M3b-prep decompiles of IofCallDriver, IofCompleteRequest, IoAllocateIrp,
IoBuildDeviceIoControlRequest and IoCreateDevice. Structure layouts follow nxdk where they agree with the offsets used by the code. **Status: implemented
(milestone 3b).**

## 1. Structures
- **DRIVER_OBJECT** (0x44): DriverStartIo, DriverDeleteDevice, DriverDismountVolume, MajorFunction[14].
  Xbox major numbers: CREATE 0, CLOSE 1, READ 2, WRITE 3, QUERY_INFORMATION 4, SET_INFORMATION 5, FLUSH_BUFFERS 6, QUERY_VOLUME_INFORMATION 7, DIRECTORY_CONTROL
  8, FILE_SYSTEM_CONTROL 9, DEVICE_CONTROL 0xA, INTERNAL_DEVICE_CONTROL 0xB, SHUTDOWN 0xC, CLEANUP 0xD.
- **DEVICE_OBJECT** (0x48): Type 3, Size, ReferenceCount +4, DriverObject +8, **MountedOrSelfDevice +0xC**, CurrentIrp +0x10, Flags +0x14, DeviceExtension
  +0x18, DeviceType +0x1C, StartIoFlags +0x1D, StackSize +0x1E, DeletePending +0x1F, SectorSize +0x20, AlignmentRequirement +0x24, DeviceQueue +0x28
  (KDEVICE_QUEUE, 0xC), DeviceLock +0x34 (synchronization KEVENT), StartIoKey +0x44.
  - Flags: 1 RAW_MOUNT_ONLY (mount skips file systems), 2 EXCLUSIVE, 4 DIRECT_IO (lock caller buffers), 8 HAS_NAME, 0x10 DEVICE_INITIALIZING,
    0x40 SCATTER_GATHER_IO (takes segment arrays as they are; without it they are mapped contiguously).
  - StartIoFlags: 1 inside StartIo, 2 a StartNextPacket was deferred, 4 deferred one is by key.
- **FILE_OBJECT** (0x48): Type 5, access/share bits byte +2 (1 DeletePending, 2 Read, 4 Write, 8 Delete, 0x10/0x20/0x40 SharedRead/Write/Delete), Flags +3,
  DeviceObject +4, FsContext +8, FsContext2 +0xC, FinalStatus +0x10, CurrentByteOffset +0x14, RelatedFileObject +0x1C, CompletionContext +0x20 ({Port, Key}, 8
  bytes, tag 'IoCc'), LockCount +0x24 (−1 = free), Lock +0x28 (synchronization event), Event +0x38 (notification event, the object's wait target:
  IoFileObjectType.DefaultObject = 0x38).
  - Flags: 1 SYNCHRONOUS_IO (create option 0x10 or 0x20), 2 ALERTABLE_IO (0x10), 4 NO_INTERMEDIATE_BUFFERING (option 8), 8 SEQUENTIAL_ONLY (option 4), 0x20
    cleanup sent ("handle created"), 0x40 RANDOM_ACCESS (option 0x800).
- **IO_STACK_LOCATION** (0x24): MajorFunction, MinorFunction, Flags (1 RESTART_SCAN, 2 RETURN_SINGLE_ENTRY, 4 INDEX_SPECIFIED, 0x80 CASE_SENSITIVE),
  Control (1 PENDING_RETURNED; 2 must complete, set by `IoMarkIrpMustComplete`; 0x40 / 0x80 invoke the completion routine on success / error; 0x20,
  "invoke on cancel" in the public headers, is never read by the kernel: there is no cancellation), Parameters (16 bytes), DeviceObject +0x14, FileObject
  +0x18, CompletionRoutine +0x1C, Context +0x20. Parameter overlays:
  - Create {DesiredAccess, Options = Disposition << 24 | CreateOptions, FileAttributes (16), ShareAccess (16), RemainingName}
  - Read/Write {Length, BufferOffset, ByteOffset (8)}
  - QueryFile/SetFile {Length, FileInformationClass, (set) FileObject}; QueryVolume {Length, FsInformationClass}
  - QueryDirectory {Length, FileName, FileInformationClass}
  - DeviceIoControl / FileSystemControl {OutputBufferLength, InputBuffer, InputBufferLength, IoControlCode}
- **IRP** (0x68 + StackSize × 0x24, tag 'Irp '): Type 6, Size, Flags +4, ThreadListEntry +8, IoStatus +0x10, StackCount +0x18, CurrentLocation +0x19 (starts at
  StackCount + 1), PendingReturned +0x1A, Cancel +0x1B, UserIosb +0x1C, UserEvent +0x20, Overlay +0x28 ({UserApcRoutine, UserApcContext} or AllocationSize),
  UserBuffer +0x30, SegmentArray +0x34, LockedBufferLength +0x38, Tail +0x3C. Tail overlays: {DeviceQueueEntry / DriverContext[5] +0x3C, Thread +0x50, ListEntry
  +0x54, CurrentStackLocation / PacketType +0x5C, OriginalFileObject +0x60}, or a KAPC at +0x3C, or CompletionKey at +0x3C.
  - Flags: 1 NOCACHE, 2 PAGING_IO, 4 SYNCHRONOUS_API, 8 CREATE_OPERATION, 0x10 READ_OPERATION, 0x20 WRITE_OPERATION, 0x40 CLOSE_OPERATION, 0x80
    DEFER_IO_COMPLETION, 0x200 UNLOCK_USER_BUFFER, 0x400 scatter/gather (the pages are in SegmentArray; read by the disk and CD-ROM drivers),
    0x800 the segment pages are mapped contiguously at UserBuffer (undone at completion).

## 2. Devices
- `IoCreateDevice(driver, extSize, name, type, exclusive, &dev)`: ObCreateObject(IoDeviceObjectType, size 0x48 + ext, OBJ_PERMANENT if named); zeroed; extension
  follows the object; StackSize 1; flags 0x10 | (exclusive ? 2) | (name ? 8). Mountable types (DISK 7, CD_ROM 2, MEDIA_BOARD 0x3B?, MEMORY_UNIT 0x3A) get a
  DeviceLock and MountedOrSelfDevice = NULL (mounted on first open); everything else gets MountedOrSelfDevice = self. Inserted with bias 1, no handle kept. The
  driver clears DEVICE_INITIALIZING (opens fail with STATUS_NO_SUCH_DEVICE 0xC000000E until it does).
- `IoDeleteDevice` (4627 0x80015E6B, 5838 0x80015FFB): a named device becomes temporary (ObMakeTemporaryObject); at DISPATCH_LEVEL DeletePending = 1.
  If ReferenceCount is 0 the device is unloaded now, otherwise when its ReferenceCount next falls to 0 (a file object on it deleted, a failed open,
  the end of a dismount; 4627 0x80017D12). Unloading (4627 0x80017C73) calls the driver's DriverDeleteDevice(device) when it has one and does nothing
  else, so that routine must drop the object reference itself; only for a driver without one does the I/O manager drop it. None of the kernel's own
  drivers (disk, CD-ROM, FATX, XDVDFS, UDF, RAW) has a DriverDeleteDevice.
- `IoCreateSymbolicLink(link, target)` / `IoDeleteSymbolicLink(link)`: object-manager symlinks (permanent).
- `IoStartPacket(dev, irp, key*)`: at DISPATCH insert the IRP into the device queue (by key if given). If the queue was idle: CurrentIrp = irp and call StartIo
  with StartIoFlags bit 1 set; afterwards run a deferred StartNextPacket. `IoStartNextPacket[ByKey]` from inside StartIo only records the request (bits 2/4);
  otherwise it removes the next IRP (CurrentIrp = NULL if the queue empties) and calls StartIo.

## 3. IRPs
- `IoAllocateIrp(stackSize)`, `IoInitializeIrp(irp, size, stackSize)`, `IoFreeIrp(irp)`.
- `IofCallDriver(dev, irp)` (fastcall): CurrentLocation−−; ≤ 0 → bugcheck NO_MORE_IRP_STACK_LOCATIONS (0x35); the new stack location gets DeviceObject = dev;
  return `dev->DriverObject->MajorFunction[major](dev, irp)`.
- `IofCompleteRequest(irp, boost)` (fastcall; 4627 0x8001647E, 5838 0x8001660E): CurrentLocation > StackCount + 1, or Type ≠ 6 → bugcheck
  MULTIPLE_IRP_COMPLETE_REQUESTS (0x44) with (irp, 0x330, 0, 0). Walk the stack upwards from the current location; while a location is handled, the
  IRP's CurrentLocation and stack pointer already name the next upper one. For each location: a must-complete mark (Control 2) takes 1 off the count
  (`IoMarkIrpMustComplete`); PendingReturned = Control & 1; the completion routine is invoked when Control has 0x80 and the status is negative (error
  or warning), or 0x40 and it is not (`Irp->Cancel` and Control 0x20 play no part). The location's MinorFunction, Flags, Control, Parameters and
  FileObject are cleared (MajorFunction, DeviceObject, CompletionRoutine and Context are kept), before the routine is called; the routine gets the
  next upper location's DeviceObject (NULL at the top), the IRP and its Context, and STATUS_MORE_PROCESSING_REQUIRED (0xC0000016) stops completion
  at once. Without a routine the pending bit is propagated to the next upper location. After the walk CurrentLocation is StackCount + 2, so a
  second completion of the same IRP bug-checks. Then:
  - CLOSE_OPERATION or PAGING_IO: copy IoStatus to *UserIosb, set UserEvent (boost), free the IRP if PAGING_IO; done.
  - UNLOCK_USER_BUFFER: unlock UserBuffer / LockedBufferLength.
  - DEFER_IO_COMPLETION and not PendingReturned: return — the caller finishes the IRP (see §5).
  - Otherwise queue the IRP's Tail.Apc to Tail.Thread (kernel APC IopCompleteRequest, SystemArgument1 = OriginalFileObject, boost). With Cancel set
    this is done at DISPATCH_LEVEL, and a request with Tail.Thread NULL (its thread gave up on it) is dropped instead: the caller's event reference is
    released (when there is an event and a file object and the request is not SYNCHRONOUS_API), the file object's too (unless CREATE), and the IRP is
    freed; no status block, event or APC.
- **IopCompleteRequest** (runs in the issuing thread, APC_LEVEL):
  - error status (severity 3) and not PendingReturned: nothing is reported — the service returned the status synchronously. Drop the file-object reference (not
    for CREATE) and the caller's event reference (unless SYNCHRONOUS_API); unlink from the thread's IRP list; free.
  - otherwise copy IoStatus to *UserIosb; set UserEvent (dropping its reference unless SYNCHRONOUS_API; also set the file's Event + FinalStatus for synchronous
    file objects); with no UserEvent set the file object's Event and
    FinalStatus. Unlink. If UserApcRoutine: reuse the IRP's APC (kernel routine frees the IRP, normal routine =
    UserApcRoutine, context = UserApcContext, SystemArgument1 = UserIosb; UserMode only when the routine is
    `NtUserIoApcDispatcher`, else KernelMode; boost 2). Else if the file has a completion port and UserApcContext ≠ 0
    the IRP itself is queued to the port (CompletionKey = Key, PacketType 0). Else free. Drop the file reference.
- `IoBuildAsynchronousFsdRequest(major, dev, buf, len, offset*, iosb)`: IRP with Thread = current, UserIosb; for anything but FLUSH/SHUTDOWN: UserBuffer = buf,
  Read {len, offset}, locking the buffer for DIRECT_IO devices. `IoBuildSynchronousFsdRequest(…, event, iosb)` additionally sets UserEvent and links the IRP
  into the thread's IRP list (no SYNCHRONOUS_API: a pended error must still wake the event); `IoBuildDeviceIoControlRequest(code, dev, in, inLen, out, outLen,
  internal, event, iosb)` likewise (major 0xA / 0xB, UserBuffer = out).
- `IoSynchronousFsdRequest(major, dev, buf, len, offset*)` and `IoSynchronousDeviceIoControlRequest(code, dev, in, inLen, out, outLen, returned*, internal)`
  build, call, wait on a local event if pending, and return the status (and Information).
- `IoQueueThreadIrp(irp)` (0x80016070) links at the head of the current thread's IRP list, at APC_LEVEL.
- `IoMarkIrpMustComplete(irp)` (4627 0x8001601A, 5838 0x800161AA) sets bit 0x02 in the current stack location's Control byte and, unless it was
  already set, adds 1 to a system-wide count (4627 0x80036834, 5838 0x80037838); `IofCompleteRequest` takes 1 off for each marked location it
  unwinds, and when that brings the count to 0 while a reset or shutdown is pending it resumes the held SMC sequence itself (4627 0x800147DB). The
  SMC's reset and power-off sequence holds its disk flush and its last SMC write back until the count is 0 (spec 12). The only caller in the kernel
  is the hard disk's start routine (4627 0x8002456E): with a reset or shutdown pending it completes the request with STATUS_REQUEST_ABORTED
  (0xC0000240), otherwise it marks every request it starts. **Ours:** accepted and does nothing; OXOS's power-off waits for its own file system's
  requests instead (spec/oxos_internal/58).
- **An ending thread's requests** (0x8001598C, from `PsTerminateSystemThread`, spec 07): every request on its list gets Cancel = 1. No driver in the
  kernel reads the byte and there is no cancel routine: a request completes when its driver completes it. The thread then waits, 100 ms at a time
  (`KeDelayExecutionThread`, kernel mode, not alertable, PASSIVE_LEVEL), until the list is empty; its completion APCs run during the waits. No limit;
  from the 3002nd wait on (about 5 minutes) each wait also gives up on the request at the head of the list (0x80018015), unless its drivers have
  finished with it: Tail.Thread ← NULL and it is unlinked.

## 4. Opening files
- `IoCreateFile(h*, access, attrs, iosb, allocSize*, fileAttributes, share, disposition, createOptions, options)`: with option 0x200 (check parameters) validate
  as NT does; build an OPEN_PACKET on the stack and `ObOpenObjectByName(attrs, NULL, &packet)`. Success (packet consumed by IopParseDevice) → set the file's
  "handle created" flag, return the handle, IoStatus from the packet. `NtCreateFile` / `NtOpenFile` are thin wrappers (NtOpenFile = disposition FILE_OPEN, no
  allocation size).
- **IopParseFile** (FILE type parse): a file handle as RootDirectory → RelatedFileObject; parse its device.
- **IopParseDevice(dev, …, remaining, packet)**: no packet → just reference the device (opening by name returns the device object). Otherwise:
  - DeletePending or DEVICE_INITIALIZING → STATUS_NO_SUCH_DEVICE; exclusive device already referenced and not a relative open → STATUS_ACCESS_DENIED.
  - Mount: while MountedOrSelfDevice is NULL, IopMountDevice (4627 0x800183A3, 5838 0x8001851F) under DeviceLock: a RAW_MOUNT_ONLY device gets no file
    system; a CD-ROM device (type 2) tries XDVDFS, and UDF only when XDVDFS answers STATUS_UNRECOGNIZED_VOLUME (0xC000014F); every other device type
    tries FATX. On any failure, and only when opening the device itself (no remaining name, no related file object), the RAW file system. The mounted
    volume device's ReferenceCount++.
  - Build a create IRP for the volume device (Flags 0x8C, UserIosb = local, AllocationSize in Overlay, Create parameters, Flags |= CASE_SENSITIVE unless
    OBJ_CASE_INSENSITIVE).
  - Create the FILE_OBJECT: Type 5, RelatedFileObject, flags from the options (§1); synchronous files get the Lock event and LockCount −1; DeviceObject = volume
    device; the Event is a notification event.
  - Call the driver; if pending, wait on the file's Event; else complete inline.
  - Failure: the file object is destroyed without a CLOSE IRP, the device reference is dropped, the status returned.
  - Success: the file object is returned (with STATUS_SUCCESS); IoStatus.Information is passed back.
- File object Close procedure (last handle): set "cleanup sent", send IRP_MJ_CLEANUP synchronously (Flags 0x44, acquiring the file lock for synchronous files).
- File object Delete procedure: (cleanup if not sent) send IRP_MJ_CLOSE; free the completion context and its port reference; dereference the device (unload when
  DeletePending and unreferenced).
- `NtDeleteFile(attrs)` / `NtQueryFullAttributesFile(attrs, info)` (4627 0x8001699B / 0x80016A09) make no handle: they call `ObOpenObjectByName`
  with an open packet that has IopParseDevice use a zeroed buffer in the caller's frame as a temporary file object (packet +0x3D delete, +0x3C
  query). Delete: DesiredAccess DELETE, share read | write | delete, FILE_OPEN, create option FILE_DELETE_ON_CLOSE; nothing else is sent, the file
  system deletes at that file object's cleanup. Query: FILE_READ_ATTRIBUTES, same share and disposition; after the create,
  `IoQueryFileInformation(FileNetworkOpenInformation, 0x38 bytes, info)`. Then the temporary file object gets its cleanup and close, the object
  manager makes no handle, and the service returns the create's status (the query's for the query).

## 5. Read/write/control/query services
Common shape: reference the handle as a file object; check access (read for Read, write for Write); for synchronous file objects acquire the file
lock and use CurrentByteOffset when no offset or {−2,−1} (FILE_USE_FILE_POINTER_POSITION) is passed; asynchronous files require an explicit offset
(else STATUS_INVALID_PARAMETER); negative offsets are invalid. Reset the file Event; allocate an IRP for the device's StackSize (failure →
STATUS_INSUFFICIENT_RESOURCES); OriginalFileObject, Thread, UserEvent (referenced event handle, reset), UserIosb, ApcRoutine/Context, UserBuffer;
DIRECT_IO devices lock the buffer. Flags: DEFER_IO_COMPLETION for read, write, scatter/gather, query/set information, query volume, query directory
and FsControl, not for NtDeviceIoControlFile or NtFlushBuffersFile; READ/WRITE_OPERATION and NOCACHE (no-buffering files) for the transfers. Then
**IopSynchronousServiceTail** (4627 0x800181BB, 5838 0x80018337): link to the thread's IRP list, call the driver; a deferred request whose driver
did not return STATUS_PENDING is completed inline (IopCompleteRequest at APC_LEVEL); a non-deferred one is completed by the driver's
`IofCompleteRequest` through the APC. For synchronous files: if pending, wait on the file's Event and take FinalStatus; release the file lock.
Every wait of the I/O manager, the file lock's and the Event's included, is KernelMode and **not alertable**, whatever ALERTABLE_IO says (4627
0x80018A94, 0x8001823D; 5838 0x80018C08, 0x800182F2); the flag is only reported back by FileModeInformation.
- A completion port on the file and an ApcRoutine at the same time → STATUS_INVALID_PARAMETER.
- `NtReadFile`/`NtWriteFile(h, event, apc, ctx, iosb, buf, len, offset*)`; writes at {−1, FILE_WRITE_TO_END_OF_FILE} are passed through.
- `NtReadFileScatter`/`NtWriteFileGather(h, event, apc, ctx, iosb, segments, len, offset*)` (4627 0x80017633 / 0x80017A0A): the file must be opened
  without intermediate buffering and its volume device be of type 8 or 3, else STATUS_INVALID_PARAMETER; IRP Flags 0x491 / 0x4A1. With len ≠ 0 the
  segment array (one page address per element) is copied into pool (tag 'MmSa', SegmentArray = the copy), each page is locked, and for a device
  without SCATTER_GATHER_IO the pages are also mapped contiguously in system PTEs (UserBuffer = the mapping, flag 0x800; no PTEs →
  STATUS_INSUFFICIENT_RESOURCES). `IofCompleteRequest` undoes it (unmap, unlock, free, SegmentArray = NULL; 4627 0x8001E1B6).
- `NtDeviceIoControlFile` / `NtFsControlFile(h, event, apc, ctx, iosb, code, in, inLen, out, outLen)` (one routine, 4627 0x8001825F, 5838
  0x800183DB): major 0xA / 9; no access test; Parameters {outLen, in, inLen, code}, UserBuffer = out; with outLen ≠ 0 and the code's method 1 or 2
  (IN/OUT_DIRECT) the output buffer is locked, whatever the device's flags. Only `NtFsControlFile` sets DEFER_IO_COMPLETION; a device control is
  completed by the driver's `IofCompleteRequest` through the APC.
- `NtQueryInformationFile(h, iosb, info, len, class)` / `NtSetInformationFile`: class > 0x24 or unsupported → STATUS_INVALID_INFO_CLASS (0xC0000003); short
  buffer → STATUS_INFO_LENGTH_MISMATCH (0xC0000004). Handled in the I/O manager without the driver: FilePositionInformation (14) for synchronous files;
  FileModeInformation (16) (get/set the SYNCHRONOUS/ALERTABLE/SEQUENTIAL flags); FileAlignmentInformation (17); FileCompletionInformation (30, once only: {Port
  handle, Key}). The rest become IRPs; synchronous-API calls on asynchronous files wait on a local event.
- FileRenameInformation (10, {BOOLEAN ReplaceIfExists; HANDLE RootDirectory; OBJECT_STRING FileName}): when the name starts with `\` or RootDirectory is set,
  the I/O manager first opens the target's directory with `IoCreateFile(&h, SYNCHRONIZE | FILE_WRITE_DATA (0x100002), {RootDirectory, &FileName,
  OBJ_CASE_INSENSITIVE}, iosb, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN, FILE_OPEN_FOR_BACKUP_INTENT (0x4000), 0x105)` (options:
  IO_NO_PARAMETER_CHECKING | IO_OPEN_TARGET_DIRECTORY | IO_FORCE_ACCESS_CHECK, so the create stack location has SL_OPEN_TARGET_DIRECTORY and the file system
  opens the parent and reports whether the final name exists). The target file object must be on the same device as the file, else the handle is closed and the
  call fails with STATUS_NOT_SAME_DEVICE (0xC00000D4). The file object goes to the driver in `Parameters.SetFile.FileObject`; the handle is closed when the
  request is done. A plain name (no `\`, no RootDirectory) goes to the driver with no target object and renames in place (4627 NtSetInformationFile 0x80016F61,
  target open 0x80017D42).
- `NtQueryVolumeInformationFile(h, iosb, buf, len, class)` (4627 0x80017318, 5838 0x8001749A), before the handle is looked at: class ≥ 9, 0 or 2 →
  STATUS_INVALID_INFO_CLASS (0xC0000003); len below the class's minimum → STATUS_INFO_LENGTH_MISMATCH (0xC0000004); minimum lengths for classes 1, 3-8
  (table 4627 0x80010C10): 24, 24, 8, 16, 48, 32, 64. After the handle, class 6 needs read access (STATUS_ACCESS_DENIED). Then the common shape,
  major 7, Parameters {len, class}, UserBuffer = buf.
- `NtQueryDirectoryFile(h, event, apc, ctx, iosb, buf, len, class, mask, restart)` (4627 0x80016BDC): no class or access test (the file system answers
  an unsupported class); the common shape, major 8, MinorFunction 0, Parameters {len, mask, class}, stack Flags RESTART_SCAN when restart is set and
  nothing else (the I/O manager never sets RETURN_SINGLE_ENTRY or INDEX_SPECIFIED), UserBuffer = buf.
- `NtFlushBuffersFile(h, iosb)` (4627 0x80016AA4): major 6, no parameters, no DEFER_IO_COMPLETION, and no access test of the handle (observed on the
  4627 kernel with OXOS's conformance title, 2026-12-10: through a handle opened for reading, a folder's and the volume's it succeeds and writes the
  status block; a disc file's is STATUS_INVALID_DEVICE_REQUEST).
- On an asynchronous file the volume query and the flush are synchronous-API requests: a local event and status block, waited on and copied back.
- `IoQueryFileInformation` / `IoQueryVolumeInformation(fileObject, class, len, buf, &returned)`: kernel callers with a file object.

## 6. Completion ports
- `NtCreateIoCompletion(h*, access, attrs, count)`: object type IoCompletionObjectType (KQUEUE body, 'Comp'); Delete runs the queue down and frees the entries
  (IRPs or mini packets).
- `IoSetIoCompletion(port, key, apcCtx, status, info)` / `NtSetIoCompletion(h, …)`: queue a 0x1C mini packet (tag 'Icp ', PacketType 1: {ListEntry, PacketType,
  Key, ApcContext, Status, Information}).
- `NtRemoveIoCompletion(h, &key, &apcCtx, iosb, timeout*)`: KeRemoveQueue (kernel mode); STATUS_TIMEOUT / STATUS_USER_APC are returned as is; an IRP entry
  reports {CompletionKey, UserApcContext, IoStatus} and is freed.
- `NtQueryIoCompletion(h, info)` → {Depth = current entry count}.

## 7. Implementation notes
- Self-tests (`tests/kernel_self_tests/io_manager.cpp`) drive a RAM-disk test driver and a StartIo-queued device: open through `\??\R:`, sync/async/pended I/O,
  APC routine, completion port, IOCTLs, relative open, share access, exclusive devices, cleanup/close accounting and device deletion.
- Open question for M4: drive-letter links whose target is a path *inside* a device (`D:` → a title directory) need reparse with the link's remaining target;
  today links resolve to target objects only.
- Our kernel registers file systems through an internal mount table (FATX/XDVDFS/RAW land in milestone 3c); with none, mounting fails with
  STATUS_UNRECOGNIZED_VOLUME (0xC000014F).
