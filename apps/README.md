# OXOS apps

OXOS's console apps: nxdk titles in `C:\OXOS\apps\` (`OXOS\apps\` in the release zip), one folder each, built with SDL3, the shared text screen
([`../tools/sdl_screen/`](../tools/sdl_screen/)) and [`../tools/nxdk_app.mk`](../tools/nxdk_app.mk).

```sh
make -C kernel apps          # every app, into build/apps/<name>/bin/default.xbe
make -C kernel oxos_ftp      # one app (oxos_ftp, oxos_boot_video)
```

| Folder | On the console | What it is |
|---|---|---|
| [`oxos_ftp/`](oxos_ftp/) | `C:\OXOS\apps\oxos_ftp.xbe` | the OXOS FTP server: the console's disks from any FTP client; on OXOS it also formats the disk (`SITE FORMAT-EXFAT`) and starts titles (`SITE LAUNCH`) |
| [`oxos_boot_video/`](oxos_boot_video/) | `C:\OXOS\apps\oxos_boot_video.xbe` | the boot video player, started by the kernel before the first title ([spec 38](../spec/oxos_internal/38_boot_video.md), [`../shared/video_player/`](../shared/video_player/)); `make -C kernel oxos_intro_video` makes OXOS's boot video |

Planned: `oxos_settings/` (OXOS Setup, [spec 39](../spec/oxos_internal/39_oxos_setup.md)).
