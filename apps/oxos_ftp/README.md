# oxos_ftp: the OXOS FTP server

An FTP server for the console's hard disk (an nxdk title): copy, move, rename and delete files from any FTP client (FileZilla, WinSCP, lftp, curl, Windows
Explorer, Python's `ftplib`). It runs on OXOS and, as a plain nxdk title, on other kernels.

## Start it
```
make -C kernel oxos_ftp                      # -> build/apps/oxos_ftp/bin/default.xbe and oxos_ftp.iso

# A console with an OXOS netboot image: the kernel and the server in one go (the server runs from E:\ftp\)
python3 tools/netboot/netboot.py build/kernel/serial/bios_256k.bin --title build/apps/oxos_ftp/bin --title-name ftp
```
Or copy `bin/default.xbe` to the disk and start it from a dashboard, or burn or mount `oxos_ftp.iso`.

- The screen shows its address (`ftp://192.168.1.182/`); log in with any user name and password.
- DHCP; with no answer in 30 s, 192.168.1.222/24. Passive data ports: 49152–65535.
- **BACK** on any controller restarts the console.
- **xemu:** `tools/run.py BIOS --iso build/apps/oxos_ftp/oxos_ftp.iso --net-forward 2121:21`, then active mode: `curl -P 10.0.2.2 ftp://127.0.0.1:2121/`.

| Path | Drive |
|---|---|
| `/` | the drives that exist: C, E, F, G, X, Y, Z |
| `/F/games/Halo` | `F:\games\Halo` |

## Commands
| Command | Does |
|---|---|
| `SITE LAUNCH PATH` | starts an `.xbe`, or a folder's `default.xbe` (an ISO launcher starts its ISO): `curl ftp://ADDR/ -Q 'SITE LAUNCH /F/Applications/demo'` |
| `SITE REBOOT`, `SITE POWEROFF` | restarts (cold) or switches off the console |
| `SITE FORMAT-EXFAT YES` | OXOS only: the disk becomes one exFAT volume (C E F X Y Z, `C\OXOS`), **erasing everything**; the server starts again from it. Without `YES` it only says what it would do (spec [oxos/30](../../spec/oxos_internal/30_disk_format.md)) |
| `SITE DELETE-ALL-PARTITIONS YES [SECONDS]` | OXOS only: deletes every partition and reboots; OXOS formats the blank disk as exFAT after SECONDS (default 0) |
| `ALLO <bytes>` before `STOR` | gives an upload's size, for its progress and time left on screen |

Also: USER PASS SYST FEAT OPTS PWD CWD CDUP TYPE MODE STRU PASV EPSV PORT LIST NLST MLSD MLST RETR STOR APPE REST SIZE MDTM DELE MKD RMD RNFR RNTO NOOP ABOR
QUIT. Always binary; up to 8 clients.

## Good to know
- **Speed:** about 11.8 MB/s up and 10.7 MB/s down on the console's 100 Mbit port; the top right shows speed, progress and time left.
- **Moving** (RNTO to another folder) works within a drive only; between drives, copy and delete.
- **Files of 4 GB and more:** fine on exFAT; a FATX drive stops at 4 GB (split images: `tools/oxos_isonator --split`).
- **Discovery:** `OXOS?` to UDP port 2161 (a broadcast) answers `oxos_ftp MAC IP`; `tools/oxos_deploy.py` uses it (spec oxos/52 §7).
- Writes go straight to the disk: the console can be switched off as soon as a transfer ends.
- The screen (and a `SERIAL=1` kernel's serial port) shows every command and what it did.
