# netboot: boot OXOS kernels over the network
Flash a console once; then at every power-on its 2BL asks the LAN for a kernel. If `netboot.py` answers, the console boots that kernel (256 KiB, under a
second); if not, its own. No reflashing between builds (spec [oxos_internal/09](../../spec/oxos_internal/09_netboot.md)).

## 1. Flash the netboot image (once)
```sh
make -C kernel netboot          # -> build/kernel/netboot/bios_256k.bin (256 KiB) and bios.bin (1 MiB)
```
- Flash either one like any OXOS image. Its own kernel logs to the serial port (`SERIAL=1`; on the Modxo rig: `tools/modxo/console.py log`).
- The console's address is `NETBOOT_IP` (default `192.168.1.222`; UDP broadcasts, no DHCP or ARP). Another subnet:
  `rm -rf build/kernel/netboot && make -C kernel netboot NETBOOT_IP=10.0.0.222`.

## 2. Serve a kernel
```sh
make -C kernel BUILD=../build/kernel/serial SELFTEST=0 SERIAL=1 ../build/kernel/serial/bios_256k.bin
python3 tools/netboot/netboot.py build/kernel/serial/bios_256k.bin
```
Power the console on:
```
[   0.00] netboot: serving build/kernel/serial/bios_256k.bin on UDP port 5141 (replies to 255.255.255.255)
[   3.12] netboot: console 192.168.1.222 (02:58:42:4f:58:31) asks for a kernel; offering ... (CRC-32 1a2b3c4d, built ...)
[   3.46] netboot: console 192.168.1.222 downloaded 256 KiB in 0.3 s and is booting it
```
It reads the image again for each boot: leave it running, rebuild, power-cycle.

| Option | Meaning |
|---|---|
| `IMAGE` | any OXOS image: `bios_256k.bin`, or `bios.bin` (its first bank; sent whole when the kernel runs past it). Only the kernel is used: the console keeps its own 2BL and splash |
| `--to ADDR` | where replies go (default `255.255.255.255`); with several networks on the PC (Docker, VPN) the LAN's broadcast, e.g. `192.168.1.255` |
| `--out FILE` | also append the lines to FILE |
| `--once` | exit after one boot |
| `--console MAC` | answer only this console (its own MAC address, e.g. `00:0d:3a:9e:cc:b6`; repeat for several); the others boot their flash. Every console sends the same netboot MAC, so without it the first console that powers on gets the image. Needs a netboot image flashed 2026-11-29 or later; the log line of a request shows the MAC |
| `--verbose` | print every request |
| `--xemu PORT` | serve xemu instead (section 4) |
| `--title DIR` | also send a title (DIR's `default.xbe` and files): installed as `E:\NAME\NAME.xbe` and run in place of the dashboard (spec oxos_internal/09 §7). Kernel and title: at most 4 MB; a netboot image flashed 2026-10-25 or later |
| `--title-name NAME` | its folder and XBE name (default `imgtest`) |
| `--title-folder FOLDER` | install it in `E:\FOLDER\NAME\` (a served kernel from 2026-11-26 or later) |

## 3. On the console
| Front LED | Means |
|---|---|
| solid orange | the 2BL waits for the link and asks the network (up to about 6 s) |
| slow green blink | unpacking the kernel |
| fast green blink | the kernel starts; steady green once the title runs |

- No cable or no answer: it boots from flash. A bad download (CRC-32, header) too; `netboot.py` says which.
- Quick reboots keep the downloaded kernel; a power-cycle asks again.

## 4. In xemu
```sh
python3 tools/netboot/netboot.py build/kernel/serial/bios_256k.bin --xemu 9130 &
python3 tools/run.py build/kernel/netboot/bios.bin --net-udp 9130
```

## 5. A test title
```sh
make -C kernel image_test
python3 tools/netboot/netboot.py build/kernel/serial/bios_256k.bin --title build/tests/image_test_title/xbox
```
The console installs it as `E:\imgtest\imgtest.xbe` (D: is that folder) and runs it.

## Troubleshooting
- **No "asks for a kernel":** the cable; the same LAN segment (broadcasts don't cross routers); the firewall lets UDP 5141 in (`sudo ufw allow 5141/udp`).
- **"asks" but no "downloaded":** replies don't reach the console: `--to` with the LAN's broadcast address.
- **Always the flash kernel:** the flash holds no netboot image (`make -C kernel netboot`).
