# 19. Which dashboard starts

OXOS addition, implemented 2026-10-27 (a fixed list); since 2026-11-17 the list is the user's, in `C:\OXOS\oxos_settings.ini` (user: "default to standard
msdash, like stock does, and the oxos ini has the boot order"). Code: `kernel/src/titles/title_loader.cpp` (`titles::LaunchDashboard`), the dashboard
resolver module `kernel/modules/dashboard_resolver.cpp` (`LoadListedDashboard`, spec 43), `shared/ini_file/settings_ini.cpp` (`oxos::ini_file::FindDashboard`).

## 1. The order
Wherever the kernel starts the dashboard (no disc, the tray open, a title that failed to load, a title asking for the dashboard, spec/stock/05), it tries, and
starts the first that loads:
1. **The dashboards `[dashboard]` lists**, `dashboard_1` to `dashboard_8` in that order (a number missing is skipped), from `C:\OXOS\oxos_settings.ini`
   (exFAT disk: `/C/OXOS/oxos_settings.ini`):

   ```ini
   [dashboard]
   ; tried in this order; the first one on the disk starts
   dashboard_1 = C:\evoxdash.xbe
   dashboard_2 = C:\OXOS\apps\xodk_dash.xbe
   ```

   A path starts with a drive letter, as in the launch redirect file (spec 33 §1: C: E: F: G: X: Y: Z:, D: the DVD drive; `/` may stand for `\`; quotes
   around it are allowed); a path on another drive, or an empty one, is skipped. A key given twice: the last one counts.
2. **`C:\xboxdash.xbe`**, the Xbox dashboard, as the stock kernel starts it: also when the file or the section is missing, and in safe boot (B held at a cold
   boot, spec 34 §3.3), which reads no ini file.

A missing file fails at its open, before anything is loaded, so the next is tried. When none loads, the kernel behaves as before: on a cold boot the "No
Dashboard Found" screen (spec 32 §1; under its title `No dashboard could be loaded.` / `List one under [dashboard] in` / `C:\OXOS\oxos_settings.ini.`,
and X for the File Manager), a return to the firmware otherwise. Since 2026-11-25 every launch first checks that one is on the disk (§5),
so this is left for a dashboard that is there but does not load. The dashboard gets the same launch data page (reason and code) whichever it
is.

## 2. Reading the file
- The file is read at **every** dashboard start (a cold boot, and every quick reboot to the dashboard: a title returning to it, the boot video's end), with
  the kernel's ini reader, so a change applies at the next dashboard start. The kernel reads at most 64 KB of it.
- The lookup is the dashboard resolver, a kernel module (`kernel/modules/dashboard_resolver.cpp`, spec 43): mapped at every launch, quick reboots included,
  not resident. Without the kernel modules (no cache) only `C:\xboxdash.xbe` is tried. The `[boot_video]` part of the same file is read once at a cold boot
  by the kernel settings module (spec 38 §2).
- **Memory:** a first version kept the lookup resident and cost titles one page (test_memory 15 959, 2026-11-17, accepted by the user for the moment); as a
  kernel module it costs nothing (15 960 again).

## 3. The release's file
The release zip ships `OXOS\oxos_settings.ini` (from `kernel/settings/oxos_settings.ini`) listing `C:\evoxdash.xbe`, then `C:\OXOS\apps\xodk_dash.xbe`, the
XODK debug dash (FTP and the debugger), so a console with no other dashboard but `C:\OXOS` copied still starts something to deploy from, and the boot video
off (spec 38). The Xbox dashboard is not listed (user, 2026-12-09): on a softmodded console its exploit would start under OXOS (a BIOS loader in it replacing
OXOS); a kernel in flash still falls back to it (§1). `E:\evoxdash.xbe` and the XBL Dashboard's `C:\Dashboard\default.xbe` went with it: their owners list
them. A console whose owner keeps an older `C:\OXOS` without this file starts only `C:\xboxdash.xbe`: an EvoX or XBL Dashboard console then needs the file (or
the section) copied. Until 2026-12-09 the file listed `C:\evoxdash.xbe`, `E:\evoxdash.xbe`, `C:\xboxdash.xbe`, `C:\Dashboard\default.xbe`, then XODK
Dash.

Until 2026-11-17 that list was fixed in the kernel (EvoX first; the XBL loader added 2026-11-08 as `E:\XBLDashboard\default.xbe`, moved to `C:\Dashboard` the
same day, where the installer puts it).

## 5. A dashboard at every launch
Added 2026-11-25 (user: "EVERY boot must check dashboard as per ini file or default ms xbox dash, if not, throw error"). Before, a disk with the boot video on
and no dashboard (the `C:\OXOS` folder copied, no dashboard yet) played the video, found no dashboard at its quick reboot, returned to the firmware as a fatal
error, and the next cold boot showed "Previous Boot Failed" (error 21) and played the video again, round and round.
- **The check:** a dashboard is on the disk when one `[dashboard]` lists exists (not in safe boot, nor without the kernel modules: the dashboard resolver
  module's `LoadListedDashboard(true)` opens each path and loads nothing), or `C:\xboxdash.xbe` does (`titles::IsDashboardOnDisk`).
- **Cold boot:** checked once the splash's X (File Manager) and B (safe boot) are read, before the boot video, a disc title or the dashboard: none is the "No
  Dashboard Found" screen (error 13), X for the File Manager, as in §1. A title delivered by netboot (spec 09 §7) runs all the same: it may be what puts a
  dashboard on the disk.
- **Quick reboot:** checked before the next title is chosen. The screen is boot-only code (freed before the first title), so none is a plain restart
  (`HalReturnToFirmware(1)`, not the fatal-error return), and its cold boot shows the screen.
- **Safe boot:** only `C:\xboxdash.xbe` counts there (§1), so a console without it shows the screen at every safe boot, and X starts the File Manager.
  What that starts runs: a quick reboot in safe boot to a title skips the check, a title the launch data asks for (a launch path not yet tried) or the disc
  image the last title mounted (an ISO launcher's game). A return to the dashboard is still checked. Before 2026-11-29 the check restarted the console when
  an ISO launcher started from the File Manager quick-rebooted to its game.

## 4. Tests
`make test_dash` boots the xemu dashboard disk four times:
- as it is, no `oxos_settings.ini`: `XeImageFileName` is `C:\xboxdash.xbe`;
- with a copy of its dashboard as `C:\evoxdash.xbe` but no `[dashboard]` (`boot_test.py --dash --evox`): still `C:\xboxdash.xbe`;
- the same with `[dashboard]` listing `C:\evoxdash.xbe, C:\Dashboard\default.xbe` (`--dash-order`): `C:\evoxdash.xbe`;
- with `C:\xboxdash.xbe` moved to `C:\Dashboard\default.xbe` and the same list (`--dash --xbl --dash-order`): the missing EvoX is skipped and the XBL loader
  starts.

Host unit tests: `tests/unit/test_settings_ini.cpp` (the lookup: the shipped file, numbers outside 1-8, keys only in their section, unknown drives).
