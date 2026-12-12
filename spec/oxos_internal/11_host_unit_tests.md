# 11. Host unit tests of the core runtime

OXOS addition, a development aid. The kernel's core sources run as a 32-bit Linux program with GoogleTest, so the memory manager, dispatcher, object manager and
run-time library are tested directly on a PC, in seconds, with coverage. Implemented 2026-10-23. Since 2026-12-10 the I/O manager and the hard disk's file
system driver run there too, over a disk held in memory (§6). User guide: `tests/unit/README.md`.

## 1. What is built
- The kernel's own sources, unchanged apart from `XK_HOST_TEST` hooks (§4): `core/` (APCs, bug checks, clock, DPCs, events, IRQL and interrupts, FPU state,
  queues, scheduler, threads, system threads, timers, waits, processor tables), `memory/` (all), `objects/` (all), `runtime/` (all but `int64.cpp`),
  `hardware/chipset/interrupts_timers.cpp`; and the code the kernel shares (`shared/`, built as the kernel builds it): `graphics/vector_renderer.cpp` and
  `ini_file/` (the line reader and the parsers of `oxos_settings.ini`, `oxos_extensions.ini`, `oxos_title_patches.ini`).
- For the file system tests (§6), also unchanged: `io/` (all: devices, file objects and the Nt file services, IRPs), `filesystems/cache.cpp`, `mount.cpp`
  and `raw.cpp`, and the hard disk's driver `filesystems/hddfs/` (all: the requests, the volume layer, FATX and exFAT directories and mounts, the exFAT
  formatter) with `storage/disk_format.cpp`.
- 32-bit (`-m32`): the kernel's types assume 32-bit `long` and pointers. Kernel sources keep `-ffreestanding`, `-fno-builtin`, no SSE/MMX, as the real build.
- Linked statically and not position independent: no shared libraries or binary in the kernel's address windows.
- Each run boots the kernel once; the tests run in order on one kernel thread (§3) and leave the kernel as they found it (pages, pool, handles, queues).

## 2. The fake CPU (`tests/unit/host/hostcpu.cpp`)
- **Privileged instructions** fault in user mode (SIGSEGV). The handler decodes and emulates: `cli`, `sti` (with its one-instruction shadow before `hlt`),
  `hlt`, `in`/`out` (8/16/32 bits, immediate or DX port), `invlpg`, `wbinvd`/`invd`, `mov` to/from CR0/CR2/CR3/CR4 and DR0-DR7, `rdmsr`/`wrmsr`,
  `lgdt`/`lidt`/`ltr`.
- **The interrupt flag** is the harness's: user mode cannot change EFLAGS.IF, and `pushfl`/`popfl` do not fault, so the kernel saves and restores it only
  through `arch.h`'s `save_flags_cli`/`restore_flags` (host versions call the harness); the host context switch (`host_asm.S`) saves it where the kernel saves
  EFLAGS.
- **Interrupts** are delivered synchronously: when the flag turns on with an unmasked IRQ pending (`sti`, `restore_flags`), at `hlt`, and when a test advances
  the fake time. The handler pushes the interrupted EIP on the interrupted stack and continues in a trampoline that calls `KiDispatchHardwareInterrupt` there,
  outside the signal handler. Masking follows the fake 8259's IMR, as programmed by the kernel.
- **Asynchronous interrupts** (the `Stress.*` tests): a real-time signal stands for the PIT and takes the clock interrupt at whatever kernel instruction it
  lands on (only kernel code: the kernel library is linked into a section of its own, `host/kernel_text.ld`); with the interrupt flag off it stays pending.
  `OXOS_STRESS_SECONDS` sets the length; `OXOS_KERNEL_OPT=-O2` builds the kernel sources at the console build's optimisation.
- **Time**: the PIT interrupt (IRQ 0) once per fake millisecond; `hlt` with nothing pending advances one tick; the ACPI PM timer (port 0x8008) follows the fake
  time. `SkipTime` moves the PM timer without clock interrupts.
- **Devices**: master/slave 8259 (ICW sequence, IMR, ISR reads), ELCR, CMOS/RTC (index 0x70/0x72, data 0x71), PCI configuration (host bridge register 0x84),
  MSRs (a table), everything else reads as all ones.
- **Bug checks**: `KeBugCheckEx` calls the harness first (host builds); a test may catch it (`EXPECT_BUGCHECK`), otherwise the run ends with the code and the
  kernel log.
- **Deadlocks**: 600 s of fake idle time within one test end the run with the test's name.

## 3. The fake MMU
- Physical RAM is a 64 MB `memfd`; addresses from 64 to 128 MB wrap to it (a 64 MB console); the GPU window 0xFD000000-0xFDFFFFFF is a second, zeroed `memfd`;
  anything else reads as zeros.
- The kernel's windows are reserved `PROT_NONE` at start-up: 0x00010000-0x07FFFFFF and 0x70000000-0x7FFFFFFF (title space), 0x80000000-0x8FFFFFFF (physical
  map), 0xC0000000-0xC03FFFFF (page-table self-map), 0xD0000000-0xD7FFFFFF (system PTEs, committed from the bottom), and the GPU window.
- A fault in a window walks the kernel's page tables from the fake CR3 (4 KB and 4 MB pages) and maps the page with the PTE's write permission: a TLB fill. A
  not-present or write-protected translation is a kernel page fault: the run ends with the address and stack.
- `invlpg` unmaps the page, a CR0/CR3/CR4 write unmaps all: TLB flushes. A missing invalidation therefore behaves as on hardware (the stale translation stays).
- Boot (`host/boot.cpp`) recreates what the 2BL leaves (spec/stock/01, `kernel/boot/bl.cpp`): its page directory at 0xF000, a PE header at 0x10000 for the image
  extent, CR3 = 0xF000; then the kernel's own start-up: `core::InitializeProcessor`, PIC and PIT, `memory::InitMemoryManager`, DPCs, timers, scheduler,
  `objects::InitObjectManager`, the clock IRQ. GoogleTest runs on a kernel thread (priority 8, 1 MB stack); the boot thread becomes the idle thread. That
  thread first starts the I/O manager (`io::InitIoSystem`: the file system cache with its 16 pages, the driver's lock), registers the file systems
  (`filesystems::InitFileSystems`) and creates the fake disk's `\Device\Harddisk0`.

## 4. Kernel changes for it (behaviour unchanged on the console)
- `types.h`: GNU calling-convention attributes and 8-byte-aligned 64-bit types under `XK_HOST_TEST` (the Windows layout the structure asserts expect; i386 Linux
  aligns them to 4).
- `arch.h`: host `save_flags_cli`/`restore_flags`; every flag save/restore in the kernel goes through them.
- `runtime/memory.cpp`: the kernel's `memset`/`memcpy`/`memmove` are `Xk_*` in host builds (the C library has its own).
- `runtime.h`: the C library's `size_t` in host builds.
- `memory/init.cpp`: the RAM probe uses the 0x80000000 alias (the same physical addresses as the 2BL's identity map; page 0 cannot be mapped in a Linux
  process).
- `core/processor.cpp`: no segment reload in host builds.
- `core/bugcheck.cpp`: the harness hook (host builds only).

## 5. Not covered
- Code that needs devices or the boot path: HAL (other than the PIC/RTC), the IDE driver and the disk's layout reader (`hardware/ide/`,
  `storage/disk_layout.cpp`: the fake disk stands in for both, §6), the DVD's file systems, the XBE loader, video, start-up (`startup.cpp`), the double-fault
  and NMI tasks (hardware task switches).
- The console's own CPU behaviour: the start-up freeze of 2026-10-23 came from the Pentium III code generation (the kernel is now built for a plain Pentium),
  which no host test can see.

## 6. The hard disk's file system driver on a fake disk
The driver (`kernel/src/filesystems/hddfs/`, spec/stock/04b, spec/oxos_internal/07) is tested through the calls titles make, on a disk in memory, and every
write it makes is a point where the power may go.

- **The fake disk** (`tests/unit/host/fake_disk.cpp`) takes the IDE driver's place. A `DiskImage` holds the disk's content sparsely (4 KB pieces; what was never
  written reads as zeros), so a 1 GiB disk costs what is on it. `\Device\Harddisk0` is an object with a parse routine, as the IDE driver's: `PartitionN`
  leads to a device object whose READ, WRITE, FLUSH and the two device controls of a mount (drive geometry, partition information) work on the image and
  complete before they return, with the IDE driver's rules (whole sectors, inside the device, no scatter/gather). The file system reaches it as it reaches
  the real devices: `IoSynchronousFsdRequest` from the driver and from the file system cache.
- **The layout** is what the test says, not read from the disk: `InsertFATXDisk` makes one FATX partition device; `InsertEXFATDisk` makes the exFAT volume's
  device (from the 4 KB disk boundary at or before the volume, as spec 05 §4) and the six folder partitions, and sets the layout reader's variables
  (`storage::DiskHasEXFATLayout`, `EXFATVolumeDevice`, `EXFATVolumeBias`); `hardware::ide::FolderOfPartition` is the fake's. `EjectDisk` dismounts every
  volume, drops the cached blocks of the exFAT disk's key, clears `EXFATDisk->Mounted` and deletes the devices, so each test starts from its own disk.
- **The write log:** between `StartDiskLog` and `StopDiskLog` every write is kept in order (sector, count, data) with the return addresses of the calls that
  led to it, which the debug information turns into the driver's functions and lines. A request that reaches outside its device is refused, as the IDE
  driver refuses it, and listed.
- **The power-cut check** (`CutPowerAtEveryWrite`, `tests/unit/hddfs_test.h`): an operation runs with the log on; then, for n = 0 to the number of writes,
  the disk before the operation plus the first n writes is the disk a power cut after n writes leaves. Each is checked and judged against the volume before
  the operation.
- **The volume check** (`tests/unit/host/volume_check.cpp`) is written from the formats, not from the driver. It walks the directories and gives each file
  its clusters (exFAT: the consecutive run or the FAT chain as far as the length needs it, spec 07 §2.0a; FATX: the chain to its end mark), and finds:

  | State | What |
  |---|---|
  | `CLEAN` | nothing |
  | `LEAK_ONLY` | clusters marked used (exFAT: the bitmap; FATX: the FAT) that nothing names |
  | `TWO_NAMES` | the file the operation renames under its old and its new name, both entries whole, with the same first cluster and size |
  | `DAMAGE` | anything in the list below |

  Damage is: an entry that names a cluster marked free or one outside the volume; a cluster in two files; a chain shorter than the length needs, or one
  that loops; an exFAT entry set with a wrong checksum, missing entries, a first cluster without a length or a length without a first cluster; a file or
  folder that was there before the operation and is gone, or whose size or data changed, though the operation was not to delete or change it.

  An exFAT volume is also written to a file and given to the host's `fsck.exfat -n` when that is installed: it may report a problem only where the check
  reports one. (It reports no leaks, and it reports a FAT chain longer than the length, which the check counts as a leak.)
- **Damaged entry sets:** for an exFAT entry set marked contiguous whose first cluster or length is outside the cluster heap, the tests compare every write
  of a delete and of an overwrite with the disk before it: no byte may change outside the FAT entries of the heap's clusters, the bitmap's bits for them, and
  the file's own folder.
- **Known defects** are expectations of today's state, named by the `TODAY_...` constants of `tests/unit/test_hddfs_exfat.cpp` and `test_hddfs_fatx.cpp`, each
  with the state it should be.
