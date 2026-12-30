# OXOS apps

OXOS's console apps: `C:\OXOS\apps\`, one folder per app, built with [XODK](https://github.com/kooscode/xodk) 
through [`../tools/xodk_app.mk`](../tools/xodk_app.mk). Their screens are XODK's widgets (`xodk::ui`) in OXOS's theme
([`oxos_theme/`](oxos_theme/): flat surfaces in OXOS's colours, in OXOS's font).

```sh
make -C kernel apps              # every app: the boot video player into build/apps/oxos_boot_video/xbox/default.xbe, the Boot Manager, the disk check, the Loader, XODK Dash
make -C kernel oxos_boot_video   # one app
make -C kernel xodk_dash         # XODK Dash from the pinned XODK download, as a title folder: build/apps/xodk_dash/
```

| Folder | On the console | What it is |
|---|---|---|
| [`oxos_boot_video/`](oxos_boot_video/) | `C:\OXOS\apps\oxos_boot_video.xbe` | the boot video player, started by the kernel before the first title ([spec 38](../spec/oxos_internal/38_boot_video.md)); `make -C kernel oxos_intro_video` makes OXOS's boot video |
| [`oxos_boot_manager/`](oxos_boot_manager/) | `C:\OXOS\apps\oxos_boot_manager.xbe` | the OXOS Boot Manager, in XODK Dash's layout: BOOT (Kernel From Disk), UPDATE (Live Update), SETTINGS, UDMA, EXTENSIONS and TOOLS (XODK Dash, the disk check); safe mode (B at power-on) starts it ([spec 54 §12](../spec/oxos_internal/54_kernel_from_disk.md)). |
| [`oxos_disk_check/`](oxos_disk_check/) | `C:\OXOS\apps\oxos_disk_check.xbe` | the disk check: started by the kernel first after an unsafe shutdown (exFAT), or from the Boot Manager's TOOLS tab (any disk); has the kernel check and repair the disk's volumes, then goes on ([spec 61](../spec/oxos_internal/61_disk_check.md)); `make -C kernel oxos_disk_check` |
| [`oxos_loader/`](oxos_loader/) | `C:\OXOS\bios\oxos_vX.Y.Z.xbe` (a copy anywhere works too) | the OXOS Loader: OXOS on a console without OXOS in its flash (a softmodded one, or to try it without flashing), the release's image built in, with Kernel From Disk's code (`shared/kernel_handover`); its kernel then acts as a kernel in flash. It hands over under OXOS too: a newer loader starts a newer OXOS ([spec 55](../spec/oxos_internal/55_oxos_loader.md)) |
| (XODK's) | `C:\OXOS\apps\xodk_dash.xbe` | XODK Dash: the FTP server (`SITE LAUNCH`, `SITE REBOOT`, on OXOS `SITE FORMAT-EXFAT`) and debug dashboard, XODK's own program, shipped unchanged; `netboot.py IMAGE --title build/apps/xodk_dash --title-name xodk_dash` runs it |

## Title IDs

Every XBE OXOS builds has a title ID of its own (`XODK_TITLE_ID` in its Makefile), so no two of them share save folders, title patches or what a
debugger or a tool reports. They are `XK-NNNN` (0x584B and the number: `XK-1001` is 0x584B03E9), from 1001 up:
XODK's own titles have the numbers below 1000.

| ID | XBE |
|---|---|
| XK-1001 | the OXOS Boot Manager (`apps/oxos_boot_manager`) |
| XK-1002 | the disk check (`apps/oxos_disk_check`) |
| XK-1003 | the boot video player (`apps/oxos_boot_video`) |
| XK-1004 | the OXOS Loader (`apps/oxos_loader`); the kernel knows a loader by it and never starts one as its dashboard ([spec 55 §4](../spec/oxos_internal/55_oxos_loader.md)) |
| XK-1005 | Universal Trainers' menu (`kernel/extensions/oxos_trainers/app`) |
| XK-1101, XK-1102, XK-1103 | the title launcher, the XBE launcher and the disk report (`tools/`) |
| XK-1201 to XK-1207 | the test titles: conformance, controller, disk speed, gdb, image, memory, partition probe (`tests/`) |
| XK-1208 | the kernel test title (`tests/kernel_test_title`, not built with XODK) |
| XK-1209 | the USB restart test title (`tests/usb_restart_title`) |
| XK-1210 | the DVD-video test title (`tests/dvd_video_title`) |

A new XBE takes the next free number of its group.


The Boot Manager is spec 39's OXOS Setup ([spec 39](../spec/oxos_internal/39_oxos_setup.md)), grown.

[`oxos_theme/`](oxos_theme/) is not an app: it is OXOS's theme for XODK's widgets (flat surfaces in the logo's green and white on a plain background, labels in
capitals, the font XODK ships: Vegur by dot colon, CC0), a header the apps drawn with them pass to the widgets (the Boot Manager, the disk check, the Loader's problem screen, Universal
Trainers' menu).
