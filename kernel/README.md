# Open Xbox kernel
A clean-room C++ reimplementation of the original Xbox kernel, ABI-compatible with retail 1.0.4627.1, built as `oxoskrnl.exe`.
- Written from the behavioural specs in `../spec/stock/`: no Microsoft code. The only Microsoft data: the video encoder and pad calibration tables
  and the status-to-error number pairs ([`../dmca_compliance.md`](../dmca_compliance.md)).
- Runs on console revisions 1.0–1.6 with all three video encoders, from one image (spec [oxos/28 §5](../spec/oxos_internal/28_1_6_console.md)).
- Builds on Linux with clang and lld-link.

## Setting up
Tested on Ubuntu 24.04 (LLVM 21.1.8, Python 3.12, xemu 0.8.136).
1. **Build tools:** `sudo apt install git make clang lld llvm`. The build is checked with LLVM 21.1.8:
   - Ubuntu 26.04: that is its own clang: nothing more to install (the build finds `/usr/lib/llvm-21`).
   - Ubuntu 24.04: unpack LLVM 21.1.8's [release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-21.1.8) as `/opt/llvm-21.1.8`, which the build
     uses by itself.
   - Elsewhere, `LLVM=DIR/bin` (a make option or environment variable), or the clang on the `PATH`. Not LLVM 20.1.0–20.1.2: they put SSE2 into Pentium III
     code.
2. **xemu:** the AppImage from [xemu.app](https://xemu.app) as `~/.local/bin/xemu`:
   ```
   mkdir -p ~/.local/bin
   mv ~/Downloads/xemu-*-x86_64.AppImage ~/.local/bin/xemu && chmod +x ~/.local/bin/xemu
   sudo apt install libfuse2t64     # AppImages need FUSE 2 on Ubuntu 24.04
   ```
3. **The repository:** `git clone https://github.com/kooscode/oxos.git`. The first build fetches the rest into `../third_party/` at pinned versions
   (internet needed): [Cromwell](https://github.com/XboxDev/cromwell), the [xemu-dashboard](https://github.com/xemu-project/xemu-dashboard) disk, and for
   console apps [XODK](https://github.com/kooscode/xodk)'s release SDK, pinned in `../tools/xodk_version.mk` (`make xodk`).
4. **Build and boot:** `make bios`, `make test`, `make run`.

No BIOS, boot ROM or disk image is needed. Optional, git-ignored: images of your own discs in `../xiso/`, your own files in `../xbox_files/` (a disk with the
Microsoft dashboard as `xbox_files/hdd/msdash.qcow2` is what `make run` then uses).

| Extra | What to add |
|---|---|
| Controller test | `sudo apt install cmake flex bison`; `sudo setfacl -m u:$USER:rw /dev/uinput` |
| Debugging | `sudo apt install gdb-multiarch binutils`; apps: `make xodk` |
| 256 KB flash chips | `make bios_256k` |
| The 1.6 | every image runs on it (spec [oxos/28 §5](../spec/oxos_internal/28_1_6_console.md)); `MCPX16=1` still builds the older 1.6-only image, for comparison |
| Your own boot splash | `make bios SPLASH=my-logo.svg` (spec oxos/00) |
| Stock BIOS comparisons | your BIOS dump in `xbox_files/bios/` and the MCPX boot ROM (`MCPX_ROM=...`): `make run_stock`, `make test_mcpx` |

## Build
| Command | Makes |
|---|---|
| `make` | the self-test kernel, `../build/kernel/self_tests/oxoskrnl.exe` |
| `make bios` | its BIOS image, `../build/kernel/self_tests/bios.bin` |
| `make SELFTEST=0` | without the boot self-tests |
| `make release SKIP_TESTS=1` | the release images (1 MB, 256 KB), quickly |
| `make release VERSION=X.Y.Z` | unit tests and `test_dash`, then `../build/kernel/release/dist/oxos_vX.Y.Z.zip` (`C:\OXOS` as it goes on a console), the SDK zip, the debug symbols zip and the xemu disk zip |
| `make extensions` | the kernel extensions OXOS ships |
| `make apps` | OXOS's console apps (`../apps/`) |
| `make -C ../sdk` | the kernel extension SDK, `../build/sdk/oxos_sdk/` |

All build output goes to `../build/` (the kinds of build: the Makefile's header).

## Test
| Command | Checks |
|---|---|
| `../tools/unit_tests.sh` | the host unit tests (seconds; after every change) |
| `make test` | the self-test kernel's boot in xemu |
| `make test_dash`, `test_relaunch`, `test_iso`, ... | one xemu phase (the list: [`../tests/README.md`](../tests/README.md)) |
| `make test_memory` | memory given to a title: at least 16 212 pages on 64 MB (stock: 16 216) |
| `make regression [MCPX_ROM=...] [ONLY=a,b]` | everything, one summary in `../build/regression/` (about 35 minutes) |

## Run in xemu
| Command | Runs |
|---|---|
| `make run [ISO=game.iso]` | the release kernel with the dashboard disk |
| `make run_stock [ISO=game.iso]` | the same on your own stock BIOS |
| `make run_xbe XBE='F:\apps\demo\default.xbe'` | an XBE from the hard disk |
| `make run_iso ISO='F:\titles\Halo 2.iso'` | a disc image from the hard disk |
| `make run_trace_basic` | with the kernel's serial log in the terminal |
| `make run_trace_full`, then `make print_trace_dump` | plus the title's last kernel calls |
| `make run_gdb` | the debug kernel, paused for gdb |

Options:
- **Disk:** `xbox_files/hdd/msdash.qcow2` when you have it, else the xemu dashboard disk; `PLAY_HDD=...` for another. The disk copy and EEPROM are kept in
  `xemu_state/oxos_<instance>/`; `FRESH=1` starts over.
- **Console:** `MEMORY=128` (128 MB), `ENCODER=focus|xcalibur` (default Conexant), `HD=1` (HD modes).
- **Window:** `SIZE=1280x960`, `SCALE=3`, `FULL=1`, `WIDE=0`, `ASPECT=auto|native|4x3|16x9`.
- **Known xemu limits:** 720p and 1080i can crash xemu at `SCALE` 2 or more (use `SCALE=1`); a title that leaves widescreen off in 480p (Halo 2) shows 4:3
  (use `ASPECT=16x9`).

## Disks and disc images
**exFAT disk** (spec [oxos/05](../spec/oxos_internal/05_exfat_storage_spec.md)):
- Format it on a PC (`mkfs.exfat`): one exFAT partition (GPT or MBR), or exFAT on the whole disk.
- The Xbox drives are folders at its root: `/C`, `/E`, `/F`, ... Copy the dashboard into `/C`, saves into `/E`.
- From an Xbox disk image: `tests/exfat.py --from-fatx SRC.qcow2 OUT.qcow2 [--whole-disk]`.
- A real disk in xemu, left untouched: `qemu-img create -f qcow2 -F raw -b /dev/sdX overlay.qcow2`.

**Disc images** of your own discs: XISO, full dumps, `.cci`, whole or split (`name.1.iso` + `name.2.iso`) (spec
[oxos/16](../spec/oxos_internal/16_virtual_discs.md)):
1. Copy the image to the hard disk (`F:\titles\`).
2. Put XODK's ISO launcher next to it as `default.xbe` (the pinned XODK download's `tools/isonator/isonator_launcher.xbe`), or make game folders with
   XODK's isonator (`xodk isonator`).
3. Start the launcher. The image stays in the drive until a power-off or reset.

## Debugging with gdb or VS Code
Breakpoints, steps, watchpoints, threads, memory and memory search in any title (retail ones too) and the kernel. You need `gdb-multiarch` (and GNU
`objcopy` to build); for VS Code, the C/C++ extension (`ms-vscode.cpptools`).

<table>
<tr>
<td width="50%"><img width="100%" src="../docs/xodk_vscode_remote_debugging.png" alt="VS Code stopped at a breakpoint in a title running on a console, debugged over the network, with the title's debug output below"></td>
<td width="50%"><img width="100%" src="../docs/kernel_debugging.jpg" alt="Kernel debugging in VS Code: stopped in titles::LoadImageFile, with the loaded title's name in a watch"></td>
</tr>
<tr>
<td align="center"><em>A title on a console, over the network</em></td>
<td align="center"><em>The kernel: stopped in the title loader</em></td>
</tr>
</table>

### Any title on a console, over the LAN (any modchip)
1. Copy the release zip's `OXOS` folder to `C:\` (it has `extensions/oxos_gdb.xos`).
2. In `C:\OXOS\oxos_extensions.ini`, under `[oxos_gdb]`: `enabled = yes`.
3. Start any title. The console answers as `oxos-gdb.local` (settings: `C:\OXOS\extensions\oxos_gdb.ini`).
4. Connect:
   - gdb: `gdb-multiarch OXOS/bios/debugger_symbols/oxoskrnl_vX.Y.Z.elf -ex 'target extended-remote oxos-gdb.local:2159'` (`set solib-search-path
     OXOS/extensions` adds the extensions' names)
   - VS Code, in the OXOS folder: set `oxos.consoleAddress` and `oxos.consoleKernel` in `.vscode/settings.json`, F5 on "Any title: attach over the network".

Over the serial port instead (a Modxo): run `python3 -I ../tools/modxo/console.py log SERIAL --gdb 2159`, connect to `localhost:2159` ("Any title: attach
over serial (Modxo)"). A debug kit's or SuperIO's COM1: `python3 -I ../tools/gdb_bridge.py --serial /dev/ttyUSB0`.

### Your XODK app (F5)
XODK's own VS Code extension debugs an XODK app on an OXOS console or in xemu (XODK's `docs/debugging.md`). OXOS's configurations do the same with OXOS's
scripts, and on the Modxo rig:
1. Copy `../tools/vscode/*.json` into the app's `.vscode/`; set `oxos.dir` and `oxos.consoleAddress` in its `settings.json`.
2. F5 on one of (each builds the app's debug version first, `make XODK_DEBUG=yes`, into `build/debug/`):
   - "OXOS: debug on the console over the network": sends `build/debug/xbox/` (data files included) to `E:\oxos_dev\<app>\`, starts it stopped at its
     start, attaches.
   - "OXOS: debug in xemu": the same in xemu.
   - "OXOS: debug on the console": over the Modxo rig (`oxos.console`), by netboot.

### The kernel
- xemu: in the OXOS folder, F5 on "OXOS kernel: Xemu (Run)" (empty disc image: the dashboard). Terminal: `make run_gdb`, then `gdb-multiarch
  ../build/kernel/debug/oxoskrnl.elf -ex 'target remote localhost:1234'`.
- A console from its boot: F5 on "OXOS kernel: Console (Run, Modxo)" (a `GDB=1` kernel by netboot over the Modxo rig).

### Handy commands (VS Code's Debug Console: put `-exec` in front)
| Command | Does |
|---|---|
| `x/sh *(unsigned*)0x10118+12` | the running title's name |
| `info connections` | network (`NAME.local:2159`) or serial (`localhost:2159`) |
| `find /h 0x10000, 0x4000000, 60` | every 16-bit 60 in the title's memory |
| `watch *(short*)0x82e42b0c` | stop when the title writes it |
| `x/6i $pc-14` | the instructions just before the stop |
| `set var *(short*)0x82e42b0c = 99` | change a value |
| `monitor launch E:\Games\X\default.xbe` | start another XBE (gdb follows it) |
| `monitor info` | the debugger's name, address, transport, gdb's address (`peer=`), the wait setting (`waiting=`), a title held for gdb now (`held=`), the running title |
| `monitor wait on` / `off` | each title waits for gdb at its start, or not, until a cold boot (over `wait_for_gdb` in `oxos_gdb.ini`) |
| `monitor display` | the frame buffer on screen: its physical address, size, pitch and pixel format |
| `monitor firstchance on` / `off` | an exception stops in gdb before the title's handlers see it, or not (off at the start and after a detach) |
| `monitor sample start 1000` / `stop` / `info` | Sampling profiler: eip, stack and thread at up to 1000 Hz, read over UDP while the title runs (XODK's `xodk profile`) |

To find a value (the ammo in a game): `find` the number on screen, change it in the game, search the hits again, until one is left; then `watch` it.

### Notes
- Network: titles built with the XDK (4721 or later) keep their own network; early-XDK titles and nxdk apps with their own network driver take the card for
  their run, and the debugger is back at the next title.
- The debugger ships off.
- Pausing stops the whole console; Ctrl-C (F6) breaks into a running title.
- A gdb that quits or is killed without detaching detaches anyway: its breakpoints come out and the title runs on.
- With gdb attached, a title's `DbgBreakPoint`, `RtlAssert` and `RtlRip` stop in gdb (without gdb they return and the title goes on), and a
  breakpoint in a section the title loads later goes in when it loads (spec/oxos_internal/51 §6.5).
- The title's debug text without stopping it: `OXOS-LOG? N` on UDP 2161 (XODK's `xodk log`; spec/oxos_internal/52 §4.6).
- Sampling profiler, target running: `OXOS-SAMPLE start 1000`, `OXOS-SAMPLES? N` on UDP 2161 (XODK's `xodk profile`; spec/oxos_internal/52 §4.8).
- How it works: spec/oxos_internal/51 (the debugger) and 52 (the network).

### Profiler queries
On UDP 2161, with the title running; XODK's profiler reads them (spec/oxos_internal/52 §4.8–§4.16):

| Query | Needs `oxos_gdb` | Gives |
|---|---|---|
| `OXOS-SAMPLE start HZ [WORDS] [title\|all] [scan=N code=START-END [depth=KB]] [pmc] [gpu]`, `stop`, `info`; `OXOS-SAMPLES? N` | 1.2.3 | sampling profiler: eip, thread and stack words per sample, with an optional stack scan for return addresses (§4.8) |
| `OXOS-FEATURES?` | 1.2.3 | the loaded debugger's features and versions (§4.9) |
| `OXOS-MEM? ADDRESS LENGTH`, `OXOS-MEMW ADDRESS VALUE` | 1.2.3 | memory read and one-word write while the title runs (§4.10) |
| `OXOS-PMC set S0 S1`, `off`, `info`; `OXOS-SAMPLE ... pmc` | 1.2.3 | the Pentium III performance counters (§4.11) |
| `OXOS-THREADS? [FROM]` | 1.2.3 | the thread list: state, priority, switches, wait, start, stack (§4.12) |
| `OXOS-SWITCH start [pmc]`, `stop`, `info`; `OXOS-SWITCHES? N` | 1.2.3, kernel API 1.4.1 | thread-switch records (§4.13) |
| `OXOS-NV2A? [tiles]` | 1.2.3 | GPU FIFO, PGRAPH status and PFB tile/compression registers (§4.16) |
| `OXOS-LOGTIMES? N` | 1.2.3 | time marks for the debug text (§4.14) |
| `OXOS-MEMORY?` | 1.2.3 | memory outside the title, in pages (§4.15) |

## Crash dumps: the console's memory at a crash
A user who can reproduce a crash turns crash dumps on; the console then saves all of its memory when the kernel stops, and you read it on a PC back to the
line of code, its arguments and local variables, and every thread (spec/oxos_internal/53).

### Turn them on (any console, any title)
1. `C:\OXOS\oxos_extensions.ini`, under `[oxos_gdb]`: `enabled = yes`.
2. `C:\OXOS\extensions\oxos_gdb.ini`: `save_crash_dump = yes` (`crash_dumps_kept = 5`: how many are kept).
3. From the next title on, `C:\OXOS\crash\oxos_next_crash_dump.reserved` is kept ready (the size of the console's memory); a full disk shows the toast
   `Crash Dump Disabled - Disk Full!`.

<table>
<tr>
<td width="50%"><img width="100%" src="../docs/oxos_kernel_panic_crash_dump.png" alt="OXOS KERNEL PANIC: the bug check, the exception, the parameters and the title, then SAFE TO POWER OFF, Crash dump saved - please submit GitHub Issue"></td>
<td width="50%"><img width="100%" src="../docs/oxos_crash_dump_toast.jpg" alt="The next start: the toast Crash Dump Available! over the dashboard"></td>
</tr>
<tr>
<td align="center"><em>The crash: the dump is saved, safe to power off</em></td>
<td align="center"><em>The next start: the dump is kept</em></td>
</tr>
</table>

At a crash the screen says `DO NOT POWER OFF` / `Saving Crash Dump : 45%` for a few seconds, then `SAFE TO POWER OFF` (left). After the power cycle the
next start keeps the dump as `C:\OXOS\crash\oxos_crash_dump_2026-12-04_06-03-31.crash`, named after the crash's date and time (UTC), and says
`Crash Dump Available!` (right). Every `.crash` file there is a dump; `oxos_next_crash_dump.reserved` is the space kept for the next one. Copy it off with
FTP (XODK Dash), zip it (64 MB zips to about 12 MB) and attach it to a GitHub issue. With gdb attached the console waits for it instead of saving a dump;
without `oxos_gdb` the screen asks for a photo (`Take a photo and submit a GitHub Issue`).

### Read one
Each release has `oxos_vX.Y.Z_debug_symbols.zip` beside it: every kernel's and shipped extension's debug information (its README tells the whole story).
```sh
git checkout vX.Y.Z                                     # the source the release was built from
python3 -I ../tools/oxos_crash_dump.py report oxos_crash_dump_2026-12-04_06-03-31.crash --symbols oxos_vX.Y.Z_debug_symbols.zip --source .. -o report.txt
```
The report: the cause in words (`access violation at 0x80021f7f (oxoskrnl+0x11f7f), a write to 0x00000010`), the crashing thread's frames with source
lines, arguments and locals, the source around the crash, the registers, and every thread's backtrace. The kernel's symbols are found by the PE time stamp
the dump records. Your own builds: `--symbols ../build/kernel/release` (any build folder: every kernel build has its `oxoskrnl.dwarf.elf`), and
`--symbols FOLDER` with an extension's `NAME.dwarf.elf`. `info` shows the dump's header alone; `core -o dump.core` makes an ELF core for gdb by hand.

To make one on purpose: the test extension `tests/extensions/crash_now.cpp` (`crash_kind = kernel`, `exception` or `bugcheck`, when
`C:\OXOS\crash\crash_now` exists). `make test_crash_dump` runs the whole path in xemu.

## What the image contains
- OXOS's code, Cromwell's X-codes and EEPROM key states (GPL-2.0) and Intel's CPU microcode ([`../THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md)).
- No Microsoft code. Microsoft-derived data: the video encoder and pad calibration tables, the status-to-error number pairs, and the retail certificate
  key, so saves and System Link work with stock consoles (`dmca_compliance.md` §5, §6).
- The boot: the MCPX boot ROM runs Cromwell's X-codes, whose "overflow trick" hands control to OXOS's 2BL without a Microsoft key (spec stock/01 §5).
- `IMAGE=base` packs the kernel into your own Microsoft BIOS for comparisons: never distribute that image.

Everything OXOS adds to a stock kernel: [`../spec/oxos_features.md`](../spec/oxos_features.md).

## Layout
| Path | Holds |
|---|---|
| `src/arch/` | assembly: entry, interrupt stubs, context switch, quick reboot; `arch.h`, the x86 primitives |
| `src/boot_splash/` | the boot splash (boot-only) |
| `src/core/` | CPU tables, clock, IRQL, DPCs, APCs, threads, scheduler, waits, timers, exceptions, bug checks |
| `src/crypto/` | SHA-1, HMAC, RC4, DES, RSA |
| `src/debugger/` | the debug port (spec oxos/51 §2); a `GDB=1` kernel's own GDB stub |
| `src/diagnostics/` | boot marks and last words in CMOS, start-up reports, the serial log (`SERIAL=1`), log files |
| `src/extensions/` | kernel extensions while a title runs (spec oxos/34) |
| `src/kernel_modules/` | the kernel module loader (spec oxos/43) |
| `modules/` | the kernel modules: extension loader, settings, launch redirects, dashboard order, title patches, sound recovery, the boot record, the UDMA mode, the disk formatter, the disk check, the full status-to-error table, UDF |
| `src/filesystems/` | FATX and exFAT (`hddfs/`), XDVDFS, RAW, the file cache (UDF is a kernel module) |
| `src/gamepad/` | the pads read at boot, for X and B (boot-only) |
| `src/graphics/` | the font, text and screen drawing; the splash's vector renderer |
| `src/hardware/` | one folder per part: `chipset/`, `video/`, `ide/`, `ethernet/`, `usb/` |
| `src/io/` | the I/O manager |
| `src/memory/` | the memory manager |
| `src/network/` | the kernel's network stack (`../shared/network/`), for the File Manager (boot-only) |
| `src/objects/` | the object manager, events, mutants, semaphores, timers |
| `src/runtime/` | the C library, the `Rtl*` exports, interlocked operations, time; `types.h` |
| `src/storage/` | the disk layout, formatting, virtual discs, the disk check's export (`oxos_disk_check`) |
| `src/toasts/` | toasts over a running title (spec oxos/36) |
| `src/titles/` | the XBE loader and launcher, netboot titles, the call tracer |
| `src/user_interface/` | the kernel's screens: errors, the format countdown, the File Manager |
| `src/webserver/` | the File Manager's web page (boot-only) |
| `extensions/` | the extensions OXOS ships: `oxos_trainers/`, `oxos_igs/`, `oxos_gdb/`, `oxos_usb/` |
| `boot/` | the reset code, 2BL, X-code wrapper and netboot |
| `Makefile` | the build |
| `exports.txt` | the export table (`../tools/gen_def.py` makes the `.def`) |
| `splash/oxos_splash.svg` | the boot splash picture |
| `settings/` | the `.ini` files the release puts in `C:\OXOS\` |
| `../shared/` | code shared with apps, extensions and tools: ini files, network, GDB stub, vector renderer, screen capture, the kernel hand-over, UDMA modes ([`../shared/README.md`](../shared/README.md)) |
| `../apps/` | OXOS's console apps: the boot video player, the Boot Manager, the disk check, the Loader, and their theme ([`../apps/README.md`](../apps/README.md); XODK Dash, the FTP server, comes from the XODK download) |
| `../sdk/` | the kernel extension SDK |
| `../tests/` | the tests; `kernel_self_tests/`, the boot self-tests |
| `../tools/` | host tools ([`../tools/README.md`](../tools/README.md)) |
| `../build/` | all build output |

Names (`../docs/cpp_style.md` §2): exports keep the Xbox kernel's names (`Ke`, `Mm`, `Io`, `Nt`, ...); everything else is in a namespace per folder,
`xk::<folder>` (`xk::hardware::<part>` for `hardware/`, `oxos::` for `../shared/`). Assembly names and `arch.h` keep C names.

## Milestones
Specs: `stock/NN` and `oxos/NN` in `../spec/stock/` and `../spec/oxos_internal/`.

| # | What | Spec | Checked |
|---|---|---|---|
| 1 | Boot to idle: CPU tables, interrupts, timers, PCI, 1 ms clock | stock/00–02 | ✅ xemu |
| 2 | Kernel core: IRQL, DPCs, threads, scheduler, waits, APCs; memory manager | stock/06–09 | ✅ xemu |
| 3 | Objects, I/O, IDE disk, FATX, DVD (XDVDFS), RAW | stock/04, 10, 11 | ✅ xemu |
| 4 | XBE loader, SMBus, SMC, EEPROM, AV; the dashboard boots | stock/05, 12, 17 | ✅ xemu |
| 5 | The remaining exports: runtime, SEH, crypto, quick reboot, fatal errors | stock/13–16 | ✅ xemu |
| 6 | Real-hardware readiness: ATA unlock, SMC events, scatter/gather I/O | stock/04, 06, 12 | ✅ xemu |
| 8 | UDF (DVD-video) | stock/04d | ✅ xemu |
| – | Boot splash | oxos/00 | ✅ xemu, console |
| 9 | Retail discs: DVD authentication, region policy | stock/04 | ✅ xemu, console (authentication) |
| 10 | Volume dismount; the kernel call tracer | oxos/01 | ✅ xemu |
| 11 | XDVDFS tail reads, one file cache, release builds | stock/04c | ✅ xemu |
| 12 | Fully open BIOS image: own reset code and 2BL | stock/01 | ✅ xemu, real MCPX ROM |
| 13 | Later XDKs' disc self-checks | stock/04 | ✅ xemu |
| 14 | Memory and quick-reboot parity | stock/09 | ✅ xemu |
| 15 | HD modes: 480p, 720p, 1080i, VGA | oxos/02 | ✅ xemu |
| 16 | Debugging in xemu: serial port, call tracer, gdb | oxos/01, 03 | ✅ xemu |
| 17 | Developer environment, controller test | – | ✅ xemu |
| 18 | LBA48: disks over 128 GiB | oxos/04 | ✅ xemu (2 TB) |
| 19 | exFAT disks | oxos/05, 07 | ✅ xemu, console |
| 20 | Video encoders: Conexant, Focus, Xcalibur | stock/18–20 | ✅ xemu, console |
| 21 | Real hardware: netboot, flash mapping, CPU set-up, microcode | oxos/09, 13–15 | ✅ console |
| 22 | Virtual discs: XISO, full dumps, CCI, split images | oxos/16 | ✅ xemu, console |
| 23 | Boot jingle | oxos/17 | removed 2026-11-17 |
| 24 | Boot-only memory freed before the first title | oxos/18 | ✅ xemu |
| 25 | Dashboard choice | oxos/19 | ✅ xemu |
| 26 | DRAM refresh check | oxos/20, 21 | ✅ console |
| 27 | In-game reset | oxos/22 | ✅ xemu, console |
| 28 | Large FATX disks: F: and G: | evox/03, oxos/45 | ✅ console (2 TB) |
| 29 | exFAT on a whole disk | oxos/05 | ✅ xemu, console |
| 30 | Title compatibility and title patches | oxos/25 | ✅ xemu, console |
| 31 | GPU start-up settings checked by the 2BL | oxos/26 | ✅ console |
| 32 | The 1.6 console | stock/24, oxos/28 | ✅ console (1.6) |
| 33 | Overlapped disk reads answer as stock | stock/04b, 13 | ✅ console (1.6) |
| 34 | Error screens | oxos/29 | ✅ xemu |
| 35 | Formatting the disk as exFAT | oxos/30 | ✅ xemu, console |
| 36 | OXOS File Manager | oxos/31 | ✅ xemu, console |
| 37 | X at boot opens the File Manager | oxos/32 | ✅ xemu |
| 38 | Launch redirects | oxos/33 | ✅ xemu, console |
| 39 | Kernel extensions and the SDK | oxos/34 | ✅ xemu |
| 40 | Log files in `C:\OXOS\log` | oxos/35 | ✅ xemu |
| 41 | exFAT names up to 255 characters | oxos/05, 07 | ✅ xemu |
| 42 | 128 MB consoles | stock/09 | ✅ xemu, console |
| 43 | Dashboard order (`[dashboard]`) | oxos/19 | ✅ xemu, console |
| 44 | Boot video | oxos/38 | ✅ xemu, console |
| 45 | Kernel modules | oxos/43 | ✅ xemu |
| 46 | Boot splash simplified | oxos/00 | ✅ xemu, console |
| 47 | Toasts | oxos/36 | ✅ xemu, console |
| 48 | In-game shortcuts (`oxos_igs.xos`) | oxos/48 | ✅ xemu, console |
| 49 | Video mode toast; a frozen sound codec recovered | oxos/36, 46 | ✅ xemu, console |
| 50 | Trainers from dashboards: the title start XBMC4Gamers hooks; the trainer pack | oxos/23 | ✅ console |
| 51 | MCPX boot ROM dumper (`../tools/mcpx_dump/`) | oxos/12 | ✅ console (1.0, 1.1) |
| 52 | FTP server: XODK Dash from XODK (`apps/oxos_ftp/` until v0.5.x) | – | ✅ console |
| 53 | Universal Trainers (`oxos_trainers.xos`) | oxos/37 | ✅ xemu, console |
| 54 | Title patches found by watching titles' memory | oxos/44 | ✅ console |
| 55 | FATX disks from disk formatters | oxos/45 | ✅ xemu (`test_fatx_layouts`) |
| 56 | Title routines called with their stack restored | oxos/47, stock/27 | ✅ console |
| 57 | Disc images unmounted when their title ends; launchers that attach images | oxos/16 | ✅ xemu, console |
| 58 | What OXOS keeps while a title runs, out of titles' way | stock/28, oxos/34 | ✅ xemu, console |
| 59 | exFAT disks made by Linux tools | oxos/05 | ✅ console |
| 60 | Quick reboots leave the disk's transfer to finish | stock/29 | ✅ console |
| 61 | exFAT reported as exFAT (`show_exfat_as_fatx` for FATX) | oxos/05 | ✅ xemu |
| 62 | GDB debugger over the serial port (`oxos_gdb.xos`) | oxos/51 | ✅ xemu, console |
| 63 | GDB debugger over the network; titles keep the network | oxos/52, stock/31 | ✅ xemu, console (1.4, 1.6) |
| 64 | Kernel version 1.0.9000.0 (`reported_kernel_version`): disc image launchers mount CCI images unpatched | oxos/56, oxos/16 | ✅ xemu |
| 65 | The hard disk at UDMA 3 to 6 (`master_udma`, the Boot Manager's UDMA tab) | oxos/57 | ✅ console (pilot) |
| 66 | Kernel calls compared with the stock kernel's answers (`test_conformance`) | oxos/60 | ✅ xemu |
| 67 | Writes ordered so a power cut leaves at worst lost clusters or a file under two names | oxos/07, stock/04b | ✅ xemu (`test_power_cut`) |
| 68 | A disc in the tray starts at power-on; the dashboard with `launch_dvd_at_boot = no` | oxos/36 §2 | ✅ xemu |
| 69 | Power-off and restart with the disk flushed ("Powering Off - Please Wait") | oxos/58 | ✅ xemu |
| 70 | The stock kernel's whole status-to-error table, outside the resident kernel | oxos/59 | ✅ xemu |
| 71 | The disk check, first at a power-on after an unsafe shutdown (`oxos_disk_check`; off with `skip_disk_check = yes`) | oxos/61 | ✅ xemu |
| 72 | exFAT volumes over 16 TiB | oxos/07 | ✅ xemu (`test_exfat_large`) |
| 73 | Profiler queries in `oxos_gdb`: sampling profiler, memory access, threads, context switches, performance counters, GPU registers | oxos/52 §4.8–§4.16 | ✅ xemu, console |
| 74 | FATX disks of 1 TB and 2 TB with a single F: to the end of the disk | oxos/45 §8–9 | ✅ xemu (`test_fatx_layouts`) |
| 75 | Memory units in every title with `oxos_usb` on | oxos/50 | ✅ console |
| 76 | 480i titles in 480p (`force_480p`), 480p titles in 720p (`upscale_480p_to_720p`) | oxos/62 | ✅ console |

All 364 exports of the 4627 retail kernel are implemented.

## Known deviations from the stock kernel
Every deliberate difference and why: [spec oxos/60](../spec/oxos_internal/60_deliberate_differences.md).
- IRQL masks the PIC at once, not lazily; the IDT keeps fixed per-IRQ stubs (spec stock/06 §1).
- 128 MB consoles: the upper 64 MB as the development-kit kernel uses it; titles flagged "limit to 64 MB" get the low 64 MB (spec stock/09 §10).
- The disk's start-up waits run at the caller's IRQL, so the splash shows while a disk spins up.
- `HalReturnToFirmware` resets through the SMC, port 0xCF9 only after 2 s (spec oxos/22 §7).
- IRQ 8 (RTC) and IRQ 11 (SMBus) stay masked.
- exFAT: a cache format empties the folder in place; names beyond Latin-1 are not shown; é and É are different names.
- No DVD drive: the console boots with an empty drive instead of fatal error 10–12 (spec oxos/08).
- The LZX compressor makes somewhat bigger streams than stock.
- Video: OXOS's own NV2A timings; the new raster is set before the encoder on a mode change; Macrovision off (spec oxos/02).
- A disc in the tray starts at power-on; with `[compatibility]` `launch_dvd_at_boot = no`, and in safe mode, the dashboard starts (spec oxos/36 §2).
- A disc or disc image is not kept to the first title launched from it (spec oxos/16 §3).
- Power-off: the file system's requests in progress are waited for instead of the stock kernel's must-complete count, and `IoMarkIrpMustComplete`
  does nothing (spec oxos/58).
- A setting is not saved to the EEPROM after a failed SMBus read: the stock kernel then rewrites the user section from zeros (spec stock/12 §3).
- An AV pack put back gets its picture whenever the kernel holds a display mode, also right after a quick reboot; the stock kernels wait until the
  title has asked for the AV capabilities (spec stock/35 §11).
- `RtlNtStatusToDosError` above PASSIVE_LEVEL gives 317 for a status OXOS's kernel does not use itself and that was not asked lately: the full table is
  on the disk, not in memory (spec oxos/59 §5).
- `XeLoadSection`: a failed read returns its status to the title, where the stock kernel halts or restarts the dashboard (spec stock/05 §7).
- FATX names: every byte from 0x7F up is legal, and `+ , ; =` too (spec stock/04b §1).
- Paths: a doubled separator (`U:\save\\Profiles`) counts as one anywhere; the stock kernel accepts it only while the folders before it are open.
- FATX and exFAT: a rename with replace writes the renamed file over the replaced one before freeing it, where the stock kernel deletes the replaced
  file first; a power cut in between leaves the file under both names, never the name without a file (spec oxos/07 §2.0d).
- Known limitation: a named object (an event, a mutant, a semaphore, a timer) whose name ends in a separator (`Name\`) is refused with
  `STATUS_OBJECT_NAME_INVALID`, where the stock kernel creates it. No title is known to make such a name; it gets fixed when one turns up.
- Known limitation: a title whose import table names a kernel ordinal above 366 gets OXOS's own export of that number (the C library and OXOS's
  functions for extensions start at 367), where a retail kernel refuses the image with `STATUS_ORDINAL_NOT_FOUND`. Only a build linked for a debug
  kernel imports such ordinals (374-378 there); none is known to be run on a retail console, and it gets fixed when one turns up.
- Nothing is refused only because the stock kernel refuses it, and nothing is copied from it that no title or tool can observe. Setting a file time
  outside the years a directory entry holds (2000 to 2127) stores the first or the last time it holds, and the directory attribute asked for a file is
  left out, where the stock kernel answers `STATUS_INVALID_PARAMETER` to both; an allocation size set below a file's length cuts the file to that size,
  where the stock kernel leaves whole clusters (spec stock/04b §2).
  A flush of a disc file succeeds, an empty object name makes an object without a name, a thread may wait on its own handle among others, and a
  search template with a `*` in its middle (`*abc*`) lists the names that fit; the stock kernel refuses all four. The differences that tests found are listed, one line each, in `tests/conformance_title/expected_differences.txt`.
