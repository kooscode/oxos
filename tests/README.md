# Tests
Each phase boots xemu on a copy of the default hard disk (the xemu-dashboard image, fetched on first use, with `launch_dvd_at_boot = yes`:
`make_test_disk.py`; `HDD_IMAGE=...` for another) and prints `[PASS]`/`[FAIL]` per check and `RESULT: PASS`. Most checks are the kernel's boot
self-tests (`kernel_self_tests/`, in the self-test build only), read back by `boot_test.py`.

## Test phases (make targets, in `kernel/`)
| Target | Checks |
|---|---|
| `make test` | the self-test kernel's boot: CPU, memory, scheduler, I/O, FATX, DVD, EEPROM, crypto, the title loader, the serial log; then `test_dash`, `test_relaunch`, `test_fatal`, `test_udf` |
| `make test_dash` | the release kernel boots the dashboard |
| `make test_relaunch` | a title restarts itself through a quick reboot (as `XLaunchNewImage`), at 64 and 128 MB; launch redirects |
| `make test_fatal` | no hard disk: the fatal error (LED, EEPROM history, screen) |
| `make test_udf` | a UDF (DVD-video) disc; a title that reads it, with UDF there only while it is needed (spec oxos_internal/43 §3) |
| `make test_mcpx` | `test_dash` through a real MCPX boot ROM (`MCPX_ROM=...` only) |
| `make test_exfat` | the self-tests on an exFAT disk, Halo 2's cache format, the volume checked by `exfat.py` and the host's `fsck.exfat` (spec oxos_internal/07; about 8 minutes) |
| `make test_exfat_large` | `test_exfat`'s self-tests on a 20 TiB disk (sparse) whose folders and files lie past 16 TiB, the volume checked by `exfat.py` (spec oxos_internal/07 §2.0i) |
| `make test_lba48` | a 2 TB disk: sectors either side of the 28-bit limit and at the end (spec oxos_internal/04) |
| `make test_fatx_layouts` | FATX disks as formatters make them, up to 4 TB, including 1 TB and 2 TB single-F disks (spec oxos_internal/45 §8–9); `ONLY_CASES=name,...` |
| `make test_extensions` | the test extensions, the SDK's examples and the shipped ones over a cold boot and two quick reboots (spec oxos_internal/34 §9.3); the disk check's export on C: during a title (spec oxos_internal/61 §5) |
| `make test_format` | blank and foreign disks formatted as exFAT at boot; no dashboard: error 13, X starts the File Manager; a format asked for by a running title (the test extension format_now, `format_from_title_test.py`): with the kernel modules' cache, and refused without it |
| `make test_upload` | the File Manager: page, listings, upload, folders, launching an XBE; REBOOT, and Format Disk on a disk taken for FATX: refused without the disk's size, then exFAT after the reboot (spec oxos_internal/31 §8) |
| `make test_iso` | the ISO launcher: plain, split, CCI, split CCI, over 4 GB (spec oxos_internal/16) |
| `make test_encoders` | the encoder tables up to date; probe, flags and mode sets on Conexant, Focus and Xcalibur |
| `make test_controller` | every input of a virtual pad reaches an XODK title; in-game shortcuts, a screenshot (a PNG on the disk) and the reset combination (spec oxos_internal/48) |
| `make test_usb` | the same through `oxos_usb.xos`: the title reads the pad through the extension's virtual USB controller; the shortcuts still see it; then a title that stops and starts its USB driver finds the pad each time (spec oxos_internal/50) |
| `make test_boot_video` | the boot video plays, is skipped, a missing file or player, switched off (spec oxos_internal/38) |
| `make test_gdb` | a `GDB=1` kernel's stub driven as gdb does: breakpoints, Ctrl-C, threads, steps, watchpoints, the kernel's breakpoint export, first-chance stops, a breakpoint in a section loaded on demand, `vRun`, a crash, a bug check (about 10 s) |
| `make test_gdb_extension` | the same with `oxos_gdb.xos` on the release kernel, through `tools/gdb_bridge.py` (spec oxos_internal/51 §3; about 15 s) |
| `make test_gdb_network` | the same over xemu's network, no bridge, plus the UDP queries with the title running: sampling profiler, memory access, performance counters, threads, context switches, GPU registers (spec oxos_internal/52; about 15 s) |
| `make test_crash_dump` | crash dumps (spec oxos_internal/53): oxos_gdb with save_crash_dump = yes and the test extension crash_now on xemu's FATX disk: a bug check, the next boot keeping it under its crash's date and time, an exception, the rotation; the dump read back and opened in gdb, and `tools/oxos_crash_dump.py report` with the build's debug symbols naming the crash's source line (about 6 minutes) |
| `make test_kernel_from_disk` | Kernel From Disk (spec oxos_internal/54): the release kernel in flash hands the console to another build's image on the disk; its version, the dashboard, the boot record. Then the OXOS Loader started while OXOS runs (spec oxos_internal/55): it hands over as under any kernel, and a loader listed in `[dashboard]` is passed over |
| `make test_oxos_loader` | the OXOS Loader (spec oxos_internal/55) under `STOCK_BIOS`, a BIOS of your own that starts unsigned XBEs (a modified 4627 one), with the boot ROM it needs (`STOCK_MCPX_ROM`): the hand-over to the release image, a loader listed in `[dashboard]` passed over, the boot record |
| `make test_power_cut` | power cuts during file operations (the test extension power_cut, `power_cut_test.py`): xemu killed at a random moment while files on E: are overwritten, cut down, renamed, moved, renamed and moved over an existing file with replace, created and deleted, 20 times on an exFAT disk and 20 on the FATX disk (`ROUNDS=N`); each round is clean, leaked clusters only, the interrupted rename's, move's or replace's file under two names, or damage, which fails the test (`LENIENT=1` only reports it; `KEEP=DIR` keeps the damaged disks). On the exFAT disk every cut must leave the volume's dirty flag set, and two more boots, which the extension ends itself with a reset and with a power-off, must leave the volume consistent, with nothing leaked and the flag clear; about 6 minutes |
| `make test_disk_check` | the disk check from a power-on (spec oxos_internal/61, `disk_check_test.py`): an exFAT disk with its dirty flag set and a lost cluster, the app on it; the kernel starts the app before the dashboard, which says a check is required; A has the disk repaired, B does not decline it and the check then runs by itself (about 1.5 minutes; needs `/dev/uinput`) |
| `make test_conformance` | the conformance title on the release kernel: each check's kernel calls return what the stock kernel returned (`conformance_title/stock_reference.json`), or the check is listed in `expected_differences.txt`; `ONLY_CHECKS=id,id` |
| `make test_memory` | the memory the kernel gives a title (its free pages and its own), with and without the "limit to 64 MB" flag; `MEMORY=128`, `MEMORY_BIOS=...` |
| `make conformance_reference` | records that reference again: the conformance title on a stock 4627 BIOS that starts unsigned XBEs (`STOCK_BIOS=... STOCK_MCPX_ROM=...`, your own files); not in the regression |
| `make image_test` / `run_image_test` | the image test title ([`image_test_title/`](image_test_title/README.md)); not in the regression |

Needs: `test_format`, `test_upload`, `test_controller`, `test_usb`, `test_boot_video` and `test_disk_check` write access to `/dev/uinput`;
`test_controller`, `test_memory` and `test_conformance` XODK (`make -C kernel xodk`) and cmake, flex, bison; `test_boot_video` ffmpeg and the PC's X
display; `test_power_cut` qemu-img.
`fsck.exfat` (exfatprogs) is used when it is installed: `test_exfat`, `test_format`, `test_upload` and `test_power_cut` check their exFAT volumes with it
too, and print `[SKIP]` without it.

## Regression run
`make regression` (in `kernel/`): the host unit tests, then every phase above (about 35 minutes).
- Goes on after a failure; one summary (result, checks, time per phase) and each phase's log in `build/regression/`.
- Fails when any phase fails or `test_memory` reports fewer than 16 212 pages given to a title on 64 MB (stock: 16 216, spec oxos_internal/18 §7).
- `MCPX_ROM=...` adds `test_mcpx`; `STOCK_BIOS=... STOCK_MCPX_ROM=...` adds `test_oxos_loader`; `ONLY=test_exfat,test_iso` runs some phases.
- `make release` runs only the unit tests and `test_dash`.
- Run it on request and after a large change (file systems, memory, boot, the title loader, quick reboot, many files).

**xemu sometimes freezes** (no CPU, no QMP answer): the tests give up after 60 s without an answer (`[FAIL] xemu: no answer ... (xemu froze)`,
`QMP_TIMEOUT` in `controller_test.py`), and a phase stops after 30 minutes (`PHASE_LIMIT_MINUTES` in `tools/regression.py`). Not a kernel failure: run it
again.

## Files
| File | What it is |
|---|---|
| `boot_test.py` | the runner of most phases: test disc, disk copy, xemu, results over QMP |
| `kernel_self_tests/` | the boot self-tests compiled into the self-test kernel, one file per part |
| `unit/` | the host unit tests ([`unit/README.md`](unit/README.md), spec oxos_internal/11) |
| `extensions/` | the test extensions for `test_extensions` (hook chain, failing load, wrong version, slow run loop, run-once, plain C), `test_crash_dump` (crash_now), `test_format` (format_now) and `test_power_cut` (power_cut) |
| `format_from_title_test.py` | `test_format`'s format asked for by a running title: the serial log and the disk each run leaves |
| `disk_check_test.py` | `test_disk_check`: makes the damaged exFAT disk, answers the app with the virtual controller, follows its lines on the serial log, checks the disk afterwards |
| `power_cut_test.py` | `test_power_cut`: boots, kills xemu, checks the disk and its files against the extension's serial log; `--only exfat`, `--seed N`, `--max-delay S` |
| `crash_dump_test.py` | `test_crash_dump`: oxos_gdb and crash_now on the FATX disk, the serial log and the disk each boot leaves, the dump read back |
| `kernel_test_title/` | the kernel test title: loading, clock, pool, disc reads, threads, drive letters, sections, SHA-1, relaunch |
| `controller_test_title/` | shows every controller input and records what arrived (XODK, SDL3) |
| `usb_restart_title/` | stops and starts its USB driver and counts the controllers found (XODK) |
| `dvd_video_title/`, `dvd_video_test.py` | the title and the checks of `test_udf`'s second part: a DVD-video or a game disc read across quick reboots (XODK) |
| `memory_test_title/` | counts the memory a title gets (XODK, SDL3) |
| `disk_speed_title/` | the hard disk's sequential write and read rates through a 256 MB file on E:, every word checked (XODK; `make -C tests/disk_speed_title`; spec oxos_internal/57 §8) |
| `conformance_title/` | makes the kernel calls titles make and keeps what each returned (XODK): one file of checks per part of the kernel (`conformance.h` says how to add one), the stock kernel's recorded results (`stock_reference.json`, `stock_status_to_error.txt`), the differences OXOS may show (`expected_differences.txt`) and the checks each side leaves out (`skip_stock.txt`, `skip_oxos.txt`) |
| `gdb_test_title/`, `gdb_test.py` | the title and the driver of the `test_gdb*` phases |
| `partition_probe_title/`, `fatx_layout_test.py` | the title and the checks of `test_fatx_layouts` |
| `boot_video_test.py` | `test_boot_video` |
| `memory_test.py` | `test_memory` |
| `conformance_test.py` | `test_conformance`, `conformance_reference` |
| `usb_restart_test.py` | `test_usb`: the USB driver stopped and started again (`tests/usb_restart_title/`), with and without oxos_usb |
| `controller_test.py` | `test_controller` (`--igs`: the shortcuts), `test_usb` (`--usb`: through oxos_usb) |
| `virtual_gamepad.py` | a uinput gamepad that xemu sees as a USB pad (`VirtualPad`) |
| `mkxiso.py` | the XDVDFS test disc, or any folder as a disc |
| `mkcci.py` | a CCI image from an ISO |
| `mkudf.py` | the UDF test disc |
| `make_test_disk.py` | the tests' default disk (`build/test_disk/`, made by `make`): xemu-dashboard's disk with `C:\OXOS\oxos_settings.ini` saying `launch_dvd_at_boot = yes`, so test titles start from xemu's drive at power-on |
| `fatx.py` | reads and checks FATX disks (`--check IMG`: chains into free clusters, clusters used twice, leaked clusters), writes test disks: `python3 tests/fatx.py SRC.qcow2 --add "E:\Folder=host/folder" --out NEW.qcow2` |
| `exfat.py` | builds and checks exFAT disks: `--from-fatx SRC DST` (`--size 20T`, `--data-past 16T`), `--check IMG`, `--ls IMG /path`, `--add /F/dir=HOST`; `fsck_exfat()` runs the host's `fsck.exfat -n` on the volume inside a disk image |
| `qcow2.py` | reads xemu disk images (never writes the source), and raw ones; `--grow SRC DST 2T` |
| `test_lzx_frames.py` | checks the LZX compressor: `python3 tests/test_lzx_frames.py` |
