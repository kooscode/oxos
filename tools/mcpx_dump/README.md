# mcpx_dump: read your Xbox's MCPX boot ROM over the network
xemu needs the console's 512-byte MCPX boot ROM to run Microsoft BIOS images, and it has to come from your own console. This gets it out with a modchip and a
network cable (spec [oxos_internal/12](../../spec/oxos_internal/12_mcpx_dump.md)).

| Console | MCPX | Works |
|---|---|---|
| 1.0 | 1.0 | yes (RC4 attack) |
| 1.1–1.5 | 1.1 | yes (TEA attack) |
| 1.6 | 1.6 (Xyclops) | no |
| debug kit | X2 | nothing to dump (no boot ROM) |

## You need
- A modchip that takes a 256 KiB image (Aladdin, Xenium, Modxo, ...).
- Your own retail BIOS for that MCPX, any size: a 5xxx one (e.g. 5838) for MCPX 1.1, a 4xxx one for 1.0.
- A PC with Python 3 on the same network segment (a cable or switch, no router between).
- OXOS's build tools ([`kernel/README.md`](../../kernel/README.md), "Setting up").

## Steps
1. The payload: `make -C kernel mcpx_dump` (→ `build/kernel/mcpx_dump/bios_256k.bin`).
2. The flash image: `python3 tools/mcpx_dump/mcpx_dump.py build --mcpx 1.1 --bios my-5838.bin --out mcpx_dump.bin`
3. Flash `mcpx_dump.bin` like any 256 KiB BIOS.
4. On the PC: `python3 tools/mcpx_dump/mcpx_dump.py receive --bios my-5838.bin`
5. Network cable in, power on. Within seconds:
   ```
   dump from 192.168.1.222: MCPX 1.1, md5 ..., sha1 ...
   saved mcpx_1.1.bin
   ```
   The console then boots on (the image's OXOS kernel, or one `netboot.py` serves).
6. Flash your normal BIOS back.

The receiver saves only a good dump: it starts `33 C0`, ends `B0 02 EE`, and (with `--bios`) matches the BIOS's loader. A bad one is skipped and the next of
the console's three copies awaited (`--keep-bad` saves it anyway).

## Options
| Command | Option | Meaning |
|---|---|---|
| `build` | `--mcpx 1.0` / `1.1` | the console's MCPX |
| | `--bios FILE` | your retail BIOS |
| | `--payload FILE` | the payload (default `build/kernel/mcpx_dump/bios_256k.bin`) |
| | `--out FILE` | the image to flash |
| `receive` | `--bios FILE` | check the dump against that BIOS |
| | `--out FILE` | file name (default `mcpx_1.0.bin` / `mcpx_1.1.bin`) |
| | `--xemu PORT` | from xemu started with `tools/run.py IMAGE --mcpx-rom ROM --net-udp PORT` |
| | `--keep-bad` | save a dump that fails the checks |

## Troubleshooting
- **Nothing arrives:** check the cable; let UDP 5141 in (`sudo ufw allow 5141/udp`); don't run `netboot.py` at the same time (same port); with several
  networks on the PC, the broadcasts may arrive on another one.
- **"does not start with 33 C0":** the ROM was already hidden: the image is for the other MCPX, or the console booted something else.
- **Resets or red/green blinking:** the image or the retail BIOS is for the other MCPX.
- **In xemu:** only the 1.0 path (with `mcpx_1.0.bin`), and `--encoder conexant` (the 4xxx X-codes expect it).

## Credits
The attacks are [XboxDev/mcpx-tools](https://github.com/XboxDev/mcpx-tools)' (`mcpx-attack`); this is an independent implementation. Background:
[xboxdevwiki: Exploits](https://xboxdevwiki.net/Exploits). The ROM is Microsoft code: keep your copy to yourself.
