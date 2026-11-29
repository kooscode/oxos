# oxos_ftp: the OXOS FTP server

An FTP server for the console's hard disk, as an nxdk title. Copy files to and from the console and organise them (make folders, move, rename, delete) from any
FTP client: FileZilla, WinSCP, lftp, curl, Windows Explorer, Python's `ftplib`. It runs on OXOS and, as a plain nxdk title, on other kernels.

```
make -C kernel oxos_ftp                      # -> build/apps/oxos_ftp/bin/default.xbe and oxos_ftp.iso

# On a console with an OXOS netboot image: the kernel and the server in one go (the server runs from E:\ftp\)
python3 tools/netboot/netboot.py build/kernel/serial/bios_256k.bin --title build/apps/oxos_ftp/bin --title-name ftp

# Or copy bin/default.xbe to the disk and start it from a dashboard, or burn / mount oxos_ftp.iso.
```

The screen shows the address, e.g. `ftp://192.168.1.182/`. With a `SERIAL=1` kernel the address and every change (upload, folder, move, delete) are also on the
debug serial port. Log in with any user name and password.

| Path | Drive |
|---|---|
| `/` | the drives that exist: C, E, F, G, X, Y, Z |
| `/F/games/Halo` | `F:\games\Halo` (`\Device\Harddisk0\Partition6\games\Halo`) |

## What it does
- **Commands:** USER PASS SYST FEAT OPTS PWD CWD CDUP TYPE MODE STRU PASV EPSV PORT LIST NLST MLSD MLST RETR STOR APPE REST SIZE MDTM DELE MKD RMD RNFR RNTO
  NOOP ABOR QUIT, ALLO, SITE (below). Transfers are always binary. Up to 8 clients at once.
- **Speed on screen:** while files move, the top right shows `UL: 11.8 MB/s / ETA: 00:00:38` and `DL: 10.7 MB/s / ETA: 00:00:45` (once a
  second), filled from the left as the files progress. The progress and the time left need the file's size: a download's is known; an upload's when the
  client sends it first with `ALLO <bytes>` (FileZilla, lftp, Python's `ftplib`: `ftp.sendcmd(f"ALLO {size}")`); without it only the speed shows.
- **Speed:** the disk reads and writes run in threads of their own, overlapped with the network, so transfers run near the network's speed: on a
  console's 100 Mbit port, uploads 11.8 MB/s and downloads 10.7 MB/s (2026-11-24, an 800 MB disc image).
- **Moving:** RNTO to a path in another folder moves the file or folder there (same drive only; the kernel opens the target folder as the reference kernel
  does). Moving between drives is refused; copy and delete instead.
- **Big images:** on exFAT, files of 4 GB or more upload in one piece ([`spec/oxos_internal/07_exfat_driver.md`](../../spec/oxos_internal/07_exfat_driver.md)).
  A FATX drive stops at 4 GB: split images for it (`tools/oxos_isonator --split`).
- **SITE REBOOT** restarts the console (cold); **SITE POWEROFF** turns it off. In a client: `curl ftp://ADDR/ -Q 'SITE POWEROFF'`.
- **SITE LAUNCH PATH** starts a title, as a dashboard does (launch data page and a quick reboot), so a title can be copied over and started without touching the
  console. PATH is an `.xbe`, or a folder whose `default.xbe` is started (an ISO's folder holding the ISO launcher as `default.xbe` starts the ISO); absolute,
  or relative to the current folder. The server answers `200 Launching ...` and then stops, with the title: `curl ftp://ADDR/ -Q 'SITE LAUNCH
  /F/Applications/demo'`.
- **Discovery** (2026-11-28): a datagram `OXOS?` to UDP port 2161 (a broadcast) gets `oxos_ftp MAC IP` back, so a PC finds the FTP server of a console it
  knows by its network debugger's MAC address (the console's with bit 0 of the last byte set): `tools/oxos_deploy.py` (spec/oxos_internal/52 §7).
- **SITE FORMAT-EXFAT YES** (OXOS only) turns the hard disk into one exFAT volume with the folders C E F X Y Z (and C\OXOS), erasing everything on it (FATX,
  NTFS, anything). The server keeps its own XBE and starts again from the new disk, so you can start copying right away: `curl ftp://ADDR/ -Q 'SITE FORMAT-EXFAT
  YES'`. Without `YES` it only says what it would do. ([`spec/oxos_internal/30`](../../spec/oxos_internal/30_disk_format.md))
- **SITE DELETE-ALL-PARTITIONS YES [SECONDS]** (OXOS only) deletes every partition and reboots; OXOS finds a blank disk at the next boot and formats it as exFAT
  itself, after a countdown of SECONDS (default 0: at once). With netboot, the server is installed and started again.
- The screen shows every command as it arrives, what it did (listed, sent, stored, moved, deleted, ...), and every refused or failed command with its reply.
- **BACK** on any controller restarts the console as SITE REBOOT does (a netbooted console then starts what the PC serves, e.g. the title launcher).
- **Network:** DHCP; with no answer in 30 s the fixed address 192.168.1.222/24 (the netboot BIOS's address for the console). Passive data ports are 49152-65535
  (open them in a firewall between the PC and the console). Writes go straight to the disk, so the console can be switched off as soon as a transfer has
  finished.
- **xemu:** `tools/run.py BIOS --iso build/apps/oxos_ftp/oxos_ftp.iso --net-forward 2121:21`, then active mode with the address the console sees the PC at:
  `curl -P 10.0.2.2 ftp://127.0.0.1:2121/` (passive ports are picked at random, so they cannot be forwarded).
