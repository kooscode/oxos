# modxo: a boot-debugging rig built from a Modxo modchip
An RP2040 [Modxo](https://github.com/Shalx/Modxo) on the console's LPC header, with the **oxos_debug** firmware module, gives the PC over one USB cable:
- COM1, the emulated serial port (the kernel's log in `SERIAL=1` builds);
- POST codes (port 0x80) and status lines (LPC power, reset, cycle counts);
- the power button;
- reflashing the BIOS or firmware.

## Hardware
- **Firmware:** Modxo from the `oxos` branch of [kooscode/modxo](https://github.com/kooscode/modxo) (module `modxo_modules/oxos_debug`; its README
  has the stream format). Build as Modxo (`cmake` for your board, `ninja`); flash the .uf2 with `flash_uf2.sh`.
- **Power button:** GPIO 28 (`OXOS_POWER_PIN`) → 1 kΩ → base of an NPN (e.g. 2N2222); emitter to ground, collector to the power switch's signal side. On the
  RP2040-Tiny GPIO 28 is SERIRQ: that build leaves SERIRQ out.
- **1.6 board without the transistor** (RP2040-Zero on the ModXo-RP2040-Zero PCB): build with `-DMODXO_PINOUT=rp2040_zero_1_6`, wire GPIO 9 straight to the
  power switch line (D0 stays on GPIO 6).
- **1.6 console:** no LPC header, so wire a rebuilt one. LFRAME to the Pico's LFRAME pin (GPIO 5 on the RP2040-Tiny), not to ground; two ground wires; short
  wires (long ones corrupt LPC cycles: FRAG).
- **The BIOS** goes in as its own .uf2: `flashbin_to_uf2.py` from Modxo's `tools/` (base 0x10040000).
- Python 3 with pyserial (`pip install pyserial`).

## Commands
Each Modxo is named by its Pico's USB serial number. One logger per Pico owns its serial port; the other commands talk to it (UDP from 47800). A command for a
Pico without a logger starts one in the background (its log: `console_SERIAL.txt` in `LOG_DIR`, set at the top of `console.py`).
```sh
python3 tools/modxo/console.py                                   # 5303284748C4721C   /dev/ttyACM0   logger on 47800, off
python3 tools/modxo/console.py log 5303284748C4721C --out console.txt
python3 tools/modxo/console.py on 5303284748C4721C
```

| Command | Does |
|---|---|
| `console.py` (or `list`) | the connected Modxos: serial number, port, logger, power |
| `console.py log SERIAL [--out FILE] [--raw FILE] [--no-dtr] [--gdb PORT]` | logs everything; `--raw` keeps COM1's bytes as they are; `--no-dtr` hides COM1 from the console; `--gdb PORT` is also a gdb bridge on localhost:PORT; `--dev PORT` instead of SERIAL |
| `console.py state SERIAL` | `on`, `off`, `unknown` or `no pico` |
| `console.py on` / `off SERIAL` | switch on / off (no press if it already is; a missed press is retried) |
| `console.py power SERIAL` | one press |
| `console.py cycle SERIAL [--off S]` | off, S seconds (default 8), on |
| `bootrun.py --log FILE [--runs N] ...` | boots N times: PASS / FREEZE / NOBOOT each |
| `flash_uf2.sh FILE.uf2 [PORT]` | flashes a firmware or BIOS .uf2 over USB |

Log lines:
```
20:01:10.989 post 20
20:01:13.149 uart OXOS kernel (Oct 25 2026 19:59:11): cold boot
20:01:59.471 pico 3v3=1 lreset=1 d0=0 ior=24525/03fd iow=28572/03f8 memw=4696/04000ff3 memr=235889/ffffd533 ...
```

## With netboot
Flash a netboot image once ([`tools/netboot/README.md`](../netboot/README.md)), then:
```sh
python3 tools/netboot/netboot.py serve.bin --to 192.168.1.255 &       # serve.bin: a symlink to the image
python3 tools/modxo/bootrun.py --log console.txt --runs 5 --image build/kernel/serial/bios_256k.bin --serve serve.bin
```

## Notes and troubleshooting
- **Keep a logger running:** COM1 works only while it holds DTR; without one an OXOS console fails to boot (red/green FRAG).
- **Binary COM1 output** (debugger packets) can contain the stream's markers 0xFE and 0xFC: read it from `--raw`.
- **A press ignored** while some kernels run (Microsoft's debug kernel): `on` / `off` retry once and report it.
- **`no pico`, and `lsusb` shows `2e8a:0003 Raspberry Pi RP2 Boot`:** the Pico is in BOOTSEL. Copy the firmware .uf2 to the RPI-RP2 drive (or
  `flash_uf2.sh FIRMWARE.uf2`); the BIOS bank is untouched.
- **`no logger answers`:** start `console.py log` first; only one logger can own the port.
