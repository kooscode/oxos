# 28. The 1.6 console: bring-up status

OXOS addition. Started 2026-11-07 on a 1.6 console (NV2A revision D3, MCPX D5, Xcalibur encoder) with an RP2040 Modxo on a rebuilt LPC header (LFRAME on the
Pico's GPIO 5, two grounds, short wires: longer wires gave corrupted LPC cycles and FRAG). Images: since 2026-12-08 one image for 1.0-1.6 (§5); `make bios
MCPX16=1` still builds the earlier 1.6-only image.

## 1. Status (2026-11-07)
The 1.6 boots OXOS to the dashboard from OXOS's own code, 3 of 3 cold boots (POST 0x20 → 0x32 → 0x23 → 0x21 → 0x22, then the kernel to idle 0x30):
- **X-codes:** `kernel/boot/xcodes_1_6.inc`, written from spec/stock/24 on the layout of Cromwell's table. The 1.0-1.5 images keep Cromwell's `Xcodes.h`
  unchanged. The program, with its write checks, is 406 X-codes and ends at 0xEC6. The pad table (header 0x7C) is at 0xECB: since 2026-11-20 only the
  5838 breakpoints, 0xECB-0xED6 (spec 15 §2).
- **2BL:** the EEPROM pad calibration (spec/stock/21 §3.7); the X-code check list and the memory interface repair hold the 1.6 values (0x10D4 0x0F included,
  0x10B8 left alone).
- **Checks:**
  - A scratch X-code simulator gives the same final register values as the 5838 program for this console's EEPROM bytes and for 300 random ones, with the same
    register write order. The differences: the memory test (start.S makes it), the overflow-trick jump, and the lane masks.
  - On the console, the 2BL's snapshot of the memory set-up (serial builds, at physical 0x2800; read at the GDB kernel's boot stop) reads the same as with
    the 5838 X-codes, register for register, except the lane masks.

## 2. Measured on this console
- EEPROM 0xC0-0xC3: 0x68, 0xAA, 0xDD, 0x42. So 0x1214 = 0x68686868, 0x122C = 0xAAAAAAAA, 0x10B8 = 0xDDDD0000, strap 0x801D4401 (bits 18 and 19 set).
- Memory test: large mask 0x0F, faulty mask 0xF0 → the third row of spec/stock/24 §4.3 (0x100200 0x03070003, 0x100204 0x11448000, 64 MB), the same result as on
  1.0-1.5. With the 5838 X-codes, OXOS's start.S then tests again (the geometry is still 0x11448000) and comes to the same result.
- PFB 0x1002C4 and 0x1002CC read back 0x00100042 after a write of 0x00100000, with the 5838 X-codes and with OXOS's.
- **The SMC report is required:** without the writes of SMC registers 0x13 and 0x12 (spec/stock/24 §4.4) the console resets about 0.4 s after power-on, every
  time (the 2BL had reached POST 0x23). OXOS sends Cromwell's fixed values 0x0F and 0xF0 from the X-codes (the memory test comes later, in start.S); they equal
  this console's result.
- Before (Cromwell's 1.6 values): the RAM was unreliable (POST 0xE1, or the kernel stopping in HAL phase 0), because Cromwell's table sets the memory up as on
  1.0-1.5. Writing the 1.6 interface values from the 2BL on top of it made it worse (the 2BL hung): they belong with the rest of the X-code set-up.

## 3. Open
- 2026-11-29: the stops right after the pad calibration (POST 0x32) ended with a settle time after the pad stores (spec 15 §6). 2026-12-10: 300 cold boots
  without it did not stop either; why the 2BL of 2026-11-29 needed it is open (spec 15 §6, §8).
- §4 rows not done yet: G7/B5 (real lane masks to the SMC instead of the fixed values), H3 (the 1.6 power-on value of 0x10B0), K1 (kernel flag 0x10 on a 1.6),
  B3 (128 MB MTRR), the cold/warm boot loop of spec 27 §3 on the 1.6.
- The check list's masks for PCI 0:1:0 0x04 (reads 0x000F, written 3) and 1:0:0 0x14 (reads 0xF0000008, bit 3 is the prefetchable flag) report two settings as
  "differ" on every boot.

## 4. Gap list (2026-11-07)
Spec/stock/24 (the retail 1.6 path) compared with OXOS's code: `kernel/boot/xcodes.S` (MCPXREVD5 = Cromwell's boot_rom/Xcodes.h), `tools/harden_xcodes.py`,
`kernel/boot/start.S`, `kernel/boot/bl.cpp` (including the uncommitted 1.6 repair table), `kernel/src/hardware/`, `kernel/src/memory/init.cpp`. Each row: what
OXOS must do, where, and how the hardware side can check it. "Snapshot" = the start.S entry snapshot (spec 27 §4, physical 0x2340), extended as listed
in G0.

### 4.1 X-codes (`kernel/boot/xcodes.S`, MCPXREVD5)
| # | Gap | What OXOS must do | Check |
|---|---|---|---|
| G1 | The program is Cromwell's 1.0-1.5 set-up with one 1.6 value (0x10B0) | An own 1.6 program written from spec 24 §2-§4, in that order: bridge and SMBus set-up first (§2.2), 0x10B0/0x10CC, the EEPROM loop, the rest of the interface, DRAM controller, SMC version check, GPU clock, PBUS defaults, DRAM initialisation, chipset, memory test, size decision, SMC report, final BARs | Snapshot equals the reference snapshot taken with the 5838 bytes (G0) |
| G2 | No EEPROM parameters | Read EEPROM 0xC3, 0xC2, 0xC1, 0xC0 (byte reads, SMBus 0xA9) and apply spec 24 §3.3: strap 0x101000 (mask 0xE1F3FFFF, OR 0x80000000 and the 0xC3 bits), 0x10B8 = b·0x01010000, 0x122C and 0x1214 = b·0x01010101; strap and 0x10B8 before 0x10D4-0x10E8, 0x122C/0x1214 before the DRAM initialisation | Log EEPROM 0xC0-0xC3 (2BL or kernel) and 0x101000, 0x10B8; 0x122C/0x1214 read at 2BL entry, **before** the pad calibration |
| G3 | Interface and PBUS values differ | 0x10D4 0x0F, 0x10BC 0x5860, 0x10C4 0xAAAA0000, 0x10C8 0x7D67, 0x10DC 0, 0x10E8 0x04000000, 0x1210 0, 0x1218 0, 0x1250 0x5474, 0x1002C4/0x1002CC 0x00100000, host 0:0:3 0x344 0 and 0x35C 0 (spec 24 §7) | Snapshot / XCHK record (B2) |
| G4 | SMBus enabled after the memory interface; encoder writes for Conexant, Focus and Xcalibur | Enable the SMBus (0:1:1 0x04/0x14/0x18, I/O 0xC200) before 0x10B0; no encoder traffic in the 1.6 program (spec 24 §2.2, §6.3) | Modxo LPC log: no SMBus 0x8A/0xD4/0xE0 cycles before the kernel |
| G5 | No SMC version check | SMC 0x01 ← 0, read 0x01; not 'P' → 0:0:3 0x6C ← 0x01000000 (spec 24 §2.5) | Log the byte read (expected 'P') |
| G6 | PM base | Write 0:1:0 0x84 ← 0x8001 (retail 1.6). The extra 0x10 write Cromwell makes is harmless | — |
| G7 | No memory test in the X-codes (start.S does it) | Either the retail test and decision in the X-codes (spec 24 §4) with the SMC report (0x13 large, 0x12 faulty), or keep start.S's (same rule, spec 22 §6.3) and send the report from the 2BL. The X-codes must then leave 0x100204 = 0x11448000 so start.S runs it | Serial `ram:` line: 0x100200, 0x100204, host 0x84; log both masks |
| G8 | Overflow-trick jump | Keep the two writes (0 ← 0xFC1000B8, 4 ← 0x90E0FFFF) after the DRAM initialisation and after the last 0x100200/0x100204 write, i.e. after the size decision when the X-codes make it, then exit 0x806 (spec 24 §1.4, §2.11) | POST 0x20 (2BL reached) on every boot |
| G9 | Layout | The program plus the pad table must fit below 0x1000: header 0x7C names the table (0xDC0 in 5838; the temporary image moved it to 0xE00). Byte 0x78 (0x16CE0090) stays: the retail kernel reads it (spec 24 §6.1) | mkbios.py / build check that the program ends below the table |

### 4.2 Write checks (`tools/harden_xcodes.py`, spec 27)
| # | Gap | What OXOS must do | Check |
|---|---|---|---|
| H1 | LIMIT is 0xC90 for both banks | Use the table offset of the image (0x7C) as the limit | Build fails if the program would overlap the table |
| H2 | Space | A 5838-shaped program is 376 ops (+2 pokes, ends near 0xDCA); one retry on 17 registers adds 68 ops and passes 0x1000. Options: the memory test in start.S (saves about 130 ops), drop the retail no-ops (4 ops) | Build output: end offset |
| H3 | The GPU wait uses the 1.0-1.5 value of 0x10B0 | For MCPXREVD5 wait for 0x01000010 (the 1.6 power-on value of 0x10B0 is not measured; only the written value ends the wait, spec 27 §2) | XCHK record at 2BL entry |
| H4 | Only plain writes (op 0x03) are checked | The EEPROM-derived writes (op 0x07: strap, 0x10B8, 0x122C, 0x1214) need their own read-back check written into the program, or none. 0x1248 is scratch during the EEPROM loop: never check it there | Snapshot |
| H5 | Jumps | The 1.6 loop jumps backwards and into the middle of the program (spec 24 §2.1); the tool already re-targets every jump, keep it so | Emulator run of the hardened bank (same writes as before hardening) |

### 4.3 2BL (`kernel/boot/start.S`, `kernel/boot/bl.cpp`)
| # | Gap | What OXOS must do | Check |
|---|---|---|---|
| B1 | 1.6 repair table (uncommitted) lacks 0x10D4 and 0x10B8 | If a repair stays: 0x10B0, 0x10CC, 0x10B8 (the value read at 2BL entry, or EEPROM 0xC2), 0x10D4 0x0F, 0x10B4, 0x10BC, 0x10C4, 0x10C8, 0x10D8, 0x10DC, 0x10E8 in that order (spec 24 §5.3). The retail 2BL repairs nothing: once G1 and the write checks hold, the 1.6 repair can go | XCHK at 0x2600 empty |
| B2 | `BlXcodeValues` holds Cromwell's values | A 1.6 list (spec 24 §7, 5838 column; EEPROM-derived registers left out or compared with the logged EEPROM bytes) | XCHK record lists only real losses |
| B3 | MTRR range 0 is 64 MB | 5838's 2BL makes it 128 MB (spec 24 §5.3); matters only on 128 MB consoles | Done in the kernel instead: widened at a cold boot when the RAM is 128 MB (spec/stock/09 §10) |
| B4 | Pad method choice | The 1.6 image always uses the EEPROM method, as the 5838 2BL does (since 2026-11-20 chosen by the image, spec 15 §1; before, by the NV2A revision, which also chose it on this console) | POST 0x32 |
| B5 | SMC 0x13/0x12 | If the memory test stays in start.S: send the two masks to the SMC from the 2BL (retail sends them from the X-codes; Cromwell sends 0x0F/0xF0) | — (nothing reads them back; spec 24 §8) |

### 4.4 Kernel (`kernel/src/hardware/chipset/init.cpp`, `video.cpp`, `memory/init.cpp`)
| # | Gap | What OXOS must do | Check |
|---|---|---|---|
| K1 | Flags on a 1.6 | The retail kernel sets 0x10 when flash byte 0x78 ≥ 0x80 and 0x400 when it is 0x90; OXOS tests == 0x80 and probes the encoder, so a 1.6 gets 0x440, not 0x450. Set 0x10 together with 0x400 (or apply the 5838 byte rule; the MCPX16 image has 0x90 at 0x78) | Log XboxHardwareInfo.Flags: 0x450 |
| K2 | Nothing else is 1.6-specific | HAL phase 0, PCI, MmInit and SMC need no 1.6 change (spec 24 §6.1-6.2). The stop between the PIT and the PCI set-up seen with Cromwell's X-codes is a RAM symptom, not a missing step | — |
| K3 | memory::InitMemoryManager fallback (0x100200 bit 8, host 0x84) | Keep; with retail sizing it changes nothing (0x11338000 is excluded; the mixed row has bit 8 clear) | Serial `ram:` line before/after equal |
| K4 | Encoder detection by probe | Keep (OXOS's image is not the retail one); the retail kernel sends nothing to the Xcalibur before the first mode set either (spec 24 §6.3) | Serial `av:` line: encoder 0xE0 |

### 4.5 Implementation plan (in order)
1. **Replace the 5838 X-code bytes with OXOS's own 1.6 program** (G1-G6, G8, G9), written in `kernel/boot/xcodes.S` for MCPXREVD5 from spec 24 (the Cromwell
   include stays for 1.0-1.5). Keep the memory test where it is easiest to fit (G7, H2) and the overflow-trick jump to 0xFFFC1000 before the exit. Before
   switching, take the reference snapshot with the current temporary image (G0 below); after, the same snapshot must match it register for register, and the
   console must reach the dashboard on 3 of 3 cold boots (POST 0x20 → 0x32 → 0x23 → 0x21 → 0x22). Then delete the scratch `swap_xcodes.py` from the build flow.
2. Write checks for the 1.6 program (H1-H5), then the cold/warm boot loop of spec 27 §3 on the 1.6.
3. 2BL: the 1.6 X-code check list (B2), then the repair table (B1: complete it, or drop it if the loop of step 2 shows no losses), and the SMC report if the
   test stays in start.S (B5).
4. Kernel flag 0x10 on a 1.6 (K1).
5. Optional: 128 MB MTRR (B3). Done in the kernel (spec/stock/09 §10).
6. Done 2026-12-08: one image for 1.0-1.6 (§5), the X-codes and the 2BL detecting a 1.6 at run time, by its GPU's revision, instead of the MCPX16 build
   switch.

G0 (reference snapshot, for step 1): extend the serial build's entry snapshot with 0x101000, 0x10B8, 0x10D4, 0x10C4, 0x10C8, 0x10DC, 0x1210, 0x1214, 0x1218,
0x122C, 0x1250, 0x1002C4, 0x100204, host 0x84, 0:0:3 0x344/0x35C, PCI 0:2:0 and 0:3:0 0x3C (the masks); and log EEPROM 0xC0-0xC3 and PCI 0:1:0 0x08 from the
kernel. Record it with the 5838 bytes.

## 5. One image for 1.0-1.6 (2026-12-08)
Every image (`UNIVERSAL=1`, the default; `MCPX16=1` builds the older 1.6-only image) carries both X-code programs, and the X-codes and the 2BL choose at run
time. The kernel was always the same for both.

### 5.1 How a 1.6 is told apart
| Where | Test | Why this one |
|---|---|---|
| X-codes (boot ROM) | the GPU's revision, PMC boot ID (NV2A 0x000000) low byte, after the GPU's registers are mapped at 0x0F000000: 0xDx is the 1.6's NV2A (0xD3 on this console), any other a 1.0-1.5 console (0xA3 on the 1.4 and the 1.0 debug kit, below) | no SMBus traffic: the SMC of early consoles resets the console when the first SMBus transfer it sees is not to the video encoder (Cromwell's note at its Conexant writes) |
| 2BL | the same register, read at its start | the same answer as the X-codes, before the SMC's challenge is answered, without SMBus traffic |
| Our reset code (no boot ROM: MCPX X2 debug kits) | none: Cromwell's program, as in a 1.0-1.5 image | debug kits are never 1.6 (below) |
Measured here (2026-12-08, the kernel's XboxHardwareInfo read through the debugger):
| Console | NV2A PMC boot ID | MCPX PCI revision |
|---|---|---|
| 1.6 | 0xD3 | 0xD5 |
| 1.4 | 0xA3 | 0xD4 |
| 1.0 debug kit | 0xA3 | 0xB2 |
The retail references agree on the GPU: the 1.6 is "NV2A revision D3 or later" (spec stock/24), the 1.6 values are those for NV2A D3 and later (spec
stock/22 §6), and the 1.0-1.5 X-codes test only for revision A1 (spec stock/22 §6). The MCPX revision would separate these three too (0xD5 only on the 1.6)
but is not tied to the 1.6's memory set-up in any reference. EvoX M8+ reads the Xcalibur (SMBus slave 0x70) first instead (spec stock/22 §6).

### 5.2 The bank
| Offset | What |
|---|---|
| 0x0000-0x007F | the header: the 1.0-1.5 values (the four words 0x1C-0x2B, 0x78 0x12D10070, 0x7C 0xC90), which the 1.6 boots with too (§5.5, §5.6) |
| 0x0080 | Cromwell's first 15 X-codes (power management, AGP bridge, the GPU's registers), the revision test; a 1.0-1.5 console goes on at Cromwell's 16th X-code, so each of its writes is made once |
| 0x012B (`XK_RESET_XCODES`) | Cromwell's program, with its write checks (spec 27), up to 0xC23; where our reset code starts |
| 0x0C90 | the 1.0-1.5 pad calibration table (header 0x7C) |
| 0x1000-0x5FFF | the 2BL |
| 0x6000-0x6110 | the payload header, version record and key block, as in every image |
| 0x6200 (`XK_XCODES_16`) | the 1.6 program (boot/xcodes_1_6.inc) with its write checks, up to 0x7046; reached by a jump from 0x80 (the boot ROM follows jumps past the first 4 KB: the 1.6 runs this program through its MCPX boot ROM, §5.5) |
| 0x7100 | the 1.6 pad calibration breakpoints (5838's) |
| 0x7110 (`XK_UNIVERSAL_END`) | the kernel stream (0x6110 in earlier images): every reader finds it through the payload header's offset (the 2BL, netboot, Kernel From Disk of every version, spec 54 §3) |
The 1.6 program could not go in the 2BL's room: the netboot 2BL is 0x42A4 bytes. 256 KB images keep about 42 KB free (the boot splash's copy included).

### 5.3 What the 2BL does differently on a 1.6
The X-code check list (§4.3 B2), the memory interface repair list (B1) and the pad calibration method (B4: EEPROM rows and the 5838 breakpoints at 0x7100 on a
1.6; the flash table's row set by the board straps otherwise) are chosen at run time by the test of §5.1.

### 5.4 What the 1.0 debug kit did not survive (2026-12-08)
The debug kit (MCPX X2, no boot ROM) runs the X-codes from our reset code the moment the CPU starts. With anything ahead of Cromwell's program it reset about
0.4 s after power-on, right after the 2BL's POST 0x23, and booted again, in a loop:
| X-codes ahead of Cromwell's | Cold boots that reached the kernel |
|---|---|
| none (a 1.0-1.5 image; or the universal layout with the 1.6 program and the moved kernel stream) | 11 of 11 |
| Cromwell's first 15 run once, no GPU read, then its 16th | 7 of 8 |
| the same with the GPU revision read | 6 of 8 |
| Cromwell's first 15 run twice (with or without the GPU read) | 0 of 6 |
| an SMBus read of the Xcalibur first, or a Conexant write then the Xcalibur | 0 of 3 each |
| the revision test after Cromwell's first GPU write | 1 of 3 |
| Cromwell's 16th X-code turned into a jump to the test at 0x6200 | 0 of 8 |
So our reset code starts at Cromwell's program (`XK_RESET_XCODES`): 8 of 8, and the kit boots as with a 1.0-1.5 image. Why the X-codes ahead matter on this
kit is not known; the consoles with a boot ROM showed nothing of it.

### 5.5 Tested (2026-12-08)
- xemu: the release image on the Conexant, Focus and Xcalibur encoders, without a boot ROM and with the MCPX 1.0 and 1.1 ROMs (9 boots). xemu's NV2A reads
  revision 0xA3, so xemu always takes the 1.0-1.5 programs.
- Consoles, flashed (Modxo): the 1.6 (EEPROM pad method, Halo 2's title screen at 720p), the 1.4 (table method, Halo 2) and the debug kit, each with 3 or
  more cold boots; the flashed standard image hands over to the serial image on the disk (spec 54), and the earlier flashed images (1.6 v0.6.7, 1.4 v0.6.8)
  hand over to a universal disk image.

### 5.6 The 1.6 with the 1.0-1.5 header words (2026-12-10)
The header's words 0x1C-0x2B are read by the console's hardware at power-on, before any code can choose, and the two console families' images hold
different ones (spec 15 §7 has the values). One image means a 1.6 gets the 1.0-1.5 words. Measured on the 1.6, the image as shipped against the same image
with the 1.6's own four words:

| Header words 0x1C-0x2B | Cold boots | Failed | Pad calibration |
|---|---|---|---|
| as shipped (the 1.0-1.5 words) | 300, and 150 without the pad settle time | 0 | A 104-105, B 69-70, and the same nine values every boot |
| the 1.6's own | 300, and 150 without the pad settle time | 0 | the same as above |

- The 1.6 does read them: the Modxo saw each image's own four words read at power-on.
- No difference was found in the boots or in the memory pads; the method, the values and the limits of the measurement are in spec 15 §7.
- **Decision (user, 2026-12-11):** one image for every console stays, with the header as it is. A 1.6 variant of the header is not built.
