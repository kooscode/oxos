# 55. The OXOS Loader: OXOS without OXOS in the flash, from one XBE

Status: implemented 2026-12-08 on branch `dev-oxos-loader`; xemu tested, consoles not yet (§8). Code: `apps/oxos_loader/main.cpp` (`oxos_loader.xbe`, built
with XODK, released as `oxos_vX.Y.Z.xbe`), `shared/kernel_handover/` (the image check and staging, the trampoline and the bus masters stopped: the code
Kernel From Disk uses, spec 54 §3-§4), `shared/graphics/` (the splash's renderer) and `shared/boot_display/` (the splash's mode word), the kernel's own;
`kernel/src/titles/kernel_from_disk.cpp` (the loader's kernel in the flashed kernel's place). Tests: `tests/unit/test_kernel_handover.cpp`;
`make test_oxos_loader STOCK_BIOS=... STOCK_MCPX_ROM=...` (xemu).

## 1. What it is
Kernel From Disk (spec 54) needs OXOS in the modchip's flash. The OXOS Loader puts an OXOS kernel in that place from an XBE, so a console runs OXOS without
OXOS in its flash (user, 2026-12-08):
- **Who it is for:** a softmodded console (the stock BIOS in its flash and an exploit that starts unsigned XBEs), a console whose modchip holds another
  BIOS, and anyone who wants to try OXOS without flashing.
- **What it is:** one file, `oxos_vX.Y.Z.xbe`, in the release's `OXOS\bios\` folder beside its BIOS images (user, 2026-12-09), with that release's 256 KB
  OXOS BIOS image built in. It runs as an ordinary title
  under the running kernel: it shows the image's splash picture at once and gives the console to the image's kernel with the picture on screen.
- **Signed with the homebrew key** (user, 2026-12-24): the build signs the XBE with XboxDev/xbedump's `-habibi` option (`tools/sign_xbe.py`, xbedump at the
  commit pinned in `kernel/Makefile`): every section's SHA-1 digest in its section header, all media types allowed, and an RSA-2048 signature of the header
  made with the homebrew key, which a softmod's loader puts in the kernel's place before it starts an XBE. The entry point and kernel thunk keys stay
  the retail ones (0xA8FC57AB, 0x5B6D40B6), so a kernel that checks no signature, OXOS included, starts it as before.
- **The loader's kernel acts as the kernel in flash:** its splash continues the picture and reads X (File Manager, spec 32) and B (safe mode and the OXOS
  Boot Manager, spec 34 §3.3, spec 54 §12); it boots the image `[kernel_from_disk]` names, as a flashed kernel would (spec 54 §3), and writes the boot
  record. So Live Update (spec 54 §13) works too: the Boot Manager installs a newer release, and the loader's kernel boots it at every start. The XBE itself
  changes only for a newer base kernel.
- **How long OXOS stays:** until the console is switched off. Titles, the dashboard and the in-game reset restart OXOS in memory (quick reboots), so they
  stay in OXOS. At the next power-on the BIOS in flash boots again; a softmod that starts the loader at every boot makes that every boot.

## 2. Using it
| Step | What |
|---|---|
| install | the release zip's `OXOS` folder as `C:\OXOS` (FTP), as on a modchip: the loader is `C:\OXOS\bios\oxos_vX.Y.Z.xbe` (a copy anywhere works too; Live Update brings each release's). The running kernel reads the disk, so a stock kernel needs it FATX (a softmodded console's always is); an exFAT disk works only once OXOS runs |
| start it | from the dashboard, or as what the softmod starts at boot |
| the dashboard under OXOS | `[dashboard]` (spec 19) as shipped: `C:\evoxdash.xbe`, then XODK Dash; never the stock dashboard unless it is listed (§4) |

## 3. Steps
| Step | What | Outcome when it fails |
|---|---|---|
| 1 | no check of the running kernel: under OXOS the loader hands over as under any other kernel, so a newer loader starts a newer OXOS, and its kernel chooses the dashboard (user, 2026-12-11; until then the loader started XODK Dash when OXOS ran already) | - |
| 2 | the built-in image checked as Kernel From Disk checks an image (spec 54 §3 step 4): the payload header, the version record | "Not an OXOS BIOS image" |
| 3 | the splash: the image's scene (its splash after the 20-byte `XKSPLASH` header, spec 54 §4) drawn as the kernel draws it (its end picture, `shared/graphics/vector_renderer.cpp`), without the X and B hint, into a 640x480 X8R8G8B8 frame (contiguous, 16-64 MB, write-combined); shown as the kernel shows its splash: `AvSetDisplayMode` with OXOS's boot mode word (`shared/boot_display`: the AV pack from the SMC's register 4, the standard from setting 0x103, the video flags from setting 8), pitch 2560, then encoder option 9 (screen on); CR25's timing bits read back (CR1F unlocked for the read) | the image has no scene, or no memory: nothing is shown and no frame is handed over |
| 4 | the staging memory: contiguous, 16-64 MB (`MmAllocateContiguousMemoryEx`, the running kernel's) | "Not enough memory" |
| 5 | the kernel unpacked into it and the staging filled as spec 54 §4 step 1 lists | "OXOS image damaged" |
| 6 | the record (spec 54 §4 step 2): Flags 6 (`RECORD_LOADER`, 2: the kernel takes the flashed kernel's place; `RECORD_STARTED_BY_LOADER`, 4: never the stock dashboard; bit 0, X and B checked, clear), BootFlags 0 (a plain power-on), FlashedVersion `loader on` and the running kernel's version (`loader on 1.0.5838.1`), the splash's frame, its mode word and CR25 bits (unless a copy would write over the frame) | |
| 7 | interrupts off; the MCPX's registers at 0xFEC00000-0xFEFFFFFF mapped at their own addresses (a 4 MB uncached page, PDE 0x3FB, through the page directory's self-map at 0xC0300000, which the stock kernel has as OXOS does: spec/stock/01 §4); the bus masters stopped as a quick reboot stops them (spec 54 §4 step 3: the PICs masked, the USB host controllers reset, the AC'97 outputs stopped, the NV2A's interrupts off, the network card reset) | |
| 8 | the staging's first 4 MB mapped at its own address, then the trampoline (spec 54 §4 step 4): OXOS's kernel starts | |
Nothing waits on the way and nothing is read from the disk. A failure opens a text screen (XODK's `ui::Screen` in OXOS's theme, its text as written,
in the tall font) with its line until A or B, then the dashboard starts.

## 4. The loader's kernel
The kernel takes the record as after Kernel From Disk (spec 54 §4 step 5); the record's Flags make the differences:
| What | After the loader |
|---|---|
| its place | `RECORD_LOADER`: booted from the loader (`titles::BootedFrom` = 4), in the place of a flashed kernel: it runs Kernel From Disk (spec 54 §3) and writes the boot record (§5) |
| X and B | bit 0 clear: the kernel reads them during its own splash, so X opens its File Manager and B starts safe mode, which starts the OXOS Boot Manager |
| boot flags | 0; `InitSmcColdBoot` reads only the AV pack (the running kernel took the SMC's events) |
| splash | the kernel continues from the loader's frame, as from a flashed kernel's (spec 54 §7): its first mode set has the record's mode word and takes the same-mode path (spec/stock/22 §2.2, no loss of signal), no fade, its own picture with the X and B hint over the handed one; the picture stays the full 4 s to hold X or B (`boot_splash/splash.cpp`: no fade over a handed frame, the short hold only when bit 0 is set) |
| Kernel From Disk | as from flash: the image `[kernel_from_disk]` names, handed the console with bit 0 set, bit 2 passed on and the splash on screen; not when it is the loader's own kernel (the same kernel stamp), when X or B is held, or when it cannot be used |
| the dashboard | bit 2 (`RECORD_STARTED_BY_LOADER`, kept across quick reboots, passed on by Kernel From Disk): `[dashboard]` is followed as it is, the stock dashboard included when it is listed, but the stock dashboard `C:\xboxdash.xbe` is never the fallback, because a softmod's exploit sits in its start and would run under OXOS (a BIOS loader in it would replace OXOS; a kernel patcher would write into OXOS's memory). Nothing listed (no file, no `[dashboard]`, or safe mode): the OXOS Boot Manager, then XODK Dash (`kernel/modules/dashboard_resolver.cpp`); listed but none on the disk: the No Dashboard Found screen, X for the File Manager. A kernel in flash never sets the bit, so on a modchip, with or without Kernel From Disk, the stock dashboard stays the fallback (user, 2026-12-09) |
| a loader as the dashboard | never: a file `[dashboard]` lists that is an OXOS Loader (its XBE's certificate has the loader's title ID XK-1004, 0x584B03EC, `apps/oxos_loader/Makefile`, or 0x4F580004, a loader's up to v0.6.12-BETA) is passed over as if it were not listed (`kernel/modules/dashboard_resolver.cpp`), by a kernel in flash and by a loader's alike. Started as the dashboard it would load its OXOS, which would start it again: the usual softmod install puts the loader where the softmod starts its dashboard, `C:\evoxdash.xbe`, which is also the first dashboard OXOS's shipped list names. A loader of a release before this rule has the old title ID and its own guard. A loop that arises some other way is left with X held at the splash (the File Manager) or B (safe mode) |
| version | `+kfd`, as any kernel from disk (spec 54 §7) |
| keys | the image's key block, as at a modchip boot (spec/stock/01 §5): the EEPROM key found among the known ones, the retail certificate key |
What the running kernel left running is stopped before the hand-over (§3 step 7) and again at OXOS's entry (spec 10).

## 5. The boot record
`C:\OXOS\cache\oxos_boot_info.ini` (spec 54 §5), written by the loader's kernel as a flashed kernel writes it: `[flash]` names the loader's kernel and adds
`loader = yes` (`version`, `kernel_stamp`, `loader`); `[booted]` has `from = loader` when it runs the console itself, else `from = disk` and the image. A
flashed kernel replaces `[flash]` whole, so `loader` goes when OXOS later starts from flash. The OXOS Boot Manager shows the loader's kernel as `LOADER
KERNEL` (and `kernel in the OXOS Loader` on its BOOT tab), and a boot of it as `SOURCE: OXOS LOADER`.

## 6. Text on screen
None when all goes well: the splash only (§3 step 3). A problem: `OXOS LOADER` and the release's version, then one line and its detail, then
`A: back to the dashboard`:
| Line | Detail |
|---|---|
| Not an OXOS BIOS image | The one built into this XBE |
| Not enough memory | |
| OXOS image damaged | Its kernel doesn't unpack |

## 7. Why not a BIOS loader of the scene
The Phoenix Bios Loader (PBL) and its Metoo Edition (spec 54 §11) start BIOS images built to be loaded from the disk ("BFM" images). Read in the Metoo
Edition's source (`src/load.c`), an OXOS image is not one:
| PBL's test | An OXOS image |
|---|---|
| Metoo's "BFM1" footer (the image's last dword) | the last 16 bytes hold the reset jump (`boot/reset.S`), which a flashed image needs |
| EvoX M8's marker (`$EvoxRom$`) | none |
| otherwise a 2BL in the stock BIOS's layout at the image's end - 0x6200 (0x6000 bytes), its magic checked only with a warning | the end of OXOS's kernel stream: PBL would write the EEPROM key and its option string into it and jump to an address read from it |
PBL also enters a 2BL with paging on, the running kernel's GDT and every device still running; OXOS's 2BL starts only from flash. A BFM build of OXOS (a
footer naming a stub that does §3 steps 7-8) is possible for the Metoo Edition; the loader does the same from an XBE and stops the devices itself.

## 8. Tests
| Test | Result |
|---|---|
| host unit tests (`test_kernel_handover.cpp`): the image read, staged (the kernel, keys, splash, page 2, the record, the trampoline's parameters), refused (no header, a stream past the end, no version record, not a PE image, a stream that does not unpack), an image without a splash | pass |
| `make test_kernel_from_disk` (spec 54 §10): Kernel From Disk on the shared code | pass |
| `make test_oxos_loader` (xemu, 2026-12-08), first run: a modified 4627 BIOS that starts unsigned XBEs (with the MCPX 1.0 boot ROM) starts the loader (the release image built in) as `C:\xboxdash.xbe`, no `[dashboard]`, the Boot Manager on the disk | the record's flags 0x80000006, the kernel `DEV+kfd`, its splash continued from the loader's frame (1 frame, no fade), the Boot Manager the first title (no quick reboot: `C:\xboxdash.xbe`, the loader, skipped), no exception; boot record `[flash] loader = yes`, `[booted] from = loader` |
| second run: Kernel From Disk turned on with another build's image (`0.0.1`), no Boot Manager | the loader's kernel hands over (record flags 0x80000005), `0.0.1+kfd`, its splash continued from the loader's kernel's frame, XODK Dash the first title; `[flash] loader = yes`, `[booted] from = disk` with the image |
| `make test_oxos_loader`, 2026-12-11, with the loader listed in `[dashboard]` (as `C:\xboxdash.xbe`): | passed over; XODK Dash the first title, no quick reboot before it |
| `make test_kernel_from_disk`, 2026-12-11: OXOS's release kernel in flash starts the loader (its fallback `C:\xboxdash.xbe`) | the loader hands over under OXOS as under another kernel: record flags 0x80000006, `DEV+kfd`, the splash continued in one frame, the Boot Manager the first title; the same with the loader listed in `[dashboard]` |
| xemu's window, captured every 0.2 s (2026-12-08) | the stock boot's logo, the loader's picture (OXOS's splash without the hint), the kernel's with the hint; no black frame between them |
Not run yet: a console (a 1.4 or a 1.6 under a stock-style BIOS: the rig's consoles have exFAT disks, which no stock-style kernel reads), a real
softmod's exploit, the 1.6's 5838 kernel, a 128 MB console, X and B held after the loader.
