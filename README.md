> [!IMPORTANT]
> <a href="https://discord.gg/8zApSbvTpZ"><img align="left" width="76" hspace="14" src="docs/discord_oxos_xodk.png" alt="OXOS and XODK"></a>
>
> - **[Join the OXOS and XODK Discord server](https://discord.gg/8zApSbvTpZ)**
> - **One BIOS image for everything:** `bios_vX.Y.Z_256k.bin` (or the 1 MB `bios_vX.Y.Z.bin`) runs on every console from 1.0 to 1.6, in xemu, and as a Kernel From Disk image.
> - OXOS 0.6.7 or newer already flashed? Use the Boot Manager's UPDATE tab: it installs a new release as Kernel From Disk, no re-flash needed.

# OXOS = Open Xbox Operating System

OXOS is an open-source replacement for the original Xbox's kernel and BIOS. It runs retail games and dashboards in [xemu](https://xemu.app) and on real
consoles, from a **fully open BIOS image**: no Microsoft code or boot-ROM dump is needed to build or run it.

## Try it

**Flash to a modchip**
1. Download `oxos_vX.Y.Z.zip` from [releases](https://github.com/kooscode/oxos/releases) and unzip it.
2. Flash `OXOS/bios/bios_vX.Y.Z_256k.bin` (or the 1 MB `bios_vX.Y.Z.bin`): every console, 1.0 to 1.6.
3. Copy the `OXOS` folder to `C:\`: hold **X** at boot to upload it from a browser ([OXOS File Manager](#oxos-file-manager)), or use XODK Dash's FTP
   (`OXOS/apps/xodk_dash.xbe`).

**Run as XBE (Modchip with any BIOS, or softmod)**
1. Download `oxos_vX.Y.Z.zip` from the [latest release](https://github.com/kooscode/oxos/releases/latest) and unzip it.
2. Copy the `OXOS` folder to `C:\` over FTP.
3. Set your dashboards and boot preferences in `C:\OXOS\oxos_settings.ini`.
4. Launch `oxos_vX.Y.Z.xbe` from `C:\OXOS\bios` (or copy and launch it from anywhere)

**Updating**
- **Live Update:** hold **B** while booting for SAFE MODE and use the OXOS Boot Manager's UPDATE tab. Your settings are kept.
  Updating from v0.6.11 or older resets them once (the old ones are in `C:\oxos_backup.zip`).
- **By hand:** copy the `OXOS` folder to `C:\`, keeping your own settings where needed, then flash the new BIOS image or launch the new
  `oxos_vX.Y.Z.xbe`.

**[xemu](https://xemu.app/) (Xbox Emulator)**
1. Download `oxos_vX.Y.Z.zip` and `oxos_vX.Y.Z_xemu_disk.zip` from the [latest release](https://github.com/kooscode/oxos/releases/latest) and unzip both.
2. In xemu, *Machine → Settings → System*:
   - *Flash (BIOS) File*: `OXOS/bios/bios_vX.Y.Z.bin`
   - *MCPX Boot ROM File*: empty
   - *Hard Disk*: `oxos_xemu_disk.qcow2`
3. Start it: OXOS is already installed on that disk and boots into XODK Dash, or into the disc image loaded in xemu.



## 480p and 720p upscaling

<img width="100%" src="docs/video_480i_480p_720p.jpg" alt="Halo: Combat Evolved in 480i, 480p and 720p">

<p align="center"><em>Halo: Combat Evolved upscaled from 480i → 480p → 720p</em></p>

> [!TIP]
> **Use LT+RT+Start+White button combo in-game to activate**\
> Adjust Force 480p and 720p Upscaling options in Boot Manager App

- **Force 480p:** Games are shown in 480p where possible (Enabled by default)
- **Upscale 720p:** Games are upscaled to 720p where possible, even 480i forced to 480p
- **Aspect Ratios:** Supports 4:3 and various 16:9 options
- **In-Game-Shortcut:** Use LT + RT + START + WHITE button combo to cycle between modes.
- **Easy Settings:** Use the Boot Manager app to manage Force 480p and 720p Upscale options.
- **NOT upscaled:** PAL 576i games stay as they are. The game still renders at its own resolution.
- **Required:** You must have 480p and 720p and Wide Screen enabled in MS Dash Video Settings

## Modern controllers

<img width="100%" src="docs/controller_support.png" alt="Full controller support in games: wired PS5, Xbox Series X/S, Xbox 360 and original Xbox controllers; wireless through a Mayflash Magic-NS 2 adapter: PS5, PS4, PS3, Xbox Series X/S, Switch Pro, Joy-Con, Wii Remote, Wii U Pro and more">

> [!TIP]
> **Modern controllers are OFF by default**\
> To turn them on, set **`enabled = yes`** under `[oxos_usb]` in **`C:\OXOS\oxos_extensions.ini`**.

- **Native support + Rumble:** plug a wired **Xbox One / Series**, **Xbox 360 / XInput** or **PS5 DualSense** straight into any controller port with a simple [Xbox to USB adapter](https://www.amazon.com/Mcbazel-Xbox-Converter-Adapter-Original-Console/dp/B076HHZ41Z). NO Special dongles required!
- **Xbox 360 / XInput:** wired Xbox 360 controllers, and any controller or adapter in XInput mode.
- **Wireless controllers:** plug in a [Mayflash Magic-NS 2](https://www.mayflash.com/product/showproduct.php?id=45) Bluetooth adapter in XInput mode (green LED). Mayflash lists these wireless controllers:
  - **Xbox:** Series X/S, One (Bluetooth models), Elite Series 2
  - **PlayStation:** DualSense, DualShock 4, DualShock 3
  - **Nintendo:** Switch Pro, Joy-Con, Wii Remote, Wii U Pro
- **Mix and Match:** Use OG Xbox, Xbox Series X/S and PlayStation 5 all at the same time! (i.e. split screen with all three kinds works).
- **Buttons:** A B X Y (✕ ○ □ △ on a DualSense) as they are; LB / L1 = WHITE, RB / R1 = BLACK; Menu / Start / Options = START, View / Back / Create = BACK.
- **Every game:** All Retail and Homebrew games supported.
- **PS5 DualSense light bar**: Lights up when plugged in; Port1=Green, Port2=Blue, Port3=Red, Port4=White.
- **Memory units:** work as before, in a controller or straight in a port.
- **NOT supported:** headsets in original controllers, Xbox 360 wireless receivers, and special controllers like wheels, light guns, Steel Battalion's - to use those, disable the feature.

## Kernel From Disk and Live Updates via Internet

<table>
<tr>
<td width="50%"><img width="100%" src="docs/oxos_boot_manager_installing.png" alt="OXOS Boot Manager: installing a release"></td>
<td width="50%"><img width="100%" src="docs/oxos_boot_manager_set_default.png" alt="OXOS Boot Manager: choosing the kernel used at power up"></td>
</tr>
<tr>
<td align="center"><em>Installing a release</em></td>
<td align="center"><em>Choose the kernel used at power up</em></td>
</tr>
</table>

Flash OXOS **0.6.7 or newer once**: later releases boot from the hard disk and install over the internet, no reflash.

- **Kernel From Disk:** the OXOS in flash boots an OXOS image from `C:\OXOS\bios\`.
- **OXOS Boot Manager** (`C:\OXOS\apps\oxos_boot_manager.xbe`; hold **B** at power-on for safe mode):
  - **UPDATE:** Install latest OXOS's releases directly from GitHub 
  - **BOOT:** Choose any OXOS kernel to boot at power up from HDD.
  - **SETTINGS** and **EXTENSIONS:** turn OXOS's features and extensions on and off.
  - **UDMA:** test faster hard disk modes (UDMA 3 to 6, needs an 80-wire cable) and pick one.
  - **TOOLS:** XODK Dash (FTP server) and the disk check.
- **No modchip:** run OXOS as an XBE ([Try it](#try-it)): `C:\OXOS\bios\oxos_vX.Y.Z.xbe` takes the place of the OXOS in flash, so Kernel From Disk and Live Update work there too.
- **Forks:** If forked OXOS, you can edit `C:\OXOS\oxos_settings.ini` and set `live_update_repo` to point to your own repo

## OXOS Highlights
- **Modern controllers:** Xbox One / Series, Xbox 360 / XInput and PS5 pads in every game, natively (Off by default).
- **[Kernel From Disk (KFD) + Live Update](#kernel-from-disk-and-live-updates-via-internet):** flash once, then install new OXOS releases over the internet.
- **Every console revision, 1.0 to 1.6, one image:** Conexant, Focus and Xcalibur video encoders, composite to 1080i.
- **Complete kernel:** every function and variable of the retail kernel, written [clean-room](dmca_compliance.md).
- **Open source BIOS:** OXOS's own code from the first instruction at boot to running any Xbox title.
- **Big disks:** exFAT (no size limits) and LBA48; FATX disks with extra F:/G: partitions keep working.
- **Power cuts:** a power cut loses at worst some space or leaves a file under two names; the power button finishes disk writes first.
- **Disk check:** runs at the next power-on after an unsafe shutdown (exFAT) and repairs the disk; also in the Boot Manager's TOOLS tab.
- **Blank disk to dashboard without a PC:** a new disk is formatted as exFAT at boot; press X for the [OXOS File Manager](#oxos-file-manager).
- **Titles from disc images:** your own discs dumped to the hard disk, XISO or CCI.
- **[Universal Trainers](#universal-trainers):** a trainer menu for games matching any of the 1,000 trainers included (off as shipped).
- **Title patches:** patch any title from an `.ini` file.
- **Custom Dashboards:** Configure the `[dashboard]` section in `C:\OXOS\oxos_settings.ini` to specify load order.
- **Boot video:** Use OXOS's intro video or replace with your own; off by default (`boot_video_enabled = yes` under `[boot_video]`; [make your own](docs/boot_video.md)).
- **Launch redirects:** `[launch_redirect]` starts another XBE in place of one a title launches ([how](docs/launch_redirect.md)). i.e. Title Update and Xbox Live XBE's can be redirected.
- **Kernel extensions + SDK:** Hook any kernel function and title events (like launch, exit, etc.)
- **In-game shortcuts (IGS):** button combos in any game (`C:\OXOS\extensions\oxos_igs.ini`):
  - **In-game reset:** LT + RT + BACK + BLACK.
  - **[Screenshots](#screenshots):** LThumb + RThumb saves the screen as a PNG in `C:\OXOS\screenshots` (Off by default).
  - **720p upscaling:** LT + RT + START + WHITE.
  - **Your own combos:** start any XBE.
- **[480p and 720p upscaling](#480p-and-720p-upscaling):** 480i games in 480p, 480p games in 720p.
- **Video mode toast:** each title's video mode shows briefly ("Video Mode: 720p"; `show_video_mode = no` under `[toasts]` turns it off).
- **Toasts where and how you like them:** `toast_location` (`TopLeft`, `TopRight`, `BottomLeft`, `BottomRight`, `TopCenter`, `BottomCenter`) and
  `text_color`, `bg_color`, `border_color` (red,green,blue) under `[toasts]`.
- **Compatibility settings:** `[compatibility]` in `C:\OXOS\oxos_settings.ini`: reported kernel version, disc at power-on, cut-short XBEs, disk check at power-on, 480p and 720p output, UDMA mode.
- **Saves, System Link, Xbox Live:** compatible with stock consoles and XB Live / Insignia.
- **Error screens that explain themselves:** what happened and what to try; a kernel crash shows its code for a bug report.
- **Crash dumps:** a kernel crash saves the console's memory for a bug report, read back to the exact line of code ([how](kernel/README.md#crash-dumps-the-consoles-memory-at-a-crash)).
- **XODK Homebrew:** Tight integration with latest [Xbox Open Development Kit (XODK)](https://github.com/kooscode/xodk) to build your own games and apps.
- **GDB debugger:** Remotely debug homebrew, any running title or even the kernel on a real console from gdb or VS Code via LAN or Serial, and take screenshots from XODK's tools. ([how](kernel/README.md#debugging-with-gdb-or-vs-code)).
  - **Remote pads:** a PC presses a pad's buttons over the network, in any title, with no controller plugged in (with modern controllers on).
  - **Debug text from a PC:** a title's debug output read over the network without stopping the console.
  - **Profiler:** sampling profiler (up to 1000 Hz), context-switch records, CPU performance counters and GPU state for XODK's profiler, read over the network while the title runs.
- **Release testing:** about 2,200 automated tests (host + xemu) plus hardware boots.

## OXOS File Manager
<table>
<tr>
<td width="50%"><img width="100%" src="docs/oxos_no_dashboard.png" alt="No Dashboard Found: no dashboard could be loaded, check C:\OXOS\oxos_settings.ini or add the default C:\\xboxdash.xbe; Press X to launch Web File Manager"></td>
<td width="50%"><img width="100%" src="docs/oxos_file_manager_xbox.png" alt="The OXOS File Manager screen on the Xbox, with its web address"></td>
</tr>
<tr>
<td align="center"><em>1. No dashboard yet: press X</em></td>
<td align="center"><em>2. The File Manager on the Xbox</em></td>
</tr>
<tr>
<td width="50%"><img width="100%" src="docs/oxos_file_manager_format_disk.png" alt="Format Disk: the warning dialog asks for the disk's size before it erases the disk"></td>
<td width="50%"><img width="100%" src="docs/oxos_file_manager_browser.png" alt="The OXOS File Manager in a browser: REBOOT and Format Disk on the orange bar, the folders of an exFAT disk, and C:\OXOS listed"></td>
</tr>
<tr>
<td align="center"><em>3. Format Disk</em></td>
<td align="center"><em>4. The File Manager in the browser</em></td>
</tr>
</table>

Press **X** at the boot logo or on "No Dashboard Found", then open the web address shown in any browser on the same network:
- browse the drives; upload files or whole folders (about 11 MB/s);
- create, rename and delete files and folders;
- launch any `.xbe`;
- **REBOOT**, or **Format Disk** to exFAT (type the disk's size to confirm; erases everything).

No log-in: anyone on the network can use it while it is on screen. Built into the kernel, freed when a title starts
([details](spec/oxos_internal/32_file_manager_button.md), [the page](spec/oxos_internal/31_upload_server.md)).

**Whole disks:** XODK Dash, `OXOS/apps/xodk_dash.xbe` (the FTP server and debug dashboard from [XODK](https://github.com/kooscode/xodk)): start it, then any
FTP client (FileZilla, WinSCP, lftp), several at once.

**Disk check:** after an unsafe power-off, the next power-on checks the exFAT disk and repairs it before anything starts.
<table>
<tr>
<td width="50%"><img width="100%" src="docs/oxos_disk_check_required.png" alt="DISK CHECK REQUIRED: the console was not safely powered off, a disk check is required"></td>
<td width="50%"><img width="100%" src="docs/oxos_disk_check_repaired.png" alt="DISK REPAIRED"></td>
</tr>
<tr>
<td align="center"><em>After an unsafe power-off</em></td>
<td align="center"><em>The disk check repaired the disk</em></td>
</tr>
</table>

## Universal Trainers

> [!TIP]
> **Trainers are OFF by default**\
> To turn them on, set **`enabled = yes`** under `[oxos_trainers]` in **`C:\OXOS\oxos_extensions.ini`**.

<table>
<tr>
<td width="50%"><img width="100%" src="docs/oxos_trainers_compatible.png" alt="The trainer menu before Halo 2: trainer 1 of 8, made for this version, switched on with 4 of 13 cheats; Cloaked selected, switched in the game with BACK"></td>
<td width="50%"><img width="100%" src="docs/oxos_trainers_not_compatible.png" alt="The trainer menu before Halo 2: trainer 2 of 8, made for another version, greyed out under a red VERSION NOT COMPATIBLE band"></td>
</tr>
<tr>
<td align="center"><em>A trainer for this version of the game: on, with its cheats</em></td>
<td align="center"><em>A trainer for another version: not compatible, stays off</em></td>
</tr>
</table>

Start a game that has a trainer, from any dashboard, launcher or disc: the trainer menu comes first. Switch on the trainer and cheats, then **Start Game**
(A), or BACK for the dashboard.
- **About 1,000 trainers** ship in `C:\OXOS\trainers\`; add or delete `.etm` files there (rescanned at each menu, or run
  `C:\OXOS\extensions\oxos_trainers.xbe`).
- **In-game buttons** are shown in the menu (Halo 2's Cloaked: BACK).
- **Several trainers for a game:** LEFT and RIGHT; those for another game version are marked.
- **Title updates** are recognized and get the trainer for the updated version.
- **Works everywhere:** every dashboard, disc images, xemu (also **Load Disc**); XBMC4Gamers' own trainers keep working.
- [Details](spec/oxos_internal/37_universal_trainers.md).

## Screenshots
- Enable screenshots in `C:\OXOS\extensions\oxos_igs.ini` by setting `enabled = yes` under `[screenshot]` (off by default).
- Default button combo is LThumb + RThumb (change `buttons` in the same `.ini` if needed).
- Default screenshot location is `C:\OXOS\screenshots` (change `screenshot_folder` in the same `.ini` if needed).

<table>
<tr>
<td width="50%"><img width="100%" src="docs/oxos_screenshot_toast.png" alt="Halo 2 on the TV, captured over HDMI, with the Screenshot Saved toast at the bottom"></td>
<td width="50%"><img width="100%" src="docs/oxos_screenshot_saved.png" alt="The 640x480 PNG the console saved of the same Halo 2 moment"></td>
</tr>
<tr>
<td align="center"><em>On the TV: the toast after the shot</em></td>
<td align="center"><em>The PNG saved on the console</em></td>
</tr>
</table>

## Games and disks
- **exFAT:** format the disk on a PC, or let OXOS: a blank or non-Xbox disk is formatted at boot after a 30 s countdown (power off to keep it), or use
  the File Manager's Format Disk. The drives are folders at its root: `/C`, `/E`, `/F`, ... ([details](spec/oxos_internal/30_disk_format.md)).
- **Game folders:** XODK's isonator (`xodk isonator` in the [XODK](https://github.com/kooscode/xodk) SDK) turns a disc image into a folder dashboards list as the game.
- **Trainers:** [Universal Trainers](#universal-trainers); XBMC4Gamers trainers (.etm, .xbtf) work as on a modded stock BIOS
  ([the pack](third_party/xbox_trainers/README.md)).

OXOS includes no games: make the images from discs you own.

## Developers
- Build, test, debug, source layout: [`kernel/README.md`](kernel/README.md).
- **Remote debugging** (`oxos_gdb`): breakpoints, steps, threads and memory in any title (retail ones too) and in the kernel, from gdb or VS Code
  ([how](kernel/README.md#debugging-with-gdb-or-vs-code)):
  - **Real console:** over the LAN (any modchip), or the serial port (Modxo, debug kit, SuperIO).
  - **xemu:** the same over xemu's network; the kernel from power-on through xemu's gdb port (`make -C kernel run_gdb`).
  - **Your XODK app:** F5 in VS Code builds it, copies it to the console or xemu and debugs it.
- **Virtual pads** (`oxos_usb`): press a console's controller buttons from the PC, in any title, with no controller plugged in.
- **Screenshots** of any title from the PC, and its debug text without stopping it.
- **Profiling** (`oxos_gdb`): a sampling profiler with stack capture, the thread list, context-switch records, Pentium III performance counters and
  NV2A FIFO/PGRAPH snapshots, over UDP with the title running; XODK's profiler reads them ([queries](kernel/README.md#profiler-queries)).
- Crash reports: [crash dumps](kernel/README.md#crash-dumps-the-consoles-memory-at-a-crash), read with each release's debug symbols.
- Specifications: [`spec/`](spec/README.md); what OXOS adds and plans: [`spec/oxos_features.md`](spec/oxos_features.md).
- Real-console testing: the [hardware-in-the-loop rig](docs/hwitl.md).

<table>
<tr>
<td width="50%"><img width="100%" src="docs/xodk_vscode_remote_debugging.png" alt="VS Code stopped at a breakpoint in a title running on a console, debugged over the network, with the title's debug output below"></td>
<td width="50%"><img width="100%" src="docs/xodk_vscode_virtual_controller.png" alt="XODK's Virtual Controller in VS Code plugged into a console's port 1, with the console in the XODK Consoles list"></td>
</tr>
<tr>
<td align="center"><em>Remote debugging over the network</em></td>
<td align="center"><em>Virtual pads: a console's controller from the PC</em></td>
</tr>
</table>

Both from [XODK](https://github.com/kooscode/xodk)'s VS Code extension, which lists the consoles and xemus on the network.

## Not yet
- Retail 1.0 – 1.3 consoles are untested (the Conexant encoder is tested on a 1.0 debug kit).
- Original discs authenticate, but running a title from one is untested on a console; disc images on the hard disk work.

## Credits and license
OXOS is GPL-2.0 ([`LICENSE`](LICENSE)). It uses [XboxDev/cromwell](https://github.com/XboxDev/cromwell) (GPL-2.0), rmenhal's in-game reset and virtual DVD
drive from NKPatcher (GPL-2.0), Paul Bartholomew's (oz_paulb) LBA48 patch and partition table (GPL), Team Resurgent's
[Hermes](https://github.com/Team-Resurgent/Hermes) mount request (GPL-3.0) and libCCI's CCI format (GPL-2.0), the scene's BIOS loaders (The PhoeniX Project's
Phoenix Bios Loader, rmenhal's PBL Metoo Edition, Xbox-Linux's xbeboot, Cromwell's Xromwell, XBlast OS) as the prior art of Kernel From Disk, EvoX M8+ as the
reference studied for large disks and the in-game reset, Intel's Pentium III microcode, [xemu-dashboard](https://github.com/xemu-project/xemu-dashboard)
(MIT), [XboxDev/xbedump](https://github.com/XboxDev/xbedump) (GPL-2.0), which signs the OXOS Loader's XBE at build time, dot colon's
[Vegur](https://dotcolon.net/fonts/vegur/) (CC0), the apps' font, and for its console apps
[XODK](https://github.com/kooscode/xodk) (MIT), downloaded at build time, with SDL3 and the libraries its notices list. Full notices:
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

**Thank you, Roasted,** for [OG-AmpJack](https://github.com/Roasted-Codes/OG-AmpJack), the Xbox Series X controller driver for the original Xbox: it
showed how to start a wired Xbox One / Series pad on the console, and the Series X support of [modern controllers](#modern-controllers) follows it.

**Thank you, CrunchBite,** for [xbox-hd-video-upscaler](https://github.com/CrunchBite/xbox-hd-video-upscaler): it found that the NV2A's unused scaler can show
480p games in 720p without patching them, and its README documents the registers and their values. OXOS's 720p output builds on that find. The names of the
scaler's filter bits come from Linux's nouveau driver
([`nvreg.h`](https://github.com/torvalds/linux/blob/4282ca8931bb8199f569bb2bb46752b22b6b31f4/drivers/gpu/drm/nouveau/dispnv04/nvreg.h#L399-L407)).

## Legal
An independent project, not affiliated with or endorsed by Microsoft. "Xbox" is a trademark of Microsoft Corporation. How OXOS was made, and the legal basis for
it: [`dmca_compliance.md`](dmca_compliance.md).
