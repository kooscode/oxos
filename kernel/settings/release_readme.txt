OXOS @VERSION@ - Open Xbox Operating System
@BETA@BETA: a pre-release from the development branch, for trying new features
@BETA@early; it can change before the release.

Discord server (OXOS and XODK): https://discord.gg/8zApSbvTpZ

FLASH TO A MODCHIP
1. Flash OXOS\bios\bios_v@VERSION@_256k.bin (or the 1 MB bios_v@VERSION@.bin):
   every console, 1.0 to 1.6.
2. Copy the OXOS folder to C:, so it becomes C:\OXOS (exFAT: /C/OXOS):
     - hold X at boot, open the address shown in a browser, upload OXOS to C:
     - or start OXOS\apps\xodk_dash.xbe (XODK Dash) and copy it with any FTP client.

MODCHIP WITH ANY BIOS, OR SOFTMOD
1. Copy the OXOS folder to C:, so it becomes C:\OXOS (FTP).
2. Set your dashboards and boot preferences in C:\OXOS\oxos_settings.ini.
3. Launch oxos_v@VERSION@.xbe from C:\OXOS\bios (or copy and launch it from
   anywhere).

UPDATING
- Live Update: hold B while booting for SAFE MODE and use the OXOS Boot
  Manager's UPDATE tab. Your settings are kept.
- By hand: copy the OXOS folder to C:, keeping your own settings where needed,
  then flash the new BIOS image or launch the new oxos_v@VERSION@.xbe.

IN-GAME SHORTCUTS
- LT + RT + BACK + BLACK: reset ("IN GAME RESET").
- LT + RT + START + WHITE: a 480p game in 720p, and back.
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

480P AND 720P (HD cables)
Under [compatibility] in C:\OXOS\oxos_settings.ini:
- force_480p = no: 480i games stay in 480i.
- upscale_480p_to_720p: 480p games start in 720p.

EXFAT DISKS
Titles see an exFAT disk as exFAT; for one that needs FATX:
show_exfat_as_fatx = yes under [compatibility] in
C:\OXOS\oxos_settings.ini.

More: https://github.com/kooscode/oxos
