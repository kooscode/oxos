OXOS @VERSION@ - Open Xbox Operating System

INSTALL
1. Flash the BIOS image for your console from OXOS\bios\ to your modchip:
     1.0 - 1.4 : bios_v@VERSION@_256k.bin (256 KB bank) or bios_v@VERSION@.bin (1 MB bank)
     1.6       : bios_1.6_v@VERSION@_256k.bin (only this one works on a 1.6)
2. Copy the whole OXOS folder, as it is, with everything in it, to the console's
   C: drive, so that it becomes C:\OXOS (on an exFAT disk: /C/OXOS).
     - Easiest: hold X while the console boots, open the web address it shows
       in a browser, go to C: and upload the entire OXOS folder at once.
     - Or: start OXOS\apps\oxos_ftp.xbe and copy the folder with any FTP client.

UPDATING
Copy the OXOS folder again, but keep your own .ini files if you changed them
(C:\OXOS\oxos_settings.ini, C:\OXOS\oxos_extensions.ini,
C:\OXOS\extensions\oxos_trainers.ini, C:\OXOS\extensions\oxos_igs.ini),
and add the sections that are new in this release's copies to yours.

IN-GAME SHORTCUTS
LT + RT + BACK + BLACK in any title shows "IN GAME RESET" and resets the console.
More shortcuts (start any XBE, e.g. the FTP server on BLACK + WHITE):
C:\OXOS\extensions\oxos_igs.ini. Without the extension (safe mode, B held at
power on), hold LT + RT + BACK + BLACK for 3 seconds.

TOASTS
Each title's video mode shows for 2 seconds ("Video Mode: 720p"). Off:
show_video_mode = no under [toasts] in C:\OXOS\oxos_settings.ini.
If a title leaves the sound chip frozen, "Audio Codec Frozen - Restarting"
shows and the console restarts into the same launch, with sound.

DEBUGGING (developers)
OXOS\extensions\oxos_gdb.xos lets gdb on a PC debug titles and the kernel; it
ships off (oxos_extensions.ini, [oxos_gdb]). In its oxos_gdb.ini:
  transport = network   over the LAN, any modchip. The debugger gets its own
                        address and name (C:\OXOS\log\extensions.log shows
                        them): gdb connects to oxos-XXXXXX.local:2159. Titles
                        that use the network keep it.
  transport = serial    over the console's serial port (a Modxo), the default.
symbols\ holds each kernel's symbols for gdb (oxoskrnl.elf; symbols\1.6\ for
the 1.6 image): not for the console.

EXFAT DISKS
Titles see an exFAT disk as exFAT. For a title that only accepts FATX:
show_exfat_as_fatx = yes under [storage] in C:\OXOS\oxos_settings.ini.

More: https://github.com/kooscode/oxos
