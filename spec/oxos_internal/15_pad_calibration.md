# 15. NV2A pad calibration in the OXOS 2BL

Implemented 2026-10-26; since 2026-11-20 it follows the last retail 2BLs and their tables: the 5713 2BL on consoles 1.0-1.5, the 5838 2BL on the 1.6.
Behaviour: spec/stock/21 §3 (§3.7a says what OXOS implements). Code: `BlPadCalibrate` and `BlPadCalibrateFromEeprom` in kernel/boot/bl.cpp.

## 1. Where and which method
- `BlMain` follows the retail 2BL's order (spec/stock/21 §2, §3.1): device 1 0x80 byte ← 2, SMC challenge (with SMC 0x01 ← 0), device 1 0x8C ← 0x40000000,
  the pad calibration, `BlSetUpChipset` (device 1 0x54, host 0x64, the host 0x6C LDT toggle, host 0x80, then the revision ≥ D1 write), front LED, network
  download (netboot builds), Inflate. Not done: the retail 0xCC fill of 0x80090000.
- **One method per console family**, as the retail images have one each: consoles 1.0-1.5 get the table method (`BlPadCalibrate`, as the 5713 2BL), a 1.6
  the EEPROM method (`BlPadCalibrateFromEeprom`, as the 5838 2BL). Until 2026-12-08 the image decided (a 1.0-1.5 image or a 1.6 one, `MCPX16=1`). Since then
  every image holds both and the 2BL chooses at its start by the GPU's revision, as its X-codes do: a low byte of 0xDx in NV2A 0x000000 is a 1.6
  (`BlHas16Gpu`). No memory size, PCI or SMBus test takes part.
- Both use the later retail arithmetic (spec/stock/21 §3.4-3.6): four groups of readings (A, B, A, B) with the steadier of each pair kept, a signed division
  below the second breakpoint, a weight clamped to 1.0 above the top one, all nine registers written in the write window of §3.6a (inline assembly: `wbinvd`,
  a dry pass, the storing pass, interrupts off).
- **Row set (table method):** from bits 19:18 of the strap register NV2A 0x101000 as the 2BL finds it: both set → set 1, neither → set 2, one → set 3. The
  retail 5101-5713 2BLs read the field F in bits 26:25 instead, which their X-codes make from the board's bits 19:18 (spec/stock/21 §3.3 step 4).
  - OXOS's 1.0-1.5 X-codes (Cromwell's) write the strap register as the retail ones do, with the same mask and OR values (0x80000000, 0x820C0000,
    0x860C0000: the three strap writes of third_party/cromwell/boot_rom/Xcodes.h). So F is there, and bits 19:18 no longer hold the board's bits when the 2BL
    runs: 00 on a board with neither bit, 11 on every other, a board with one bit included.
  - On a board with one bit OXOS therefore takes set 1 where a retail 2BL takes set 3. The two sets are the same bytes (§2), so the pads come out the same on
    every console.
  - Until 2026-12-11 this section said that Cromwell's X-codes do not write the field. They do: the 1.4 console's strap reads 0x861D4401 (F = 3).

## 2. Tables
- **1.0-1.5 images:** the retail 4817-5713 table (0x129 bytes: breakpoints, three row sets; spec/stock/21 §3.9), byte for byte as the four retail images
  carry it, at flash offset 0xC90 (header 0x7C).
- **On a 1.6:** the 5838 breakpoints (12 bytes, spec/stock/21 §3.9); the rows come from the EEPROM. In a 1.6-only image they are at 0xECB, after the longer
  1.6 X-code program (header 0x7C); in the image for every console at 0x7100, after the 1.6 program there, and header 0x7C names the 1.0-1.5 table.
- Both from kernel/boot/padcal_table.inc, placed by kernel/boot/xcodes.S and read through the 16 MB flash window. Like the video encoder tables, they are
  functional hardware constants (dmca_compliance.md §5).
- A table whose breakpoints do not increase, or an EEPROM that does not answer, makes the 2BL return before touching a register, so the X-codes' values stay
  (POST 0x33 / 0x34).
- Before 2026-11-20 the 1.0-1.5 table had a different set 3 (for upgraded memory, chosen by the top of memory) and the 4627 arithmetic. No retail BIOS
  has such a set: the retail third set is a copy of set 1 and follows the straps, and a 128 MB-capable BIOS (iND-BiOS 5003) carries the retail table
  unchanged.

## 3. Diagnostics and checks
- The 2BL leaves a record at physical 0x2300: 'PADC' (table method), 'PADE' (EEPROM method) or 'PADN' (not calibrated), A, B, the strap, the nine values. The
  kernel copies it before the memory manager starts, and in serial builds the debug log prints it with the nine registers as they read now ("pads: EEPROM
  method, A .. B .., strap ..", then each register, "(now different)" when it no longer holds the value written; diagnostics/boot_reports.cpp
  ReportPadCalibration, 2026-11-29). A second record at 0x2334 ('PADT', the bytes of the flash table whose three reads disagreed, §5) is printed with it.
- tools/padcal_check.py runs a retail routine and OXOS's in a CPU emulator with the same inputs and compares their NV2A writes: `5713` (the table method,
  random readings and straps as the retail X-codes leave them) and `5838` (the EEPROM method, random readings and EEPROM). 2026-11-20: 2000 cases each, no
  difference.

## 4. Results
- **No-DVD 1.4 console (2026-10, the 4627 arithmetic):** calibration ran on every boot (A 0x5E-0x63, B 0x5D-0x61; values in spec/stock/21 §3.8; the first
  row set, the same bytes in every table). The netlog build loaded the dashboard 3/3.
- **With the retail 5713 arithmetic** the eight A registers stay the same on that console; 0x1214 becomes 0x01010101 instead of 0x09090909, because its B is
  above the top B breakpoint, where the 4627 weight is 1/2^20 and the later one 1.0 (spec/stock/21 §3.8). 0x01010101 is what the 5101-5713 retail BIOSes
  write there. Booted 2026-11-20 (serial build in the Modxo's flash): 3 of 3 cold boots to the dashboard, the table method each time (A 0x61-0x62,
  B 0x62-0x63, strap 0x861D4401, set 1), 0x122C/0x1234/0x1238 0x99999999, 0x123C/0x1244/0x1248 0x8E8E8E8E, 0x1230/0x1240 0xFFFFFFFF, 0x1214 0x01010101,
  read back unchanged after the memory manager and at the title launcher.
- **1.6 console:** the EEPROM method reads all 25 words and calibrates (POST 0x32; spec 28). Unchanged by the 2026-11-20 switch apart from the method now
  being chosen by the image. Its measurements and nine values over 900 cold boots: §7.

## 5. The table is read before the measurement (2026-11-29)
On the 1.6 (a Modxo) the calibration read the flash table's pointer (0xFF00007C) and its breakpoints straight from the flash, again at every use, while it
measured and wrote the pads. Some boots then computed other pads from the same measurements (A 105, B 69-70 every boot):

| Register | Usual | Seen on some boots |
|---|---|---|
| 0x1234 | 0x87878787 | 0xD7A7A787, 0xFFF7B7B7 |
| 0x1244 | 0x65656565 | 0x65656575, 0xE5F565F5 |
| 0x1248 | 0x96969696 | 0x969E9F9E, 0x979E9F9F |
| 0x1214 | 0x88888888 | 0x87878787, 0xA8C8C8C8 |

and once the table failed its check ('PADN', no calibration). Such boots hung right after the pads were written (POST 0x32), or at the kernel's first heavy
memory use (zeroing pages for the first title). The EEPROM's 50 bytes were the same at every boot (three reads per word, 0 disagreements in 12 boots).

Since then `BlPadTable` copies the first 0x130 bytes of the table (the breakpoints and the table method's three row sets) into RAM before `BlPadMeasure`, its
pointer and every byte read three times and taken as the value two reads agree on, and the calibration works from the copy: no flash read during the
measurement and the writes. 12 boots on the 1.6 afterwards: the same nine values every time, the copy's reads never disagreed, no hang at POST 0x32 or in
the first title's memory.

**What the odd values were (corrected 2026-12-11).** Until then this section named the flash reads as the varying input. Its own table says otherwise:
- None of the six odd values of 0x1234, 0x1244 and 0x1248 is one byte four times. The calibration cannot compute such a value from any table, EEPROM row or
  measurement: each of these registers gets one byte repeated four times (the pattern of spec/stock/21 §3.6; `BlPadNibbles`).
- Seven of the eight odd values are the usual value with more bits set (0x87 became 0xA7, 0xB7, 0xD7, 0xF7 or 0xFF; 0x65 became 0x75, 0xE5 or 0xF5; 0x96
  became 0x97, 0x9E or 0x9F; 0x88 became 0xA8 or 0xC8). Only 0x1214's 0x87878787 is a value the arithmetic can give.
- The values in the record are not read from the registers. They pass through RAM right after the pad stores: the 2BL copies them from its stack into the
  record at 0x2300 (§3), with the caches emptied by the `wbinvd` just before. On three boots of that day the record's own mark read 0x454441B0 instead of
  'PADE'.

So the record showed RAM that read or wrote wrong right after the pads changed: the fault of §6, where a return address came back wrong at the same moment,
seen in data. The copy of the table stays (it takes the flash out of the measurement and costs nothing), but it was not shown to cure anything: the fault
came in about 1 boot of 10 (§6's first row), and 12 such boots pass without one by chance 28 % of the time.

## 6. A settle time after the pad stores (2026-11-29)
The 1.6 still stopped now and then right after the calibration (POST 0x32, before 0x23): the Modxo then saw the processor fetch code at 0x340012xx, an
address with no RAM behind it (on a 64 MB console the bus sends it to the LPC flash, which the Modxo answers from its image), so a return address had come
back wrong from the stack. The write window of spec/stock/21 §3.6a ended with the stack read (the `popfl`) straight after the last pad store, the first
memory access under the new pad values; the retail 2BLs do the same, and how long the interface takes to settle is not known (spec/stock/21 §3.6a).

Since then `BlWriteWindow` waits about 1 ms after the storing pass (a `rdtsc` loop of 733 000 processor clocks, 1 ms at 733 MHz, in registers only; its code
is in the line the dry pass brought into the cache) before the `popfl`. One change at a time, on the 1.6 (each boot netbooting the same serial kernel; a hang
counted when no dashboard loaded within 70 s):

| 1.6 image | Settle | Boots | Stops at POST 0x32 |
|---|---|---|---|
| The 5838 X-codes in front of OXOS's 2BL and kernel (a local test image, never shipped) | no | 40 | 4 |
| The same | 1 ms | 40 | 0 |
| OXOS's own 1.6 image | 1 ms | 40 | 0 |

The first row also showed that OXOS's 1.6 X-codes are not the cause: the 5838 X-codes stopped as often. The retail 5838 image never stops on this console.
Consoles 1.0-1.5 get the same wait (one write window for both methods); it costs 1 ms per boot.

**Measured again 2026-12-10 (§7):** 300 cold boots without the wait (150 with each set of header words), none stopped at POST 0x32. So the wait is not
needed on this console with the image as it is now, where the test image of 2026-11-29 stopped in 4 of 40 boots without it. Between the two the X-code
program differs (then the 5838 one, now OXOS's own 1.6 program in the image for every console) and the 2BL was changed for that image; no run separates
them. The wait stays: why the 2BL of 2026-11-29 needed a wait that the retail 2BLs do not have is open (§8), and 1 ms is cheap against a stop.

## 7. 900 cold boots on the 1.6: the header words and the settle time (2026-12-10)
The flash header's words 0x1C-0x2B differ between the console families (Cromwell boot_rom/2bBootStartup.S: 0xC8FC7C8A, 0x44290213, 0x90004998, 0x00000000
for 1.0-1.5; 0xC8B4588A, 0x00100000, 0x00050AA7, 0xF0000000 for the 1.6). No CPU code reads them: the console's hardware does at power-on, and what they set
there is not determined. The image for every console carries the 1.0-1.5 words, so a 1.6 starts with those. Whether that changes its memory set-up or its
boots was measured, with the settle time of §6 on and off.

- **Images:** four builds of one source: the header as shipped or with the 1.6's four words (11 bytes differ), each with the 1 ms settle or without it (16
  bytes of 2BL code differ). Header 0x78 and 0x7C as shipped in all four.
- **A boot:** the image in the 1.6's Modxo, power off for 10 s, power on (about 26 s from one power-on to the next), the same serial kernel netbooted each
  time. Good when the dashboard's XBE loaded and 6 s passed without a bug check; 90 s at most.
- **Read per boot:** the header bytes the Modxo saw read on the LPC bus at power-on, the POST codes, and the pad record as the kernel's log prints it (§3).

| Header words 0x1C-0x2B | Settle | Cold boots | Not good | Failure rate, 95 % interval (Wilson) |
|---|---|---|---|---|
| as shipped (the 1.0-1.5 words) | 1 ms | 300 | 0 | 0 - 1.3 % |
| the 1.6's own | 1 ms | 300 | 0 | 0 - 1.3 % |
| as shipped | none | 150 | 0 | 0 - 2.5 % |
| the 1.6's own | none | 150 | 0 | 0 - 2.5 % |

- **The console reads the words:** on every boot the Modxo saw the four words of the image in its flash read at power-on, as it does on the 1.4 (its log
  of 2026-11-10 shows flash 0x00-0x2B read before the processor's first fetch).
- **The calibration is the same with both:** the EEPROM method, strap 0x801D4401, A 104 or 105 and B 69 or 70 (every pair of the two in every run), and the
  same nine values on all 900 boots: 0x1214 0x88888888, 0x122C 0x64646464, 0x1230 and 0x1240 0xF8F8F8F8, 0x1234 0x87878787, 0x1238 0xBBBBBBBB, 0x123C
  0x54545454, 0x1244 0x65656565, 0x1248 0x96969696. No odd value of §5.
- **The boots are the same:** the 2BL's POST codes 0x20, 0x32, 0x23 on every boot, and 7.7 to 10.7 s from power-on to the dashboard's load in all four
  runs.
- **Decision (user, 2026-12-11):** one image for every console stays, its header as it is; no 1.6 variant of the header.
- **What this does not show:** another 1.6 board; a console cold from hours off (these were warm, boot after boot for six and a half hours); a failure
  rarer than the intervals' upper ends; what the four words set in the hardware.

## 8. Open (2026-12-11)
- Why the 2BL of 2026-11-29 needed the settle time on the 1.6 when the retail 2BLs have none (§6), and whether today's needs it on another board.
- Before the calibration the 2BL writes the memory interface registers and the GPU clock again when it finds that the X-codes' writes did not hold
  (`BlRestoreMemoryInterface`, `BlCheckGpuClock`). The retail 2BLs touch no NV2A register before the calibration (spec/stock/21 §3.1). The pad record does not
  say whether a repair ran, so no table here separates such boots from the others.
- The row set is read from strap bits 19:18, not from the field F as the retail 2BLs read it (§1): the same bytes today.
- Cromwell's 1.0-1.5 program writes the strap OR value 0x860C0000 on every board with both strap bits. The 5530 and 5713 X-codes write 0x86040000 there
  (bit 19 clear) when I/O port 0x80D0 bit 5 reads 1 after 0x41 is written to it (spec/stock/21 §3.3 step 4). The row set is the same either way (F = 3);
  the port has not been read on the test consoles, and what the NV2A does with strap bit 19 is not determined.
