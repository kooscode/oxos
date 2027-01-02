# 43. Kernel modules: kernel code kept out of resident memory until it is needed

OXOS addition, implemented 2026-11-17 (user: "kernel modules that we load from a single oxos_kernel.cache, with a universal kernel module loader and
unloader, as the extension loader does today; offload the title patcher, launch redirects, the dashboard resolver and the kernel settings"). Code:
`kernel/src/kernel_modules/` (the loader, resident), `kernel/modules/` (the modules), `tools/link_kernel_modules.py`, `tools/mkbios.py --kernel-modules`.

## 1. What a kernel module is
Kernel code that runs only while a title is being launched (before its first instruction) and is not needed while it runs, or that few titles need. It is part
of the kernel (built with it, always there, no listing in an ini file, not switched off by safe boot unless the kernel skips it), but not of the resident
kernel: titles do not pay for it. The kernel extension loader (spec 34 §8.1) was the first such code (2026-11-13); since 2026-11-17 it is one of the modules.

| Module (`kernel/modules/`) | What it does | Spec |
|---|---|---|
| `extension_loader.cpp`, `extension_parser.cpp` | loads the extensions `oxos_extensions.ini` lists (`extensions::LoadListedExtensions`); frees the run-once ones before the title starts (`UnloadRunOnceExtensions`) | 34 §8, §4.3a |
| `kernel_settings.cpp` | reads OXOS's own options from `oxos_settings.ini` at the cold boot: the boot video's switches and whether toasts are off (`ReadColdBootSwitches`) | 38 §2, 36 §2 |
| `sound_recovery.cpp` | at every quick reboot, a frozen sound codec found by a silent DMA test: the launch saved, the console powered off and on, the launch made again at the cold boot (`CheckSoundAtQuickReboot`, `RestoreSoundRecoveryLaunch`) | 46 §3 |
| `launch_redirect.cpp` | the target `oxos_launch_redirect.ini` gives a launched XBE (`FindLaunchRedirect`) | 33 |
| `dashboard_resolver.cpp` | loads the first dashboard `oxos_settings.ini`'s `[dashboard]` lists that loads (`LoadListedDashboard`) | 19 |
| `title_patcher.cpp` | builds a title's patch records from `oxos_title_patches.ini` (`BuildTitlePatches`) | 25 §3 |
| `disk_formatter.cpp`, `format_exfat.cpp` | formats the hard disk as exFAT and deletes all partitions (`FormatDisk`, `DeleteAllPartitions`): mapped for one format, at a cold boot or while a title runs (§3) | 30 |
| `status_errors.cpp` | the stock kernel's whole table of status-to-error pairs, for the statuses `RtlNtStatusToDosError`'s resident table does not hold (`FindStatusError`): mapped for one lookup while a title runs (§3) | stock 13 |
| `udf.cpp` | the file system of a DVD-video disc (`MountUDFVolume`): mapped when a title opens one, kept until the title ends (§3) | stock 04d |
| `kernel_modules.cpp` | the image's entry point `XkKernelModulesEntry`: the table of the functions above (`XK_KERNEL_MODULES`) | |

With them go the shared ini reader and parsers (`shared/ini_file/`), which nothing resident uses any more.

**What stays resident** is what runs while a title runs, or is called by the kernel without the modules: the module loader itself (about 0.5 KB), the
extension runtime (spec 34 §8.1), writing the title's patch records into sections a title loads later through `XeLoadSection` (`ApplyPatches`, spec 25 §3),
the XBE loader, `C:\xboxdash.xbe` as the fallback dashboard, and the error screens.

## 2. The image
- **One image for all modules**, linked by `tools/link_kernel_modules.py` at the fixed address 0xB0000000 (`XK_KERNEL_MODULES_BASE`, a page directory entry
  nothing else uses) against this kernel build: each kernel symbol the modules use becomes an absolute symbol at the kernel's address, so they call the kernel
  directly. A symbol the kernel does not have, or one in its boot-only sections, stops the build. At most 128 KB (`XK_KERNEL_MODULES_MAX_BYTES`); 11.6 KB on
  2026-11-17.
- **In the kernel image:** `tools/mkbios.py --kernel-modules` appends it after the boot-only sections, behind a 20-byte header (`XK_KERNEL_MODULES_HEADER`:
  magic `XOKM`, the kernel's PE stamp, base, size, entry), named in the kernel's DOS header (offset 0x38). Its pages are boot-only: freed before the first
  title.
- **The cache:** at every cold boot the kernel writes the image to `C:\OXOS\cache\oxos_kernel.cache` (`kernel_modules::WriteKernelModulesCache`, boot-only,
  right after it makes `C:\OXOS\cache`), overwriting the last one, and deletes the extension loader's old cache, `oxos_extension_loader.cache`. The header is
  at the file's start and the image at 4096 (since 2026-12-30), so that the disk transfers it straight into its pages.

## 3. Loading and unloading (`kernel_modules/kernel_module_loader.cpp`)
- **At every launch** (`titles::TitleThread`): `kernel_modules::LoadKernelModules` before the title is chosen, `UnloadKernelModules` once the title is loaded
  and its loaded event has run, before it starts.
- **Loading:** at a cold boot from the copy in the kernel image (its boot-only pages are still there, so no disk read); after a quick reboot from the cache
  file. The header is checked (magic, this kernel's stamp, base, sizes, entry), the image copied into free pages mapped at 0xB0000000 (`memory::MapCodePages`,
  at DISPATCH_LEVEL: another thread's contiguous request must not meet a page whose entry is not written yet), and its entry point called for the table
  (`kernel_modules::Modules`). From the cache file only the header is read first, then the image straight into those pages: until 2026-12-30 the whole file
  went through the pool, and the image was in memory twice for a moment (23 pages with the page table, now 12).
- **Its pages** are single ones a title's contiguous request moves, with a page table of their own, as the extensions' images in the code window (spec 34
  §8.2). Until 2026-12-30 they were contiguous: fine for a launch, but an image that stays while a title runs would have split the memory the title's
  Direct3D takes at the top, and taking them moved the title's own pages.
- **Unloading:** the pages freed, and the page table with them; `Modules` is null again. The title gets every page back. A quick reboot frees them too: it
  clears the window's page directory entry with everything else that is not persisted.
- **For one disk format** (since 2026-12-10, `storage/disk_layout.cpp`): a format or a partition delete maps the image the same way, calls the formatter and
  unmaps it. While a title runs that takes the image's pages and its page table from the title's free memory for the length of the format.
  The format takes the cache file with the old disk: until the next cold boot writes it again, launches run without the modules (spec/oxos_internal/30 §1).
- **For one status lookup** (since 2026-12-11, `runtime/status.cpp`): `RtlNtStatusToDosError` maps the image for a status its resident table does not
  hold, at PASSIVE_LEVEL only, asks `FindStatusError` and unmaps it.
- **For a DVD-video disc** (since 2026-12-30, `filesystems/mount.cpp`; user: "makes UDF a loadable kernel module that dynamically gets loaded when a DVD
  title like a dvd player needs it"): when XDVDFS does not recognise a disc, the mount maps the image and asks its UDF. Not a UDF disc: unmapped at once. A
  UDF volume: the image stays, because the volume's requests run in it, until the title ends; a disc taken out leaves it there for the next one. A game disc
  or a game's disc image never gets this far. The launch itself opens a disc at power-on (spec 36 §2): with a DVD-video in the drive, the first dashboard starts
  with the image mapped.
- **Several users at once** (since 2026-12-11): a launch, a format and status lookups on any number of threads share the one mapping.
  `LoadKernelModules` counts a user in (the first one maps the image), `UnloadKernelModules` counts one out (the last one unmaps it), and every
  `LoadKernelModules` that returned true is paired with one `UnloadKernelModules`. Mapping and unmapping are done by one thread at a time, under
  `ModulesLock`: a synchronization event, so a release hands the lock to the thread that waited longest (a lock that waiting threads tried again every
  millisecond was kept by a thread that took it again and again: a waiting thread got nowhere for a minute in the threaded test, 2026-12-11). The
  event is made at a start's first `LoadKernelModules`, which the boot or the launch calls before any other thread can. The modules' functions run
  outside the lock. A `LoadKernelModules` from the thread that holds it (a call out of the load itself) returns false.
- **Without the modules** (no cache: the disk full or not writable; or a cache from another kernel, which a cold boot replaces): `Modules` stays null and every
  caller has a way without them: no extensions, no launch redirects, no title patches, the boot video off, the dashboard is `C:\xboxdash.xbe`, a format
  asked for by a running title is refused (spec/oxos_internal/30 §1), and a DVD-video disc is not recognised. The serial log says so.
- **Too little memory for the image** while a title opens a DVD-video: the open fails with STATUS_INSUFFICIENT_RESOURCES and mounts nothing, not even the
  raw volume, so the next open tries again.

## 4. Memory (2026-11-17)
- The resident kernel lost 3 996 bytes (`.text` 0x285D4 to 0x27638): the title patcher (1.7 KB), launch redirects (0.8 KB), the ini reader (0.5 KB), the
  settings and dashboard code, less the loader.
- test_memory: 15 960 free pages again (15 959 with the dashboard order resident, spec 19 §2). The kept video encoder tables (spec 18) now start at 0x8003ECA0;
  about 450 more bytes out of the resident kernel would let the Conexant tables fit one page lower and give titles one more page.
- While a title is being launched, the image and its page table held about 16 KB (45 KB on 2026-12-30), freed before the title starts.
- **UDF as a module (2026-12-30):** the resident kernel lost 6 688 bytes; every title gets one page more (test_memory: 16 213 pages, the kernel keeps 171).
  A title that has a DVD-video mounted has the whole image, now 41 KB, and its page table: 12 or 13 pages (test_udf), given back when it ends.

## 5. Adding a module
A function that runs only during a launch goes into `kernel/modules/NAME.cpp` (namespace `xk::modules`, declared in `modules/modules.h`), gets a field in
`XK_KERNEL_MODULES` (`kernel_modules.h`, with what it does) and its entry in `kernel_modules.cpp`'s table; the kernel calls it through
`kernel_modules::Modules`, with a way for when the modules are not there. It may call any resident kernel function or variable that is not static (the link
needs the kernel map's public symbols), never boot-only code.

## 6. Tests
Every phase that launches a title runs through the modules: `make test_extensions` (the extension loader), `test_relaunch` (launch redirects), `test_dash`
(the dashboard resolver), `test_boot_video` (the kernel settings), the title patches through the self-test kernel's title load (`make test`); `test_memory`
checks the free pages. `test_udf` has a title read a DVD-video at the cold boot, after a quick reboot and without the cache, on a FATX and an exFAT disk, and
a game disc: when the image is mapped, what it takes, and that a 32 MB contiguous block still fits at the top; with a disc that leaves no module mapped, a
rare status is looked up with 14 pages free (`tests/dvd_video_test.py`).

## 7. To do: an image for each use (measured 2026-12-30, not built)
Every user maps the whole image (11 pages), whichever function it calls. The modules fall into five groups by who calls them; no code is shared between
groups, so each can be an image of its own. Sizes from linking each group separately against the release kernel, as `tools/link_kernel_modules.py` links the
whole; "packed" is the deflate size, as in the BIOS image.

| Image | Modules | Used | Bytes | Pages | Packed |
|---|---|---|---|---|---|
| launch | `extension_loader`, `extension_parser`, `kernel_settings`, `sound_recovery`, `launch_redirect`, `dashboard_resolver`, `title_patcher`, `boot_info`, `disk_transfer_mode`, `shared/ini_file/`, `shared/disk_udma/` | every launch | 22 688 | 6 | 14 947 |
| UDF | `udf` | a DVD-video, until the title ends | 7 264 | 2 | 4 942 |
| formatter | `disk_formatter`, `format_exfat` | one format | 6 400 | 2 | 4 464 |
| disk check | `disk_check` | one check | 4 416 | 2 | 3 035 |
| status table | `status_errors` | one lookup | 2 752 | 1 | 1 785 |
| all in one (today) | | | 41 248 | 11 | 28 019 |

**Pages a running title lends**, the page table included:

| Use while a title runs | Today | Split |
|---|---|---|
| a status lookup | 12 for the lookup | 2 for the lookup |
| a format, a disk check | 12 for the work | 3 for the work |
| a DVD-video | 12 until the title ends | 3 until the title ends |

A UDF volume's own pool allocations come on top.

- **What it gains:** a title with a DVD-video mounted gets 9 pages (36 KB) back. A title that is nearly out of memory can still have a rare status translated,
  with 2 free pages instead of 12. A quick reboot reads 22 KB of modules instead of 41 KB. Other titles get nothing: no module is mapped while they run.
- **What it costs:** about 1.2 KB of the BIOS image (29 173 bytes packed against 28 019), and resident code in the loader for more than one image. That code
  is not written, so its size is not known; on 2026-12-30 the resident kernel had 2 990 bytes left before the page won by moving UDF out is lost again
  (`_FocusTablesStart` 0x80041452, limit 0x80042000). `test_memory` decides.
- **The images need addresses of their own**: a launch can have UDF mapped, and a status lookup can come at any time. In one 4 MB window from 0xB0000000 (say
  one every 128 KB) they share a page table. The user count, `Modules` and `LoadLackedMemory` become one for each image; `ModulesLock` can stay one.
- **The cache file** holds the images one after another with their headers, so that the loader reads only the one it needs. The debugger's list of
  loaded images (`debugger/debug_port.cpp`), the crash dump tool and the debug symbols' zip know one image at one address and need all five.
- **Later, if the BIOS image fills up:** the launch image, UDF and the status table are of no use without the hard disk, and could be shipped as a file in
  `C:\OXOS` (21.7 KB packed). The file must match the exact kernel, one for each kernel on the disk, and the live update must install both. The formatter and
  the disk check stay in the BIOS image: they are for a disk that is blank or damaged. On 2026-12-30 a 256 KB image had 47 KB free, so there is no need.
