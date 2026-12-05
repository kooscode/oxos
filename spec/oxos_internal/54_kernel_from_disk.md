# 54. Kernel From Disk: the OXOS in flash boots an OXOS image from the hard disk

Status: phase 1 implemented 2026-12-05. Code: `kernel/src/titles/kernel_from_disk.cpp` (the choice, the image check, the hand-over, the boot record's lines),
`kernel/src/arch/kernel_from_disk.S` (the trampoline), `kernel/modules/kernel_settings.cpp` and `kernel/modules/boot_info.cpp` (the settings and the boot
record, kernel modules), `shared/ini_file/settings_ini.cpp` (`[kernel_from_disk]`) and `shared/ini_file/ini_file.cpp` (`ReplaceSection`), `kernel/boot/bl.cpp`
(the boot source record), `tools/mkbios.py` (the version record), the splash's and the display's parts in `kernel/src/boot_splash/splash.cpp` and
`kernel/src/hardware/video/video.cpp`. Tests: host unit tests (`tests/unit/test_settings_ini.cpp`, `test_ini_file.cpp`); xemu and the consoles (§10).

## 1. What it is
The OXOS kernel in the modchip's flash (the **flashed kernel**) boots an OXOS BIOS image kept as a file on the hard disk (the **disk kernel**), so a new OXOS
release needs a file copy instead of a reflash. The flashed kernel stays the console's recovery kernel: X at power-on for its File Manager, B for safe mode
on it, and it boots itself whenever the chosen image cannot be used.

OXOS is not a softmod and does not run on consoles without a modchip: only OXOS's own flashed kernel loads disk kernels. The user chooses the kernel; there is
no automatic fallback to another image (user, 2026-12-05).

| Phase | What | Status |
|---|---|---|
| 1 | the flashed kernel boots the image `oxos_settings.ini` names; `C:\OXOS\cache\oxos_boot_info.ini` records the kernel in flash and the kernel booted; every image carries a version record | this spec |
| 2 | the OXOS Boot Manager app: every OXOS setting, the kernel in flash, booted and running, an image chosen from `C:\OXOS\bios\`, "Boot once", kernel downloads; B at power-on starts it | planned (spec 39) |
| 3 | automatic updates: the release zip downloaded, `C:\OXOS` backed up and updated | planned |

## 2. Settings (user, 2026-12-05)
`C:\OXOS\oxos_settings.ini`, read at the cold boot by the kernel settings module (`ReadKernelFromDiskSettings`), so the reading costs titles no pages:
```ini
[kernel_from_disk]
kernel_from_disk_enabled = yes
kernel_from_disk_file = C:\OXOS\bios\bios_v0.6.7_256k.bin
```
| Key | Values | Missing or anything else |
|---|---|---|
| `kernel_from_disk_enabled` | `yes`: boot the image below; `no` | off: the flashed kernel boots itself |
| `kernel_from_disk_file` | a full path with its drive letter, as a dashboard's (`[dashboard]`, spec 19; quotes allowed): any OXOS BIOS image, 256 KiB or 1 MiB, generic or 1.6, release or serial | the image cannot be used (§3 step 5) |

- A key given twice: the last one counts. A path naming no drive OXOS knows is no file.
- A release's images are in `C:\OXOS\bios\` once its `OXOS` folder is copied (serial-log builds in `C:\OXOS\bios\serial_debug_bios\`). The shipped
  `oxos_settings.ini` has the section with `no` and the release's own 256 KiB image as the example (`make release` writes its name in).
- Not read in safe mode (B held): safe mode always runs the flashed kernel.

## 3. The flashed kernel's cold boot
In `titles::LaunchAtColdBoot`, boot-only code, after the OXOS folders, the kernel modules' cache and the cache partitions:
| Step | Condition | Outcome |
|---|---|---|
| 1 | this kernel was itself handed over (§4), or netbooted (§5.1) | no Kernel From Disk |
| 2 | `kernel_from_disk_enabled` is not `yes` | no Kernel From Disk |
| 3 | read the file (at most 1 MiB) while the splash shows | not read: the image cannot be used |
| 4 | the payload header `'OXKP'` at 0x6000 and its sizes fit the file; the version record `'OXKV'` at 0x6020 is there (§6); the kernel stream inflates to exactly its size into staging memory (contiguous, 16-64 MB) and is a PE with ImageBase 0x80010000 | a check fails: the image cannot be used |
| 5 | the image cannot be used | the flashed kernel boots itself, its version on the splash (§7), the reason in the boot record (§5); the setting is left as it is |
| 6 | the image's kernel stamp is the flashed kernel's own | no hand-over (nothing to gain) |
| 7 | the splash's X/B window ends: X held | the image is dropped; the flashed kernel's File Manager (spec 32) |
| 8 | B held | the image is dropped; safe mode on the flashed kernel (spec 34 §3.3: no extensions, no boot video, `C:\xboxdash.xbe`) |
| 9 | otherwise | the boot record (§5), then the hand-over (§4) |
- Only the image's payload is used, as netboot does (spec 09 §4): the kernel stream, the key block and the splash. Its X-codes, 2BL and reset code are not:
  the flash's own set the hardware up at power-on, so a fix to them needs a flash.
- Any OXOS image works as a disk kernel on any console: the generic and 1.6 images carry the same kernel stream and key block (checked for v0.6.6); MCPX 1.6
  changes only the X-codes, the 2BL and its pad calibration.
- An eject-button power-on is a normal boot: Kernel From Disk as set, then the dashboard instead of the disc (user, 2026-12-05).
- Cost: the image is read and unpacked during the splash's X/B window, so the boot waits no longer there; the disk kernel's start-up to its title launcher
  takes about 1 s (1.6, serial log).

## 4. The hand-over
1. **The staging memory** (`MmAllocateContiguousMemoryEx`, 16-64 MB: away from everything the copies write and the 2BL's area at 0x400000):
   | Offset | Contents |
   |---|---|
   | 0x0000 | the trampoline's parameters: +0x00 the entry point, +0x04 the key block, +0x08 the record, +0x0C the number of copies, +0x10 the copies {source, destination, bytes} (physical), +0x80 a GDT (null, flat code 0x08, flat data 0x10), +0x98 its descriptor |
   | 0x0100 | the trampoline's code; its stack ends at 0x1000 |
   | 0x1000 | the disk kernel's page 2 (physical 0x2000): zero (the 2BL's records are diagnostics) but the splash record at +0x380 ('OXSP', 0xC00000, the splash's size) |
   | 0x2000 | the image's key block |
   | 0x2400 | the hand-over record (below) |
   | 0x3000 | the unpacked kernel, then the image's splash |
2. **The record** (`KERNEL_FROM_DISK_RECORD`):
   | Field | Value |
   |---|---|
   | Magic, Self, Version | `'OXKF'`, its own physical address, 1 |
   | Flags | 1: X and B were checked (neither held) |
   | BootFlags | the flashed kernel's SMC boot flags (the power-on reason is read once from the SMC), without 0x20 (its fatal-error screen was shown) |
   | FlashedVersion | the flashed kernel's version label, for the disk kernel's log |
   | ScreenPhysical, ScreenBytes | the flashed kernel's splash frame, still on screen (0: the screen was turned off) |
   | DisplayMode, DisplayCr25 | the last full mode change's mode word and CR25 timing bits |
3. **Stop everything:** the splash frame stays on screen unless a copy would write over it (then the screen goes off); the boot marks are closed (the disk
   kernel must not report this boot as stopped in start-up); raise to HIGH_LEVEL, interrupts off, `KiQuickRebootQuiesce()` (every bus master stopped, as
   at a quick reboot: spec/stock/29 §2); the staging's 4 MB region is mapped at its own address through the page directory's self-map (0xC0300000).
4. **The trampoline** (`arch/kernel_from_disk.S`, copied into the staging page so it is not overwritten by the copies): loads its own GDT and reloads the
   segments (never the flashed kernel's descriptors); paging off, CR3 = 0; the copies (the kernel to 0x10000, page 2, the splash to 0xC00000); the 2BL's
   page directory at 0xF000 (`boot/bl.cpp` `BlMain`: 0-256 MB identity and at 0x80000000 with 4 MB pages, 0x300 the directory itself, the NV2A registers
   uncached, the top 4 MB); `wbinvd`; `clts` (the running kernel's lazy FPU switching leaves CR0.TS set, and `fninit` would then fault with no usable IDT
   and reset the console); `fninit`; CR4 |= 0x610, CR3 = 0xF000, CR0 = 0x80010031, as the 2BL; `KernelEntry('OXOS', keys, record)`.
5. **The disk kernel's entry:** `KernelEntry`'s third argument is read only when it is inside 1-64 MB, 4-aligned, with the magic, its own address and the
   version (a 2BL leaves stack contents there). With a record (`titles::TakeBootRecords`, before the memory manager reuses page 2 or the staging memory):
   - the boot flags come from the record; `InitSmcColdBoot` reads only the AV pack (the flashed kernel took the SMC's events and scratch bits, and opened the
     tray for an eject-button power-on);
   - X and B are not waited for again; the File Manager and safe mode are the flashed kernel's;
   - the splash continues from the handed frame, and the first mode set takes the same-mode short path (spec/stock/22 §2.2): no loss of the HDMI signal
     (capture on the 1.6);
   - its version text gets `D` (§7); it never boots another kernel itself, and writes no boot record (the flashed kernel did).
- A kernel older than Kernel From Disk would ignore the record: such images have no version record and are refused (§3 step 4).

## 5. The boot record: `C:\OXOS\cache\oxos_boot_info.ini` (user, 2026-12-05)
What the flash holds and which kernel booted most recently, for the user and for phase 2's Boot Manager. Written at every cold boot by the kernel booted from
flash or netboot, before any hand-over:
```ini
; Written by the OXOS kernel at every power-on: the OXOS in flash and the kernel booted. Changes here are overwritten.

[flash]
version = 0.6.7
kernel_stamp = 0x7e38b763

[booted]
version = 0.6.8+kfd
kernel_stamp = 0x86843f8a
from = disk
file = C:\OXOS\bios\bios_v0.6.8_256k.bin
```
| Key | Value |
|---|---|
| `[flash]` `version`, `kernel_stamp` | the flashed kernel's version text (export 445: `0.6.7`, `0.6.7+s` for a serial build, `DEV`) and its PE time stamp (two builds of one version told apart); written only by a kernel booted from flash |
| `[booted]` `version`, `kernel_stamp` | the kernel that runs the console: the flashed kernel's, or the disk image's from its version record, with `kfd` (`0.6.8+kfd`, `0.6.8+kfds`) |
| `[booted]` `from` | `flash`, `disk` or `netboot` |
| `[booted]` `file` | the image (`from = disk`) |
| `[booted]` `kernel_from_disk_problem` | `FILE: reason` when Kernel From Disk was on but the image could not be used: `no file OXOS can open`, `the file cannot be read`, `not an OXOS BIOS image`, `built before Kernel From Disk`, `its kernel does not unpack`, `no memory to unpack it` |
- Each section is replaced whole and the rest of the file kept (`oxos::ini_file::ReplaceSection`, the kernel's one ini writer; apps edit ini files with
  XODK's ini module). Written to `oxos_boot_info.ini.tmp`, flushed and renamed over the file: a power cut leaves the old file or the new one.
- The kernel running now also says so itself: export 445 `oxos_version_text`.

### 5.1 The boot source record
The 2BL (`kernel/boot/bl.cpp`) writes at physical 0x2390 `'OXBS'` (0x5342584F), then 1 when the kernel came from its flash bank or 2 from a netboot download.
The kernel reads and clears it at entry. Without it (a 2BL older than Kernel From Disk) the kernel takes itself as booted from flash. A netbooted kernel never
boots a disk kernel and never writes `[flash]`.

## 6. The version record in each image
`tools/mkbios.py` writes 32 bytes at bank offset 0x6020, between the payload header and the key block: `'OXKV'` (0x564B584F), the version text (16 bytes,
NUL-padded: `0.6.7`, `0.6.7+s` for a serial build, `DEV`), the kernel's PE TimeDateStamp, two zero words. The Makefile passes the text
(`IMAGE_VERSION_TEXT`). It tells the flashed kernel and apps (phase 2's file browser) what an image holds without unpacking it, and marks images built with
Kernel From Disk.

## 7. The splash and the version shown
No version on the screen until it is known which kernel runs the console; then that kernel's only (user, 2026-12-05).
| When | Splash's bottom text |
|---|---|
| the flashed kernel's splash, every cold boot | `[ Hold X for File Manager ]` |
| the flashed kernel keeps the console (§3 steps 1-8) | a second line: its version, `v0.6.7/CONEXANT` (`v0.6.7+s/CONEXANT` for a serial build) |
| hand-over | the disk kernel continues the same picture, without fading it in again, and draws its own line: `v0.6.8+kfd/CONEXANT`, `v0.6.8+kfds/CONEXANT` for a serial build; shown 1.5 s |
- The version, then after a `+` how the build runs (user, 2026-12-05): `kfd` from disk, `s` a serial-log build, `s` always last and one `+` only: `0.6.8+s`,
  `0.6.8+kfd`, `0.6.8+kfds`; a release revision stays part of the version (`0.6.8b+kfd`), so the version is everything before the `+`. The same text in every
  `graphics::VersionLabel` (the error screens) and export 445, so XODK Dash shows "KERNEL OXOS 0.6.8+kfd".

## 8. Recovery
| Situation | What the user does |
|---|---|
| the image is missing or damaged | nothing: the flashed kernel boots itself; the boot record says why |
| the disk kernel hangs, crashes or misbehaves | power on holding B: safe mode on the flashed kernel and the dashboard; then `kernel_from_disk_enabled = no` or another file (XODK Dash's FTP, or X at power-on for the File Manager) |
| back to the kernel in flash | `kernel_from_disk_enabled = no` |
| an older kernel | the newer apps and extensions in `C:\OXOS` stay: they may not work with it, and the user replaces them if needed (user, 2026-12-05) |

## 9. Memory
- Titles lose nothing: the choice, the image check, the inflater, the hand-over, the trampoline and the boot record's text are boot-only (`.xkb`, `.xka$y`;
  spec 18); the settings and the file writing are kernel module code (spec 43); the chosen image's details are pool memory, freed before the title. Resident:
  the version text (export 445, `XK_PERSIST`, 24 bytes), the hand-over flags and where the kernel came from (8 bytes). `make -C kernel test_memory`: 16 212
  pages, as before; a title under a disk kernel gets the same pages as under the flashed one.

## 10. Tests
| Test | Result (2026-12-05) |
|---|---|
| host unit tests: `[kernel_from_disk]` (off by default, the file, unknown drive, last key counts), `ReplaceSection` (other sections kept, a missing one added, CR LF, any case, the first of two, too small) | pass |
| xemu, serial flashed kernel `DEV+s`, image `0.6.7+s` in `C:\OXOS\bios\`: on | hand-over, the disk kernel shows `0.6.7+kfds`, the dashboard; boot record `[booted] from = disk` |
| xemu: off; file missing; an image from before Kernel From Disk; B held | the flashed kernel boots itself (B: safe mode); boot record `from = flash`, with the problem when on |
| `test_memory` (release) | 16 212 pages |
| hardware (the 1.6 by netboot, its flash's 2BL in charge) | §10.1 |

### 10.1 Hardware (2026-12-05)
The 1.6 (Xcalibur, Modxo): a phase 1 serial kernel (`DEV+s`) netbooted as the flashed kernel (its flash's 2BL in charge, as for a flashed image), the image
`C:\OXOS\bios\bios_v0.6.7_serial_256k.bin` (`0.6.7+s`) uploaded over FTP, the two keys set:
| Check | Result |
|---|---|
| hand-over | the image read, checked and unpacked during the splash; the disk kernel's start-up to its title launcher about 1 s; boot video, XODK Dash |
| picture | an HDMI capture: the splash stays on screen through the hand-over (no signal loss; the only loss is the usual one when XODK Dash sets 720p); the flashed kernel's splash shows only `[ Hold X for File Manager ]`, the disk kernel's adds `v0.6.7+kfds/XCALIBUR` |
| version | XODK Dash and VS Code show the kernel as `0.6.7+kfds` (export 445) |
| boot record | `[flash] version = DEV+s`, `[booted] version = 0.6.7+kfds`, `from = disk`, `file = C:\OXOS\bios\bios_v0.6.7_serial_256k.bin` |
| quick reboots | titles started from XODK Dash and the boot video's quick reboot stay in the disk kernel |
Not run on hardware yet: X or B held with a disk kernel chosen (xemu only), a release (non-serial) image, a 1 MiB image, the Focus and the debug kit as
flashed kernels, an eject-button power-on (the rig cannot press eject).

The boot source record (§5.1) needs the new 2BL: a netboot image flashed before Kernel From Disk gives a netbooted kernel no record, and the kernel then takes
itself as booted from flash (it may boot a disk kernel and writes `[flash]`). The rig's three Modxos were reflashed with phase 1 netboot images (§10.2).

### 10.2 The rig's netboot images (2026-12-05)
The three Modxos reflashed with netboot images from the phase 1 commit (`DEV`; the 1.6's its own MCPX 1.6 build), whose 2BL writes the boot source record.
On each, a power-on with no netboot server boots the flash, which writes `[flash] version = DEV`; a netbooted serial kernel then writes `[booted]
version = DEV+s`, `from = netboot` and leaves `[flash]` as the flash wrote it. On the 1.6, with `kernel_from_disk_enabled = yes`: the flash hands over to the
disk image (`[booted] 0.6.7+kfds`, `from = disk`); the netbooted kernel boots itself instead (no Kernel From Disk).

## 11. Prior art and credits
The idea comes from the scene's BIOS loaders, which start a BIOS image kept as a file. Their sources were read for how a running kernel hands the console to
another image; none of their code is in OXOS:
| Work | What OXOS learnt from it |
|---|---|
| The PhoeniX Project's Phoenix Bios Loader (2003, GPL-2.0) and rmenhal's PBL Metoo Edition (2004, GPL) | the image as a file chosen by a settings file; a screen kept across the hand-over and described to the next kernel (Metoo's `/AVSAVE`); what goes wrong when the running kernel's GDT is kept and devices are left running |
| Xbox-Linux's xbeboot (2002-2005, GPL), on which PBL is built, and Cromwell's Xromwell (XboxDev/cromwell, `boot_xbe/xbeboot.S`, GPL-2.0) | the clean take-over: file systems dismounted, an identity-mapped page, its own GDT, paging off, the copy, `wbinvd`, the jump |
| XBlast OS (bennydiamond/lpcmod_os, GPL-2.0) | a flashed BIOS booting BIOS images from the disk |
Unlike them, the flashed OXOS kernel loads only the image's payload (never a 2BL), stops the devices with its own quick-reboot code, checks the image before
it commits, and hands the next kernel a record instead of a command line. OXOS's netboot (spec 09) already split "the flash sets the hardware up" from
"the payload comes from elsewhere".
