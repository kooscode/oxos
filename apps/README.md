# OXOS apps

OXOS's console apps: `C:\OXOS\apps\`, one folder per app, built with [XODK](https://github.com/kooscode/xodk) 
through [`../tools/xodk_app.mk`](../tools/xodk_app.mk) (SDL3 and the shared text screen,
[`../tools/sdl_screen/`](../tools/sdl_screen/), included).

```sh
make -C kernel apps              # every app: the boot video player into build/apps/oxos_boot_video/xbox/default.xbe, the Boot Manager, the Loader, XODK Dash
make -C kernel oxos_boot_video   # one app
make -C kernel xodk_dash         # XODK Dash from the pinned XODK download, as a title folder: build/apps/xodk_dash/
```

| Folder | On the console | What it is |
|---|---|---|
| [`oxos_boot_video/`](oxos_boot_video/) | `C:\OXOS\apps\oxos_boot_video.xbe` | the boot video player, started by the kernel before the first title ([spec 38](../spec/oxos_internal/38_boot_video.md)); `make -C kernel oxos_intro_video` makes OXOS's boot video |
| [`oxos_boot_manager/`](oxos_boot_manager/) | `C:\OXOS\apps\oxos_boot_manager.xbe` | the OXOS Boot Manager: the kernel that boots (Kernel From Disk), OXOS's settings and extensions, in XODK Dash's look; safe mode (B at power-on) starts it ([spec 54 §12](../spec/oxos_internal/54_kernel_from_disk.md)). |
| [`oxos_loader/`](oxos_loader/) | `C:\OXOS\bios\oxos_vX.Y.Z.xbe` (a copy anywhere works too) | the OXOS Loader: OXOS on a console without OXOS in its flash (a softmodded one, or to try it without flashing), the release's image built in, with Kernel From Disk's code (`shared/kernel_handover`); its kernel then acts as a kernel in flash ([spec 55](../spec/oxos_internal/55_oxos_loader.md)) |
| (XODK's) | `C:\OXOS\apps\xodk_dash.xbe` | XODK Dash: the FTP server (`SITE LAUNCH`, `SITE REBOOT`, on OXOS `SITE FORMAT-EXFAT`) and debug dashboard, XODK's own program, shipped unchanged; `netboot.py IMAGE --title build/apps/xodk_dash --title-name xodk_dash` runs it |

The Boot Manager is spec 39's OXOS Setup ([spec 39](../spec/oxos_internal/39_oxos_setup.md)), grown.
