OXOS @VERSION@ - Open Xbox Operating System
@BETA@BETA: a pre-release from the development branch, for trying new features
@BETA@early; it can change before the release.

INSTALL: OXOS FLASHED ON A MODCHIP
1. Flash the BIOS image from OXOS\bios\ to your modchip; one image works on every
   console, 1.0 to 1.6:
     bios_v@VERSION@_256k.bin (256 KB bank) or bios_v@VERSION@.bin (1 MB bank)
   (bios_1.6_v@VERSION@_256k.bin is the same image, kept under its old name.)
2. Copy the whole OXOS folder to C:, so it becomes C:\OXOS (exFAT: /C/OXOS):
     - hold X at boot, open the address shown in a browser, upload OXOS to C:
     - or start OXOS\apps\xodk_dash.xbe (XODK Dash) and copy it with any FTP client.

INSTALL: OXOS AS AN XBE (A SOFTMOD, OR A MODCHIP WITH ANOTHER BIOS)
No flashing: OXOS runs until the console is switched off. It needs a softmod or
BIOS that starts homebrew, and a FATX disk.
1. Copy the whole OXOS folder to C:, so it becomes C:\OXOS (FTP).
2. Edit C:\OXOS\oxos_settings.ini to match your boot preferences: [dashboard]
   (the dashboards OXOS starts) and [kernel_from_disk] (the OXOS image it boots).
3. Start C:\OXOS\bios\oxos_v@VERSION@.xbe from your dashboard, or make your
   softmod start it. Hold X or B during the OXOS splash as usual; the OXOS Boot
   Manager's Live Update installs new releases (Kernel From Disk boots them).

UPDATING
Copy the OXOS folder again, but keep the .ini files you changed:
oxos_settings.ini, oxos_extensions.ini, extensions\oxos_trainers.ini,
extensions\oxos_igs.ini; add this release's new sections to them.

IN-GAME SHORTCUTS
- LT + RT + BACK + BLACK: reset ("IN GAME RESET").
- Your own shortcuts to start any XBE: C:\OXOS\extensions\oxos_igs.ini.
- Safe mode (B held at power on): hold LT + RT + BACK + BLACK for 3 seconds.

TOASTS
- "Video Mode: 720p" for 2 seconds at each title; off: show_video_mode = no
  under [toasts] in C:\OXOS\oxos_settings.ini.
- "Audio Codec Frozen - Restarting": a title froze the sound chip; the console
  restarts into the same launch, with sound.

DEBUGGING (developers)
gdb on a PC debugs titles and the kernel (OXOS\extensions\oxos_gdb.xos).
1. Turn it on: enabled = yes under [oxos_gdb] in C:\OXOS\oxos_extensions.ini
   (settings: C:\OXOS\extensions\oxos_gdb.ini).
2. Start any title.
3. Connect, over the network (any modchip; titles keep their network):
     gdb-multiarch -ex "target extended-remote oxos-gdb.local:2159"
   or over the serial port (a Modxo, its logger running as
   tools/modxo/console.py log SERIAL --gdb 2159):
     gdb-multiarch -ex "target extended-remote localhost:2159"
The debugger's IP: C:\OXOS\log\extensions.log (logging_enabled = yes), or the
serial log (gdb: NAME.local at ADDRESS) of a serial debug BIOS.

In gdb: Ctrl-C stops the title, "continue" resumes it, "monitor launch PATH"
starts an XBE. The kernel's names: OXOS\bios\debugger_symbols\, one file per
BIOS image:
  gdb-multiarch OXOS/bios/debugger_symbols/oxoskrnl_v@VERSION@.elf -ex "..."
The extensions' names come from their .xos files: in gdb,
  set solib-search-path OXOS/extensions
VS Code and more: kernel/README.md, "Debugging with gdb or VS Code".

CRASH DUMPS (for bug reports)
With save_crash_dump = yes in C:\OXOS\extensions\oxos_gdb.ini (and oxos_gdb
on), a crash saves the console's memory to C:\OXOS\crash\ (wait for "SAFE TO
POWER OFF"). Next start: "Crash Dump Available!". Zip the dump,
oxos_crash_dump_DATE_TIME.crash (the crash's date and time, UTC; 64 MB
zips to about 12 MB), and attach it to a GitHub issue.

EXFAT DISKS
Titles see an exFAT disk as exFAT; for one that needs FATX:
show_exfat_as_fatx = yes under [storage] in C:\OXOS\oxos_settings.ini.

More: https://github.com/kooscode/oxos
