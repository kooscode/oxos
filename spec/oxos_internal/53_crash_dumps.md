# 53. Crash dumps: oxos_gdb saves the console's memory at a bug check

Status: implemented 2026-12-03. Code: `kernel/extensions/oxos_gdb/crash_dump.cpp` (the files and the writer), `oxos_gdb.cpp` (its debugger hooks), the
kernel's exports 414 and 415 (`kernel/src/user_interface/error_screens.cpp`, `kernel/src/filesystems/hddfs/dispatch.cpp`), `tools/oxos_crash_dump.py` (the
PC side). Test: `make -C kernel test_crash_dump` (`tests/crash_dump_test.py`, with the test extension `tests/extensions/crash_now.cpp`).

## 1. What it is
A user who can reproduce a crash turns one setting on, reproduces it, and gets a file the developer opens in gdb: every thread's backtrace, variables, the
title's memory. No PC needs to be connected at the crash (with one connected, gdb attaches after a crash anyway: spec 51 §2.2).

## 2. The user's decisions (2026-12-03)
| Decision | |
|---|---|
| An option of `oxos_gdb`, not an extension of its own | `save_crash_dump = yes` in `C:\OXOS\extensions\oxos_gdb.ini`, off by default |
| The space is reserved, never written ahead of time | the file is made at its full size at a title's start; only a crash writes its contents |
| A saved dump is never overwritten | at the next start it is renamed after its crash's date and time; 5 kept by default, the oldest deleted |
| The reserved file is never taken for a dump (2026-12-04) | it has its own name (`oxos_next_crash_dump.reserved`): every `.crash` file is a dump; the date and time in a dump's name tell which crash it is. Renamed at the next start, not at the crash: the file system cannot run then, and a directory entry written by hand could damage the disk |
| Short texts, no path on the screen | §6 |
| Nothing is left out | the dump holds all of memory as it was, the console's keys included ("this is a 25 year old system ... the more accurate information the better") |
| Polled DMA | after a pilot of the polled writer on the consoles (§10) |

## 3. Settings (`oxos_gdb.ini`)
| Key | | Default |
|---|---|---|
| `save_crash_dump` | `yes`: after a crash, the console's memory is saved to `C:\OXOS\crash\` (the size of its memory: 64 MB, or 128 MB) | `no` |
| `crash_dumps_kept` | saved dumps kept, 1 to 9; the oldest is deleted | 5 |

Read when `oxos_gdb` is enabled in `oxos_extensions.ini`. With `save_crash_dump = no` nothing in `C:\OXOS\crash\` is touched.

## 4. Files
| File | What |
|---|---|
| `C:\OXOS\crash\oxos_next_crash_dump.reserved` | the reserved file: the 16 KB header (§7) + all of the console's memory (64 MB: 67 125 248 bytes; 128 MB: 134 234 112); after a crash, the dump until the next start |
| `C:\OXOS\crash\oxos_crash_dump_YYYY-MM-DD_HH-MM-SS.crash` | a saved dump, named after its crash's date and time from its header (the console's clock: UTC); 41 characters, so FATX's 42 leave room for a letter (`...-31b.crash`) when two crashes have the same second (a clock never set) |

## 5. At each title's start (`oxos_gdb`'s `Start`, `save_crash_dump = yes`)
1. `C:\OXOS\crash\` made when missing; the reserved file's state read (its header's first sector) and its size.
2. **State `COMPLETE`** (the last crash's dump): renamed `oxos_crash_dump_YYYY-MM-DD_HH-MM-SS.crash` (its header's crash time,
   `RtlTimeToTimeFields`); the kept dumps sorted by name (their dates in order) and the oldest deleted until `crash_dumps_kept` remain; the toast
   **`Crash Dump Available!`**.
3. **No file, or not header + memory size** (first use, a deleted file, a console whose memory changed): made by setting its end of file
   (`FileEndOfFileInformation`): OXOS's disk drivers then allocate the clusters without writing them (exFAT records the valid length as the whole length).
   **Not possible** (no space): the toast **`Crash Dump Disabled - Disk Full!`**, no dump this launch.
4. Its place on the disk from export 415: at most 16 runs. More (a fragmented FATX file): made once more; still more: as no space.
5. The writer's memory taken: 16 KB for the header and a page for the bus master's region table, in system memory (`MmAllocateSystemMemory`), as
   spec 34 §8.2 asks of what an extension keeps while a title runs: pages a title's contiguous claim may move, never in its way. The bus master reads them
   only at the crash, so the writer reads their physical addresses then, the header a page at a time. The header's fixed fields filled,
   the first sector written `RESERVED` when the file is new or was left `WRITING`. Freed at `Terminate`.

A few milliseconds when nothing changes; the log says `Crash dumps on: 64 MB reserved in N run(s).`

## 6. At a crash
`KeBugCheckEx` calls the debugger's `StopOnBugCheck`, draws the bug-check screen, then calls `WaitAfterBugCheck` (spec 51 §2.2). The screen ends in two
status lines (spec 29 §3), the first centred at the size of its title ("OXOS KERNEL PANIC"), the second centred at the size of its other lines; without a
dump they say `SAFE TO POWER OFF` / `Take a photo and submit a GitHub Issue` `oxos_gdb`'s hooks pass every call on to its gdb stub as before, and:
1. **At `StopOnBugCheck`**, before the screen is drawn: no dump when gdb is attached (the developer looks at the console itself) or the start reserved
   nothing. Otherwise the dump is announced: the screen comes up with `DO NOT POWER OFF` / `Saving Crash Dump : 00%` (export 414 before the screen is up),
   never with `SAFE TO POWER OFF` first.
2. **At `WaitAfterBugCheck`**, before the stub's wait for gdb, when announced: the header filled (§7), the processor's caches written back (`wbinvd`), the
   IDE channel reset and the dump written with polled DMA (§8); the percentage counts up in two digits (`00%`, so the centred line keeps its place; at most
   four times a second, and 100).
3. Then `SAFE TO POWER OFF` / `Crash dump saved - please submit GitHub Issue`, or `SAFE TO POWER OFF` / `Crash dump failed - Take a photo instead` (a disk
   error or a timeout; the header stays `WRITING`). A line holds 45 characters at that size: the first is exactly that.
4. The stub's wait for gdb, as before: a gdb connecting later still sees the console as it crashed.

Time: 64 MB in 4.5 s on the consoles' hard disks with 64 KB commands (§10); with the writer's 128 KB commands, 2.1 s on the 1.6's SSD.

The hooks also keep the frame of an exception nothing handled (`StopOnUnhandledException`): bug check 0x1E's crashing context.

## 7. The file
Little-endian; the header in the first 16 KB, then physical memory from address 0, every page.

| Offset | Size | Field |
|---|---|---|
| 0x000 | 8 | `OXOSCRSH` |
| 0x008 | 4 | format version, 1 |
| 0x00C | 4 | state: 1 `RESERVED`, 2 `WRITING`, 3 `COMPLETE` |
| 0x010 | 4 | header size, 0x4000 |
| 0x014 | 4 | memory size in bytes |
| 0x018 | 32 | the kernel's version text |
| 0x038 | 4, 4 | the kernel image's PE time stamp and checksum: which `oxoskrnl_*.elf` matches |
| 0x040 | 4 + 16 | the bug check's code and four parameters (`KiBugCheckData`) |
| 0x054 | 8 | the console's clock at the crash (`KeQuerySystemTime`) |
| 0x05C | 4 | the title ID (its XBE header's certificate, +8), 0 when none |
| 0x060 | 64 | the title's XBE path (`XeImageFileName`) |
| 0x0A0 | 16 | CR0, CR2, CR3, CR4 |
| 0x0B0 | 4 | the IRQL at the crash |
| 0x0B4 | 4 | the current thread (KTHREAD) |
| 0x0B8 | 4, 4 | thread records, image records |
| 0x0C0 | 4 | the crashing context's kind: 1 the exception's frame (bug check 0x1E), 2 the bug check's own caller |
| 0x0C4 | 64 | the crashing context: eax ecx edx ebx esp ebp esi edi eip eflags cs ss ds es fs gs (gdb's order) |
| 0x200 | 64 x 76 | threads (the debug port's list): KTHREAD, state, priority, the 16 registers (the current thread: the crashing context; the others: where they were switched out) |
| 0x1600 | 36 x 24 | images: name (16 bytes: `oxoskrnl`, `title`, `kernel_modules`, an extension's section), base, SizeOfImage |

## 8. The writer (in `oxos_gdb`, interrupts off, no kernel services)
The kernel's disk driver works with interrupts and IRPs, so the crash path drives the primary IDE channel itself (0x1F0-0x1F7, control 0x3F6, bus master
0xFF60/0xFF62/0xFF64):
1. The bus master stopped, its interrupt and error bits cleared; the channel reset (SRST with nIEN, then nIEN), until not busy (at most 31 s).
2. The drive's transfer modes as the kernel sets them at the cold boot (`SET FEATURES` PIO 4 0x0C, UDMA 2 0x42), then nIEN off, so the bus master's status
   shows each transfer's end (the processor's interrupts stay off).
3. The file's sectors in order, at most 256 a command: the header's 32 from its buffer, then memory straight from its physical pages (no copy). A region
   table entry per piece, never across a 64 KB boundary; `WRITE DMA` (0xCA), or `WRITE DMA EXT` (0x35) at or above sector 2^28; the bus master started;
   its status and the drive's polled (each wait at most 5 s).
4. The header's first sector again, `COMPLETE`, and `FLUSH CACHE` (0xE7) or `FLUSH CACHE EXT` (0xEA).

## 9. The kernel's part
OXOS API exports for extensions (spec 34 §9.1), `cdecl`:
| Ordinal | Export | |
|---|---|---|
| 414 | `void oxos_bug_check_status(const char *Line1, const char *Line2)` | `user_interface::ShowBugCheckStatus`: the bug-check screen's two status lines, centred: the first at the title's size, the second at the other lines' size, drawn again only where a character changed while its length stays (a counting percentage does not flicker). Before the screen is up (a debugger's `StopOnBugCheck`): the lines it comes up with instead of its default. Serial builds log each new first line (`bug check status: ...`) |
| 415 | `NTSTATUS oxos_file_sectors(HANDLE File, OXOS_SECTOR_RUN *Runs, ULONG MaxRuns, ULONG *Count)` | `filesystems::GetFileSectors`: an open file's place on the hard disk as runs of absolute sectors (`{ULONGLONG FirstSector; ULONG Sectors;}`, `oxos_sdk.h`), in file order, contiguous clusters merged; FATX and exFAT; `STATUS_BUFFER_TOO_SMALL` (with `*Count` the runs needed) beyond `MaxRuns` |

Resident cost checked with `make test_memory`: a title still gets 16 212 pages.

## 10. The pilot (2026-12-03): the writer on the consoles
A pilot kernel and extension wrote a 64 MB file with a pattern through the file system, took its sectors from export 415, checked 66 of them raw on the
whole disk before arming, bug-checked, and at the crash wrote the whole file raw with another pattern (each sector its index and sector number); after a
power cycle every sector was read back and checked.

| Console (disk) | Mode | 64 MB took | Result |
|---|---|---|---|
| 1.6 (exFAT, 1 run) | PIO, `WRITE SECTORS` sector by sector | 37.3 s (1.8 MB/s: the controller's PIO timing) | every sector right |
| 1.6 | `WRITE MULTIPLE` | 37.5 s | right; the drive allows 1 sector a block (IDENTIFY word 47) |
| 1.6 | polled DMA, 64 KB a command | 4.6 s (14.7 MB/s) | right |
| 1.6 | polled DMA, crashing during a thread's back-to-back 1 MB reads (the kernel's DMA running) | 4.5 s | right |
| 1.4 (exFAT) | polled DMA, disk busy | 4.5 s (14.9 MB/s) | right |
| debug kit, 128 MB (exFAT) | polled DMA, disk busy, `WRITE DMA EXT` and `FLUSH CACHE EXT` at every sector | 4.6 s | right |
| xemu (FATX, the file in 2 runs) | polled DMA | (no real disk timing) | right, across both runs |

The channel reset took 0-8 ms; no drive error in any run; every disk was normal after the power cycle.

## 11. On the PC: `tools/oxos_crash_dump.py` and the debug symbols zip
**Debug symbols (2026-12-03, the user's design):** every release uploads `oxos_vX.Y.Z_debug_symbols.zip` beside its zip (`make release VERSION=X.Y.Z`,
`tools/make_debug_symbols.py`; its README is `kernel/settings/debug_symbols_readme.md`), so a dump from any release reads back to source lines and variables
with the release's tag checked out. Users never need it.
| Piece | How |
|---|---|
| The kernel's debug information | every kernel build compiles with DWARF (`-g -gdwarf-4`, linkage names left out so gdb names functions from the source), links once with it (`/DEBUG:DWARF /OPT:REF /OPT:ICF`: lld keeps unused code and folds nothing under /DEBUG unless told), and the BIOS packs that link stripped (`oxoskrnl.exe`): `oxoskrnl.dwarf.elf`, the same link as ELF, has its addresses by construction. The kernel modules the same (`kernel_modules.dwarf.elf`) |
| What it costs | the debug information changes code (LLVM's x86 backend then drops a call's argument with `addl $4,%esp`, not a 1-byte `popl`), and the DWARF link's longer header table starts the sections 0x100 later; checked with test_memory: still 16 212 pages for a title. Compiled with the debug information, a build without it would not be the same code, so every build has it |
| Backtraces | this target's DWARF has no unwind tables: gdb walks frames by EBP and each function's first instructions, so functions set up EBP at their entry (`-mllvm -enable-shrink-wrap=false`: 63 kernel functions did it later, 8 bytes more code) and extensions get frame pointers too |
| OXOS's extensions | `sdk/oxos_extension.mk` with `OXOS_OBJCOPY` and `OXOS_GNU_OBJCOPY` (OXOS's own builds): the same, `NAME.xos` the stripped link (its symbol table kept for live gdb), `NAME.dwarf.elf` beside it; no extension took another page. Without them (other developers' builds) as before |
| Source paths | named under `/oxos` (`-fdebug-prefix-map`): the zip names no folder of the PC it was built on; `--source` maps `/oxos` to a checkout |
| Which kernel | `symbols.json` in the zip: each BIOS image's kernel by its PE time stamp, which the dump's header records (§7, 0x038) |

- `report DUMP --symbols ZIP_OR_FOLDER [--symbols MORE] [--source CHECKOUT]`: finds the kernel's symbols by the time stamp (a symbols zip's manifest, or any
  build folder with `oxoskrnl.exe` and `oxoskrnl.dwarf.elf`), each extension's by its name (`NAME.dwarf.elf`, else `NAME.xos` for names), writes the core
  and runs gdb: the cause in words (the bug check by name; for 0x1E the exception, its address as image+offset, and for an access violation whether it read,
  wrote or ran what address), the crashing thread's frames with arguments, source lines and locals (`bt full`), the source around the crash, the
  instructions and registers, and every thread's backtrace (frames in a title without symbols as `title+offset`).
- `info DUMP`: the kernel, the crash's time, the bug check, the title, the control registers, the crashing context, the threads and the images.
- `core DUMP -o OUT.core`: an ELF32 core: a PT_LOAD per range of virtual addresses the page tables at CR3 map to memory (4 KB and 4 MB pages; nothing above
  the memory: device registers, the flash), all pointing into one copy of memory; an NT_PRSTATUS per thread (Linux's i386 layout), the crashing thread first.
  It prints the gdb command line:
  `gdb-multiarch -ex "set osabi GNU/Linux" oxoskrnl_vX.Y.Z.elf -ex "core-file OUT.core" -ex "add-symbol-file OXOS/extensions/NAME.xos -o OFFSET" ...` with each
  extension's offset (its base less 0x10000000, the SDK's link base).
- It refuses a dump that is not `COMPLETE`.

## 12. Cost
| | |
|---|---|
| Titles' memory, `save_crash_dump = no` | nothing |
| ... `= yes` | 20 KB of system memory while `oxos_gdb` is loaded (the header and the region table) |
| Resident kernel | exports 414 and 415: still 16 212 pages for a title |
| Disk | the reserved file plus `crash_dumps_kept` dumps (6 x 64 MB = 384 MB with the defaults) |
| A crash | about 4.5 s (64 MB) or 9 s (128 MB) before `SAFE TO POWER OFF` |

## 13. Tests: `make -C kernel test_crash_dump`
xemu, its FATX dashboard disk, a SERIAL=1 kernel, `oxos_gdb` with `save_crash_dump = yes` and `crash_now.xos` (when `C:\OXOS\crash\crash_now` exists it is
deleted, a page is marked and its physical address logged, and the run loop crashes after `crash_after_ms`):
1. a bug check: the reserved file made at the start; the screen's lines (the serial log); the dump `COMPLETE` with the bug check and its parameters, the
   title's path, the threads and images, the marked page at its address, the kernel's `MZ` at 0x10000; `tools/oxos_crash_dump.py core` and gdb's backtrace
   through `KeBugCheckEx`;
2. the next boot: `oxos_crash_dump_001.crash` with that dump, a new reserved file;
3. an exception (a write to address 0): bug check 0x1E, the exception's frame as the context (its eip in `crash_now`), CR2 0; `report` with the build's
   symbols names the write at `crash_now.cpp` and the kernel's `RunLoopThread` in `extension_runtime.cpp` that called it;
4. a page fault at DISPATCH_LEVEL (`crash_kind = dispatch`, a write to address 0): bug check 0x0A with the address, the IRQL (2), the write bit and the
   instruction in `crash_now`, as on the stock kernel (spec/stock/14);
5. the next boot after 3 with `crash_dumps_kept = 1`: `_002` kept, `_001` deleted.

`crash_now`'s third kind, `crash_kind = kernel`, gives the kernel's `memset` the address 0x10: the fault in kernel code (the crash repro for a release).

## 14. Limits
- Only the hard disk's first IDE channel, master drive (the console's disk).
- No source lines for the kernel's assembly (`KiThreadStartup`, the interrupt entries: names only), nor for titles without their own symbols
  (`--title-symbols`).
- A crash inside the dump writer itself is not caught: the console stays at the screen, the header `WRITING` (the next start reuses the file).
