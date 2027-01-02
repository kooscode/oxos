# 54. Kernel From Disk: the OXOS in flash boots an OXOS image from the hard disk

Status: phases 1 and 2 implemented 2026-12-05 (phase 2: §12). Code: `kernel/src/titles/kernel_from_disk.cpp` (the choice, the hand-over, the boot record's lines),
`shared/kernel_handover/` (the image check and staging, `kernel_handover.h`; the trampoline, `handover_trampoline.S`; the bus masters stopped,
`bus_masters.h`, which the quick reboot's `KiQuickRebootQuiesce` also runs), `kernel/modules/kernel_settings.cpp` and `kernel/modules/boot_info.cpp` (the settings and the boot
record, kernel modules), `shared/ini_file/settings_ini.cpp` (`[kernel_from_disk]`) and `shared/ini_file/ini_file.cpp` (`ReplaceSection`), `kernel/boot/bl.cpp`
(the boot source record), `tools/mkbios.py` (the version record), the splash's and the display's parts in `kernel/src/boot_splash/splash.cpp` and
`kernel/src/hardware/video/video.cpp`. Tests: host unit tests (`tests/unit/test_settings_ini.cpp`, `test_ini_file.cpp`, `test_kernel_handover.cpp`);
`make test_kernel_from_disk` (xemu); the consoles (§10).

## 1. What it is
The OXOS kernel in the modchip's flash (the **flashed kernel**) boots an OXOS BIOS image kept as a file on the hard disk (the **disk kernel**), so a new OXOS
release needs a file copy instead of a reflash. The flashed kernel stays the console's recovery kernel: X at power-on for its File Manager, B for safe mode
on it, and it boots itself whenever the chosen image cannot be used.

Kernel From Disk is the flashed kernel's: only OXOS's own kernel in flash loads disk kernels this way. The user chooses the kernel; there is
no automatic fallback to another image (user, 2026-12-05).

| Phase | What | Status |
|---|---|---|
| 1 | the flashed kernel boots the image `oxos_settings.ini` names; `C:\OXOS\cache\oxos_boot_info.ini` records the kernel in flash and the kernel booted; every image carries a version record | §2-§11 |
| 2 | the OXOS Boot Manager app: OXOS's settings and extensions, the kernel in flash, active and at the next power up, an image chosen from `C:\OXOS\bios\` (default or once); B at power-on starts it | §12 |
| 3 | Live Update: OXOS releases from GitHub downloaded and installed, `C:\OXOS` backed up first | §13, in progress |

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
In `titles::LaunchAtColdBoot`, boot-only code, after the OXOS folders, the kernel modules' cache and the cache partitions. X and B come first (user,
2026-12-10: the File Manager and safe mode are decided before any setting is read or applied, so a setting that stops the console cannot keep them from
starting); they are known once the splash's X/B window has ended:
| Step | Condition | Outcome |
|---|---|---|
| 0 | X held | no Kernel From Disk, nothing read: the flashed kernel's File Manager (spec 32) |
| 0 | B held | no Kernel From Disk, nothing read: safe mode on the flashed kernel (spec 34 §3.3: no extensions, no boot video, no setting of `oxos_settings.ini`); a Boot once file waits for the next boot |
| 1 | this kernel was itself handed over by a flashed kernel (§4), or netbooted (§5.1) | no Kernel From Disk |
| 2 | `kernel_from_disk_enabled` is not `yes` | no Kernel From Disk |
| 3 | read the file (at most 1 MiB) | not read: the image cannot be used |
| 4 | the payload header `'OXKP'` at 0x6000 and its sizes fit the file; the version record `'OXKV'` at 0x6020 is there (§6); the kernel stream inflates to exactly its size into staging memory (contiguous, 16-64 MB) and is a PE with ImageBase 0x80010000 | a check fails: the image cannot be used |
| 5 | the image cannot be used | the flashed kernel boots itself, the reason in the boot record (§5); the setting is left as it is |
| 6 | the image's kernel stamp is the flashed kernel's own | no hand-over (nothing to gain) |
| 7 | otherwise | the boot record (§5), then the hand-over (§4) |
- Only the image's payload is used, as netboot does (spec 09 §4): the kernel stream, the key block and the splash. Its X-codes, 2BL and reset code are not:
  the flash's own set the hardware up at power-on, so a fix to them needs a flash.
- Any OXOS image works as a disk kernel on any console: the generic and 1.6 images carry the same kernel stream and key block (checked for v0.6.6); MCPX 1.6
  changes only the X-codes, the 2BL and its pad calibration. Since 2026-12-08 every image is universal (spec 28 §5): its kernel stream starts at 0x7110
  instead of 0x6110, which every version reads through the payload header's offset; checked both ways on the 1.6, the 1.4 and the debug kit (a universal
  flash handing over to a 0.6.9 or universal disk image, the 1.6's v0.6.7 and the 1.4's v0.6.8 flash handing over to a universal one).
- An eject-button power-on is a normal boot: Kernel From Disk as set, then the dashboard instead of the disc (user, 2026-12-05).
- Cost: the image is read and unpacked after the splash's X/B window (until 2026-12-10 it was read during it, before X and B were known); the disk
  kernel's start-up to its title launcher takes about 1 s (1.6, serial log).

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
2. **The record** (`oxos::kernel_handover::RECORD`):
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
   at a quick reboot: spec/stock/29 §2, spec 46 §3a; `shared/kernel_handover/`); the staging's 4 MB region is mapped at its own address through the page
   directory's self-map (0xC0300000).
4. **The trampoline** (`shared/kernel_handover/handover_trampoline.S`, copied into the staging page so it is not overwritten by the copies): loads its own
   GDT and reloads the segments (never the flashed kernel's descriptors); paging off, CR3 = 0; the copies (the kernel to 0x10000, page 2, the splash to
   0xC00000); the 2BL's page directory at 0xF000 (`boot/bl.cpp` `BlMain`: 0-256 MB identity and at 0x80000000 with 4 MB pages, 0x300 the directory itself,
   the NV2A registers uncached, the top 4 MB); `wbinvd`; `clts` (the running kernel's lazy FPU switching leaves CR0.TS set, and `fninit` would then fault
   with no usable IDT and reset the console); `fninit`; CR4 |= 0x610, CR3 = 0xF000, CR0 = 0x80010031, as the 2BL; `KernelEntry('OXOS', keys, record)`.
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

## 7. The splash
The splash's bottom line is only the buttons held at power-on, the same in both kernels: `(X) = File Manager    (B) = Safe Mode` (X and B drawn as the
controller's buttons). No version on the splash (user, 2026-12-05: XODK Dash and the Boot Manager show it). After a hand-over the disk kernel continues the
same picture without fading it in again and holds it 1.5 s (the flashed kernel already waited for X and B).

The version text, everywhere the kernel names itself (`graphics::VersionLabel`: the error screens; export 445, so XODK Dash shows "KERNEL OXOS 0.6.8+kfd"):
the version, then after a `+` how the build runs (user, 2026-12-05): `kfd` from disk, `s` a serial-log build, `s` always last and one `+` only: `0.6.8+s`,
`0.6.8+kfd`, `0.6.8+kfds`; a release revision stays part of the version (`0.6.8b+kfd`), so the version is everything before the `+`.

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
| `make test_kernel_from_disk`: the release kernel in flash, another build (`0.0.1`) as the image, no buttons held | hand-over (record flags 0x80000001), the disk kernel shows `0.0.1+kfd`, the dashboard; boot record `[flash]` and `[booted] from = disk` (2026-12-08) |
| `test_memory` (release) | 16 212 pages |
| hardware (the 1.6 by netboot, its flash's 2BL in charge) | §10.1 |

### 10.1 Hardware (2026-12-05)
The 1.6 (Xcalibur, Modxo): a phase 1 serial kernel (`DEV+s`) netbooted as the flashed kernel (its flash's 2BL in charge, as for a flashed image), the image
`C:\OXOS\bios\bios_v0.6.7_serial_256k.bin` (`0.6.7+s`) uploaded over FTP, the two keys set:
| Check | Result |
|---|---|
| hand-over | the image read, checked and unpacked during the splash; the disk kernel's start-up to its title launcher about 1 s; boot video, XODK Dash |
| picture | an HDMI capture: the splash stays on screen through the hand-over (no signal loss; the only loss is the usual one when XODK Dash sets 720p); the flashed kernel's splash shows only `[ Hold X for File Manager ]`, the disk kernel's adds `v0.6.7+kfds/XCALIBUR` (phase 1; the splash has no version line since phase 2, §7) |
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

## 12. Phase 2: the OXOS Boot Manager (user, 2026-12-05)
`C:\OXOS\apps\oxos_boot_manager.xbe` (`apps/oxos_boot_manager/`), built with XODK. It is spec 39's "OXOS Setup", in XODK Dash's look: its screen is
laid out after XODK Dash's (MIT, `screen.cpp`, credited in the file and in THIRD_PARTY_NOTICES.md) and drawn with XODK's widgets (`xodk::ui`, its canvas
and its gamepad events) in OXOS's theme (`apps/oxos_theme/`), with the Boot Manager's tabs. It edits the ini files with XODK's ini module, which keeps
every line it does not change, and needs an XODK that has the widgets; `make -C kernel apps` builds it and the release zip ships it in `OXOS\apps\`
(from 0.6.7).

### 12.1 What it shows
| Part | Contents |
|---|---|
| logo | OXOS over "BOOT MANAGER" (`assets/oxos_boot_manager_logo.svg`, drawn into two PNG files with XODK's `svg_to_png`, as XODK Dash's logo) |
| card, KERNEL INFO | FLASHED KERNEL (its version from the boot record's `[flash]`; lamp green only when the active kernel came from flash), ACTIVE KERNEL (export 445; `SOURCE: DISK`, `FLASH` or `NETBOOT`, `(ONCE)` after a Boot once), POWER UP KERNEL (the version of the default kernel and its source; amber when it is not the active one), LAST POWER UP (red, when the image could not be used, with the reason) |
| card, CONSOLE INFO | MEMORY (`MmQueryStatistics`), TEMP (CPU and board, every 3 s), ENCODER (the SMBus address that answers, as the kernel finds it: 0x8A Conexant, 0xD4 Focus, 0xE0 Xcalibur), AV (the SMC's AV pack, register 4), VIDEO (the TV standard), REGION; the drives C, E, F, G that are there, with their free space. No serial number or MAC address (user: they end up in screenshots) |
| BOOT | the tab it opens on: under CONSOLE FLASH, HDD KERNELS (`C:\OXOS\bios\`) and HDD KERNELS (SERIAL) (`C:\OXOS\bios\serial_debug_bios\`; any other folder there gets its own heading), each with its count: the flashed kernel and every image with a version record (images built before Kernel From Disk are left out); badges DEFAULT and ACTIVE. A sets the default (`[kernel_from_disk]`), X boots it once, Y deletes an image (not the default) |
| SETTINGS | BOOT VIDEO (POWER ON), BOOT VIDEO (ALWAYS), TOASTS (ALL), TOASTS (VIDEO MODE), EXFAT SHOWN AS FATX, LAUNCH DVD AT BOOT, ALLOW BROKEN XBE, SKIP DISK CHECK (since 2026-12-14), FORCE 480P (`force_480p`, since 2027-01-01), each with ON and OFF; TOASTS (LOCATION) (`toast_location`: TOP LEFT ... BOTTOM RIGHT), UPSCALE 480P TO 720P (`upscale_480p_to_720p`: OFF, 4:3, 16:9, 16:9 NN, 16:9 SHARP, the names of the in-game toasts; since 2027-01-01) and KERNEL VERSION (`reported_kernel_version`: 1.0.9000.0, 1.0.5838.1, 1.0.4627.1; another value in the file is kept as a first choice) as selectors, LEFT and RIGHT stepping through the values (since 2026-12-13); a row whose feature needs another (ALWAYS needs POWER ON, VIDEO MODE and LOCATION need ALL) is greyed out and shown OFF while that one is off, and keeps its own value in the file. Toast colours stay in the file |
| EXTENSIONS | each section of `oxos_extensions.ini` with ON and OFF |
| TOOLS | OXOS's other apps, a button each: FTP (XODK DASH), which starts `C:\OXOS\apps\xodk_dash.xbe` (it has the FTP server), and HARD DISK CHECKER, which starts the disk check app, `C:\OXOS\apps\oxos_disk_check.xbe`; one that does not start is said so, with where it should be |
| EXIT | REBOOT, POWER OFF |
- Controls as XODK Dash's: LT and RT switch tabs, the D-pad or the left stick moves (repeating while held), left and right choose ON or OFF, A selects, BACK
  reboots; a change to switches shows APPLY and RESET; questions are answered with A (yes) and B (no), deletes in a red box.
- A kernel older than the Boot Manager's own release (the version records compared, `0.6.7b` > `0.6.7`): the question warns that the extensions will be
  turned off, and every extension is switched off before the kernel is set (user, 2026-12-05: they may need what an older kernel lacks); a notice then says
  to turn them on again once they work with it.
- Feature names are OXOS's own (TOASTS, BOOT VIDEO); the line under each says what it does.

### 12.2 The kernel's part
| Change | Detail |
|---|---|
| safe mode starts the Boot Manager | B held at power-on: the flashed kernel, safe mode (spec 34 §3.3), and `C:\OXOS\apps\oxos_boot_manager.xbe` as the dashboard; `C:\xboxdash.xbe` when it is missing (`titles::LaunchDashboard`, `IsDashboardOnDisk`) |
| Boot once | the Boot Manager writes `C:\OXOS\cache\oxos_boot_once.txt` (an image's drive path, or `flash`) and restarts the console through the SMC (`HalReturnToFirmware(1)`). At the next cold boot the flashed kernel's settings module reads it and deletes it first (a kernel that hangs is not booted again), then that kernel boots instead of the default; the boot record says `boot_once = yes`. The power up after that boots the default again |
| the splash | its only text, at the bottom: `(X) = File Manager    (B) = Safe Mode` (the X and the B drawn as the controller's buttons, `graphics::DrawText`); no version line (§7) |

### 12.3 Tests (2026-12-05)
| Test | Result |
|---|---|
| host unit tests: Boot once's file (an image, `flash`, an unknown drive) | pass |
| xemu: B held starts the Boot Manager; each tab drawn at 480p; Boot once on the serial copy restarted, booted it once (`boot_once = yes`), the file deleted | as designed |
| the 1.6 (flashed with this kernel): the splash, B into the Boot Manager, the tabs at 720p, the kernel list, settings and extensions saved | as designed (the user, on the console) |

## 13. Phase 3: Live Update (user, 2026-12-05)
The Boot Manager's first tab, labelled UPDATE (LIVE UPDATE until 2026-12-11: the user shortened the label so that every tab's label fits), in
`apps/oxos_boot_manager/live_update.cpp` (the Boot Manager opens on BOOT, the second; user, 2026-12-05). Generic parts come from XODK, never from the app
(user, 2026-12-05): HTTPS, JSON, zip, and (XODK 0.1.9) SHA-256, redirects and the download to a file.

### 13.1 The list
| Step | Detail |
|---|---|
| when | the first time the tab is shown; Y asks again |
| network | started with the console's own network settings (XODK); a failure is shown with the reason ("No network: no DHCP address") |
| repository | `oxos_settings.ini`'s `[live_update]` `live_update_repo`, a GitHub address (`https://github.com/OWNER/NAME`; `http`, `www.`, a trailing `/` or `.git` taken), so a fork's consoles update from the fork (user, 2026-12-05); `https://github.com/kooscode/oxos` when it is not there. An install carries the console's value into the release's `oxos_settings.ini` |
| request | `GET https://api.github.com/repos/OWNER/NAME/releases?per_page=30`, certificates checked against the Mozilla bundle XODK ships: the XBE's section `ca_bundle`, not loaded with the title, read from the XBE's file when it connects and freed after the list or the install. Once an install replaces files the certificates stay loaded: the XBE on disk is then the release's, which may not have the section |
| rows | each release that is not a draft and has its `oxos_vX.Y.Z.zip`, newest first: OXOS X.Y.Z, its date and the zip's size; badges NEWEST (the newest that is not a pre-release), PRE-RELEASE, ACTIVE (the running kernel's release, flavour ignored) or ON DISK (an image of that release in `C:\OXOS\bios\`) |
| too old | releases before 0.6.7 have no version record (§6) and cannot boot from disk: greyed, "flash only", A does nothing |

### 13.2 Installing (A on a release)
A release that is ACTIVE or ON DISK is reinstalled the same way, a fresh copy from GitHub (the legend says REINSTALL, the question "Reinstall OXOS
X.Y.Z?"; user, 2026-12-05: to repair a `C:\OXOS` that was changed). It puts every
setting back to the release's; any other release keeps the console's settings (§13.3; user, 2026-12-28). The question (user, 2026-12-05: no paths): "Install OXOS
X.Y.Z?", "Your settings are kept." and "New trainers are not installed."; for a reinstall "This overwrites your current settings." in place of the first line.
Then, with a progress box over the tab (each step's share done):

| Step | What | On failure |
|---|---|---|
| 1 download | the zip to `C:\oxos_update.zip` (through a `.tmp` file), its SHA-256 checked against the asset's `digest` from the list as it arrives; B cancels | nothing changed; the zip deleted |
| 2 check | the zip opened, every entry's CRC-32 checked; it must hold `OXOS/bios/bios_vX.Y.Z_256k.bin`, on every console: Kernel From Disk takes only the image's kernel, which no console revision changes | nothing changed |
| 3 backup | `C:\OXOS` to `C:\oxos_backup.zip`, under `OXOS/`, replacing the last backup, compressed fast; without `crash\` (crash dumps, 67 MB each), `cache\` (made again at each cold boot) and `trainers\` (a thousand files the install leaves alone) | nothing changed |
| 4 unpack | each file under the zip's `OXOS/` over `C:\OXOS\` (folders made; each file written through a temporary file and renamed); the zip's other top-level files (README, licences) are for the PC and skipped, and so is its `OXOS/trainers/` (the console keeps its own trainers). Files in `C:\OXOS` that the release does not have stay | stops at the file; the notice names it and points to the backup |
| 5 default | `[kernel_from_disk]` in the release's own `oxos_settings.ini`: enabled, the image of step 2 | the notice says so |
| 6 | the zip deleted; "Restart with OXOS X.Y.Z now?" (A restarts through the SMC, as Boot once) | |

- The ini files: §13.3.
- To go back: unpack `C:\oxos_backup.zip`'s `OXOS` folder over `C:\OXOS` (FTP from a PC), or choose another kernel in BOOT.

### 13.3 The console's settings (user, 2026-12-28)
Step 4 of an install, for each ini file of the release that the console has already (`apps/oxos_boot_manager/settings_merge.cpp`). A reinstall takes the
release's files as they are, apart from `live_update_repo`.

| File | Result |
|---|---|
| `oxos_settings.ini` | merged; `[dashboard]` and `[launch_redirect]` are lists: the console's section as a whole |
| `extensions\oxos_igs.ini` | merged; each shortcut's section is the console's as a whole |
| `oxos_extensions.ini`, `apps\xodk_dash.ini`, every other ini file | merged |
| `extensions\oxos_trainers.ini` | the console's file, untouched: it lists the trainers on the console, which an install leaves alone |
| `oxos_title_patches.ini` | the release's file: fixes, not settings (one a release dropped must not come back) |

- Merged: the release's file with its comments and new keys; each key the console has takes the console's value; keys and sections only the console has are
  added at the end of their section or of the file. Comments the owner added are not carried over (they are in the backup).
- A default a release changes does not reach a console that has the key: its value counts as the owner's.
- The merged file replaces the console's through a temporary file and a rename, so a power cut leaves the old settings or the new ones.
- The Boot Manager that installs does the merge: updates started from OXOS 0.6.11 or older still replace the settings.
