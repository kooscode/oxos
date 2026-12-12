# Spec 35 — AV pack removed and put back: what the SMC event routine does to the video encoder (xboxkrnl 1.0.5838.1; 4627 compared)

Clean-room behavioural spec. Sources: Ghidra 12.1.4 analysis (REA) and disassembly (objdump) of the shipped binaries below. Addresses are 5838 unless marked.
No code is reproduced: every statement describes what the kernel does (order, conditions, constants, register values, statuses), not how it is written. Names
marked (inferred) are not symbols in the binary; exported names come from the export table. **Status: OXOS follows §4 and §5 on all three encoders since
2026-12-11 (kernel/src/hardware/video/video.cpp `SmcSetOutputs`), with the differences §11 gives. Static analysis: nothing here was run on a console or an
emulator. What OXOS does was seen on a Conexant and an Xcalibur console, not yet on a Focus one (§11).**

| Binary | Version | sha256 | Role |
|---|---|---|---|
| `5838-unpacked/xboxkrnl.exe` | 1.0.5838.1 | 20adec79555237362a6df1838f69a12a1f7a4b614b099b6fa49889e0e96c1dde | primary |
| `xboxkrnl-4627.exe` | 1.0.4627.1 | 6bf7aecdbea49ed67a44214366520b56649f6b395b75ff346d7dd3d7115c407f | compared (§9) |

Both hashes were computed (`sha256sum`) on the files opened for this study; REA reports the same digests for them.

REA evidence records. 5838: `ev_5655d0f8…` (the event routine 0x80014B16), `ev_24d853d9…` (shutdown start 0x800148F0, final write 0x80014814, bus release
0x80014CD9, the two SMBus transaction starts 0x800145A0 / 0x800146D1, the endless DPC loop 0x8001B25C), `ev_d14bffc8…` (the bytes of the insertion completion
0x80014912–0x800149FF, which Ghidra holds as undefined data: read from the disassembly), `ev_f6e3f559…` (hardware flags 0x80054921, boot SMC read 0x800547CD,
capability routine 0x8002FEE3, no-pack wait 0x80054781, encoder address choice 0x800315D4, event read start 0x80014CC3), `ev_a462690f…` (the one stored copy
of the SMC DPC routine's address), `ev_ae486293…` / `ev_4f9b263f…` (which of these ranges Ghidra holds as procedures). 4627: `ev_c4e90a36…` (the event routine
0x80014A19, shutdown start 0x80014867, final write 0x800147DB, bus release 0x80014BB6, write start 0x800146DF, the DPC loop 0x8001B068), `ev_f021412e…` (the
bytes of 0x80014846–0x80014903: shutdown continuation and insertion completion, read from the disassembly).

**What was searched**
- 5838, code read in full: 0x800145A0–0x800145F0 (SMBus read start), 0x800146AF–0x80014742 (block data helper, write start), 0x800147E1–0x8001487E (final
  completion, final write), 0x8001487F–0x80014911 (the two shutdown continuations, shutdown start), 0x80014912–0x800149FF (insertion completion),
  0x80014A00–0x80014B15 (the tray completions, for the order only), 0x80014B16–0x80014CA7 (event routine), 0x80014CA8–0x80014D1C (event read completion, read
  start, bus release), 0x80014D1D–0x80014E5B (SMBus DPC, retry DPC, SMC event DPC), 0x80031AD0–0x80031B8A (SCI and SMBus interrupt handlers),
  0x8002FEAB–0x8002FF5C (pack mapping, capability routine), 0x80030822–0x800308F9 and 0x80030BC7–0x80030BD2 (encoder option entry, options 9 and 6),
  0x80031000–0x80031135 (same-mode test and the start of a full mode change), 0x800315D4–0x80031612 (encoder address choice), 0x80054781–0x8005489B (no-pack
  wait, boot SMC read), 0x80054921–0x800549C7 (hardware flags), 0x80054A76–0x80054A9D (the store of the region word), 0x800158C0–0x800159A5 (init order),
  0x80015381 (halt), 0x80024862–0x8002489F (disk commands of the power-off path).
- 4627, code read in full: 0x8001460C–0x80014644, 0x800146DF–0x80014722 (SMBus read and write start), 0x800147A8–0x80014888 (final completion, final write,
  shutdown continuation, shutdown start), 0x80014889–0x80014903 (insertion completion), 0x80014904–0x80014A18 (tray completions, order only),
  0x80014A19–0x80014B84 (event routine), 0x80014B85–0x80014CC8 (event read completion, read start, bus release, SMBus DPC, retry DPC, SMC event DPC),
  0x80030C14–0x80030C86 (SCI handler), 0x8002FC57–0x8002FD08 (pack mapping, capability routine), 0x8002FFDE–0x80030017 and 0x80030263–0x80030271 (option
  entry, option 6), 0x80054EE1–0x80054F60 (no-pack wait, boot SMC read), 0x80055081–0x8005510B (hardware flags), 0x800626E0 and its two stores of the encoder
  address (0x80062771, 0x80062809).
- Whole-image searches, both kernels (every byte position of the file, by operand):
  - every stored copy of the address of each variable of §1 (the reference lists of §1 are complete: no other instruction names these variables);
  - every relative call or jump to the SMBus read start (3 in each kernel), the write start (14 in each), the shutdown start (5 in each) and the event routine
    (5 in each), and every stored copy of the address of each routine of §2–§6 (the event routine's address is stored into the chain pointer at five places in
    each kernel, the insertion completion's at one; each DPC routine's address sits in one DPC object);
  - every load of port number 0x80D3: three in each kernel (5838: 0x800148D5 shutdown continuation, 0x800308D9 option 9, 0x80031133 mode change; 4627:
    0x80014854, 0x80030030, 0x80030555). **None is in an AV pack branch;**
  - the constants 0x020F and 0x0200 as operands: 5838 two and one (0x800148BE, 0x80014B8F; 0x800149BB), **4627 none**;
  - register number 0xBA passed as a literal: 5838 0x800148DB, 0x800149EC, 0x80014BA6 (this spec) and 0x80031595 (mode change); 4627 0x800148F4, 0x80014A7B
    (this spec) and 0x8003094D (mode change);
  - register number 0xA0 passed as a literal with slave 0xD4: 5838 0x800148C5, 0x800149C3, 0x80014B96; 4627 none;
  - reads of SMC register 0x11 (two in each kernel: the event read and the cold-boot read) and of SMC register 0x04 (two: the event's and the cold boot's).

Encoder register names and meanings are those of specs 18–20 and were not re-derived here.

---

## 0. The answers in short
| # | Question | 5838 | 4627 |
|---|---|---|---|
| 1 | The event routine | 0x80014B16–0x80014CA7, reached from the SCI interrupt (IRQ 12) → DPC 0x80014E3B → read of SMC 0x11 (put off while the SMBus is taken) → its completion 0x80014CA8. Bits in the order 0x01, 0x10, 0x08, 0x20, 0x04, 0x40, 0x02. Both AV branches are skipped (bit consumed) when bit 31 of the region word is set (§3) | the same, at 0x80014A19–0x80014B84, DPC 0x80014CA8, completion 0x80014B85 |
| 2 | AV pack removed | one constant write, by encoder: Conexant 0x8A byte 0xBA ← 0x3F; Focus 0xD4 **word 0xA0 ← 0x020F**; Xcalibur 0xE0 register 4 ← 0x0000000F (4-byte block). No read, no port write (§4) | byte 0xBA ← 0x3F to the encoder's address, whichever encoder (§4) |
| 3 | AV pack put back (same pack) | one constant write formed from the saved mode word: Conexant byte 0xBA ← 0x20 \| bits 24–27; Focus word 0xA0 ← 0x020F if the bits are all set, else 0x0200; Xcalibur register 4 ← bits 24–27; mode word 0 → the bits count as 0x0F (§5) | byte 0xBA ← 0x20 \| bits 24–27 to the encoder's address; no rule for a mode word of 0 (the bits are then 0) |
| 4 | **The Focus** | **word register 0xA0**, a constant each time, never read first: 0x020F on removal; 0x0200 on re-insertion (0x020F when mode bits 24–27 are 0x0F or the mode word is 0). 5838 never sends 0xBA to the Focus from this routine | **no Focus branch**: byte register 0xBA at address 0xD4, 0x3F on removal and 0x20 \| bits on re-insertion |
| 5 | How the encoder is known | `XboxHardwareInfo.Flags` (0x8003C150): bit 0x400 Xcalibur (tested first), bit 0x20 Focus, neither Conexant; addresses are literals (§8) | not branched on: the encoder address byte 0x8003B354 (0xD4 or 0x8A, from Flags bit 0x20 at cold boot) is the slave address |
| 6 | The gate on the re-insertion write | the dword 0x8003BEC4 ≠ 0: **the result of the last AV capabilities query** (option 6 of `AvSendTVEncoderOption`) since this boot, cold or quick. Not "a mode has been set". Never queried → no write at all. A separate rule inside the write: mode word 0x8003C364 = 0 → bits 0x0F | the same gate at 0x8003AEC4; no mode-word rule |
| 7 | A different pack than at boot | (SMC 0x04 & 7) against `HalBootSMCVideoMode` (0x8003BFEC), read once at the cold boot. Different → SMC 0x0B ← 1; encoder outputs off (and port 0x80D3 ← 5 on the Conexant only); SMC 0x02 ← 1; halt (§6) | the same test against 0x8003AFEC → SMC 0x0B ← 1; port 0x80D3 ← 5 (any encoder, no encoder write); SMC 0x02 ← 1; halt |
| 8 | Anything else | nothing: no GPU register, no LED, no other SMC register, no flag (§10) | nothing |

## 1. Kernel variables and objects
| Name used here | 5838 | 4627 | Section | What it is; who writes it |
|---|---|---|---|---|
| event byte | 0x80037831 (byte) | 0x8003682D | .data | the byte last read from SMC register 0x11, with the bits already handled cleared. Written by the event read's completion (whole byte replaced) and by the event routine (one bit cleared at a time) |
| chain pointer | 0x80037810 | 0x80036818 | .data | the routine the SMBus DPC calls when the running transaction ends (§2.2); 0 = none |
| bus event | 0x80036968 (signal state at 0x8003696C) | 0x80035988 (0x8003598C) | .data | synchronization event, signalled = the SMBus is free. `HalReadSMBusValue` / `HalWriteSMBusValue` wait on it |
| deferred-read flag | 0x80037808 (byte) | 0x80036810 | .data | "read SMC 0x11 when the bus is next released". Set by the SMC event DPC, cleared by the bus release routine. (4627: a fourth stored copy of this address, at 0x80012ECA, is the end bound of a table that stops just before the flag, not an access) |
| pending power-off flag | 0x80037830 (byte) | 0x8003682C | .data | set by `HalInitiateShutdown` when the bus is taken; not used by the AV branches |
| final register, final value | 0x80037820 (byte), 0x8003780C (dword) | 0x80036820, 0x80036814 | .data | the SMC register and value the shutdown sequence writes last (§6) |
| must-complete count | 0x80037838 | 0x80036834 | .data | disk requests that must finish before the final write (spec 34 §1.7) |
| SMC event DPC object | 0x800369D8 (routine 0x80014E3B) | 0x800359F8 (routine 0x80014CA8) | .data | queued by the SCI handler only (one reference in each kernel) |
| region word | 0x8003C158 | 0x8003B158 | STICKY | the console's game region from the EEPROM's encrypted section, stored at the cold boot (0x80054A84; 4627 0x800551C8). Bit 31 = manufacturing. **Its value in the image is 0x80000000**: until the EEPROM is read, both AV branches are skipped |
| boot pack | 0x8003BFEC (`HalBootSMCVideoMode`, export 356) | 0x8003AFEC | STICKY | SMC register 0x04 & 7 as read at the **cold** boot (0x800547F3; 4627 0x80054F53); image value 7; kept when that read fails; not read again at a quick reboot (the reader is skipped when the quick-reboot flag is set: 0x800318E5; 4627 0x80030A28) |
| capability word (the gate) | 0x8003BEC4 | 0x8003AEC4 | .data, in the part zeroed at every quick reboot | one writer: option 6 of `AvSendTVEncoderOption` (0x80030BCC; 4627 0x80030268); one reader: the insertion completion (§5 step 4d) |
| mode word | 0x8003C364 (byte 3 at 0x8003C367) | 0x8003B34C (0x8003B34F) | STICKY | the mode word of the last `AvSetDisplayMode` (spec 17 §2); image value 0. 5838 writers: the full mode change, at its start (0x8003108F); option 0x0C, which stores 0 (0x80030D71); option 0x13, bit 28 (0x80030ED3, 0x80030EDF) |
| `XboxHardwareInfo.Flags` | 0x8003C150 (export 322) | 0x8003B150 | STICKY | §8 |
| encoder address byte | 0x8003C36C | 0x8003B354 | STICKY | 0xD4 / 0xE0 / 0x8A (4627: 0xD4 / 0x8A); image value 0. **5838's event routine does not use it; 4627's does** |

The `.data` range that a quick reboot copies again and zeroes is given by the image's header words (spec 02 §1): 5838 0x800368E0, 0x610 bytes copied, 0x4FDC
zeroed (to 0x8003BECC); 4627 0x80035900, 0xA00, 0x4BCC (to 0x8003AECC). The capability word and every SMBus chain variable are inside it; the STICKY variables
are not.

## 2. From the SMC's interrupt to the event routine
### 2.1 Steps
| # | Routine | 5838 | 4627 | Behaviour |
|---|---|---|---|---|
| 1 | SCI interrupt handler (IRQ 12, entered with level 27) | 0x80031AD0 | 0x80030C14 | reads byte port 0x8000; bit 0 set → writes 1 back and calls the performance-counter overflow routine. Reads byte port 0x8020; bit 1 set → writes 2 back and queues the SMC event DPC (both arguments 0) |
| 2 | SMC event DPC | 0x80014E3B | 0x80014CA8 | bus event's signal state 0 (the bus is taken: a thread's transaction, or a chain) → sets the deferred-read flag and returns. Otherwise signal state ← 0 (takes the bus without waiting) and step 3 |
| 3 | event read start | 0x80014CC3 | 0x80014BA0 | chain pointer ← step 4; SMBus read, slave 0x20, register 0x11, one byte |
| 4 | event read completion | 0x80014CA8 | 0x80014B85 | status negative → returns "finished": no event is handled and the read is not repeated. Otherwise event byte ← the low byte of the SMBus data port (replacing what was there), and the event routine (§3) runs |
| 5 | bus release | 0x80014CD9 | 0x80014BB6 | called by the SMBus DPC when a chain ends or a waiting thread's transaction is done. Deferred-read flag set → cleared, step 3 (the bus stays taken). Else pending power-off flag set → cleared, shutdown sequence with 0x02 ← 0x80. Else the bus event is signalled |

Everything from step 2 on runs in DPC context; nothing waits. Several interrupts while the bus is taken leave one deferred read.

### 2.2 The chain protocol (SMBus DPC, 0x80014D1D; 4627 0x80014BFA)
| Condition | Behaviour |
|---|---|
| controller status has bit 1 or bit 2 set and the retry count is above 0 | the count (loaded with 20 at every transaction start) is decremented and a timer restarts the same transaction 2 ms later (retry DPC 0x80014E12; 4627 0x80014C9C); the chain pointer is not called |
| otherwise | status for the chain: bit 4 set → 0 (success); else bit 5 set → 0xC00000B5; else 0xC0000185 |
| chain pointer ≠ 0 | it is called with that status. It returns **non-zero = "continuing"** (it has started another transaction or keeps the bus) or **zero = "finished"** (the DPC clears the chain pointer and calls the bus release routine) |
| chain pointer = 0, a thread is waiting | the thread gets the status and the data, then the bus release routine |

So each write of §4–§6 is retried up to 20 times, 2 ms apart, on a collision or a missing acknowledge, and its final status goes to the next routine of the
chain. **The event routine never looks at that status**: a write that failed for good is not noticed.

## 3. The event routine: order of the bits (0x80014B16; 4627 0x80014A19)
One pass handles the first bit set, in this order, clearing it in the event byte before acting. A bit that starts a transaction ends the pass with
"continuing" and sets the chain pointer so that the routine is entered again, from the top, when the transaction ends.

| # | Bit | Event | Behaviour | Pass ends |
|---|---|---|---|---|
| 1 | 0x01 | power button | SMC 0x0D ← 2, final register / value ← 0x0D / 1, then the endless DPC loop of §6 step 3; the shutdown sequence follows from the chain | never returns: AV bits of the same read are not handled |
| 2 | 0x10 | **AV pack removed** | region word bit 31 set → nothing, go on to #3 in the same pass. Else §4 | continuing |
| 3 | 0x08 | **AV pack inserted** | region word bit 31 set → nothing, go on to #4 in the same pass. Else §5 | continuing |
| 4 | 0x20 | eject button | spec 12 §4 (not re-studied; position in the order confirmed) | continuing |
| 5 | 0x04 | tray | spec 12 §4 | continuing |
| 6 | 0x40 | tray | change count + 1, cached tray state ← 0; no transaction, goes on to #7 | — |
| 7 | 0x02 | tray | change count + 1, cached tray state ← −1; no transaction | finished |

- Bit 0x80 is not tested. With no bit left the pass ends "finished" and the bus is released (§2.1 step 5).
- A removal and an insertion reported by the same read are handled in that order: outputs off, then the SMC 0x04 read.
- The routine has one argument (the status of the transaction that just ended) and never reads it.

**When an AV branch is skipped**
| Branch | Skipped when |
|---|---|
| removed | bit 0x10 clear; or region word bit 31 set (the bit is still cleared). Nothing else: not the capability word, not the mode word, not the pack |
| inserted, before the SMC read | bit 0x08 clear; or region word bit 31 set (the bit is still cleared) |
| inserted, after the SMC read (§5 step 4) | the read failed; the pack reads 7 (none); the capability word is 0. (A different pack does not skip: it resets, §6) |

## 4. AV pack removed (0x80014B5F–0x80014BB5; 4627 0x80014A65–0x80014A90)
1. Bit 0x10 is cleared in the event byte.
2. Region word bit 31 set → nothing more (§3).
3. Chain pointer ← the event routine itself.
4. One SMBus write, a constant, chosen by encoder (5838) or sent to the encoder's address (4627):

| Kernel | Encoder | Test | Slave | Register | Form | Value | Bytes on the bus after the register |
|---|---|---|---|---|---|---|---|
| 5838 | Xcalibur | Flags bit 0x400, tested first | 0xE0 | 0x04 | block, count 4 | 0x0000000F | 04 (count), 0F 00 00 00 |
| 5838 | Focus | else Flags bit 0x20 | 0xD4 | **0xA0** | **word** | **0x020F** | 0F 02 |
| 5838 | Conexant | neither | 0x8A | 0xBA | byte | 0x3F | 3F |
| 4627 | Conexant or Focus | none | the encoder address byte (0x8A or 0xD4) | 0xBA | byte | 0x3F | 3F |

5. The pass ends "continuing"; when the write has ended (any status) the event routine runs again for the remaining bits.

- **Nothing is read**: no register of the encoder is read before the write, on any encoder, in either kernel. It is not a read-modify-write.
- **No I/O port is written** other than the SMBus controller's own (§7). Port 0x80D3 is not touched here in either kernel (§6 is where it is written).
- Variables touched: the event byte and the chain pointer. The mode word, the capability word and the boot pack are not read.

## 5. AV pack inserted (0x80014BBB–0x80014BDB, completion 0x80014912–0x800149FF; 4627 0x80014A96–0x80014AB6, completion 0x80014889–0x80014903)
1. Bit 0x08 is cleared in the event byte.
2. Region word bit 31 set → nothing more (§3).
3. Chain pointer ← the insertion completion; SMBus read, slave 0x20, register 0x04, one byte. The pass ends "continuing".
4. Insertion completion (argument: the read's status):

| # | Condition, tested in this order | Behaviour |
|---|---|---|
| a | status negative | the event routine runs for the remaining bits; nothing is written |
| b | pack = (low byte of the SMBus data port) & 7 is 7 (no pack) | as a |
| c | pack ≠ boot pack | final register / value ← 0x02 / 0x01, shutdown sequence (§6). Does not return |
| d | capability word = 0 | as a |
| e | otherwise | chain pointer ← the event routine; one SMBus write (table below); ends "continuing" |

5. The write of 4e, 5838 (bits = mode word bits 24–27, taken from byte 3 of the mode word; "no mode" = the whole mode word is 0):

| Encoder | Test | Slave | Register | Form | Value with a mode | Value with no mode |
|---|---|---|---|---|---|---|
| Xcalibur | Flags bit 0x400, tested first | 0xE0 | 0x04 | block, count 4 | bits (0x00000000–0x0000000F) | 0x0000000F |
| Focus | else Flags bit 0x20 | 0xD4 | **0xA0** | **word** | **0x020F when bits = 0x0F; 0x0200 for every other value of the bits** | 0x020F |
| Conexant | neither | 0x8A | 0xBA | byte | 0x20 \| bits | 0x2F |

6. The write of 4e, 4627: slave = the encoder address byte, register 0xBA, byte, value 0x20 | bits. There is no test of the mode word: with no mode the
   bits are 0 and the value is 0x20.

Worked values (5838):
| Mode word bits 24–27 | Meaning (spec 17 §2) | Conexant 0xBA | Focus word 0xA0 | Xcalibur register 4 |
|---|---|---|---|---|
| 0x0 | SCART, all DACs on | 0x20 | 0x0200 | 0x00 |
| 0x4 | composite / S-video | 0x24 | 0x0200 | 0x04 |
| 0x8 | component | 0x28 | 0x0200 | 0x08 |
| 0xF | the default mode 0x0F010101 | 0x2F | 0x020F | 0x0F |
| mode word 0 | no mode | 0x2F | 0x020F | 0x0F |

- **Nothing is read from the encoder.** The only read is SMC register 0x04. The Focus word is one of two constants; the bits 4–15 of register 0xA0 are
  written as 0x020 whatever they held (§12).
- The picture's blank state is not tested: neither VGA sequencer register 1 nor port 0x80D3 is read or written (spec 17 §5a option 9).
- 5838 stores the mode word at the start of a full mode change, 4627 at its end (spec 17 §5 step 13): an insertion handled during a full change uses the
  new mode's bits in 5838 and the old mode's in 4627.

### 5.1 The gate: the capability word
| | 5838 | 4627 |
|---|---|---|
| Variable | 0x8003BEC4 | 0x8003AEC4 |
| Tested | ≠ 0, at step 4d only (0x8001494D; 4627 0x800148C4) | the same |
| Writer | option 6 of `AvSendTVEncoderOption` (0x80030BC7): stores the capability routine's result (0x8002FEE3), whatever it is, and returns it to the caller | the same (0x80030263, routine 0x8002FC8F) |
| Value stored | (pack code of the **boot pack**: SMC value 0 → 3, 1 → 4, 2 → 5, 3 → 2, 4 → 6, 6 → 1, 5 and 7 → 0) \| (factory setting 0x103 & 0x00C0FF00; 0x00400100 when it cannot be read) \| (user setting 8 & 0xFFFF0000; 0 when it cannot be read) | the same |
| Reset | zeroed at every boot, cold or quick (§1) | the same |
| Kernel's own callers of option 6 | 0x80045183, 0x800563D6, 0x8005735A: the graphics library and the boot animation in the INIT section | 0x800458E3, 0x80056ADD, 0x80057AD0 |

- The gate is therefore **"the AV capabilities have been queried since this boot, and the answer was not 0"**. It is not "a mode has been set": no
  `AvSetDisplayMode` path writes it, and option 6 does not look at the mode word.
- The mode word decides only the value (5838: 0 → bits 0x0F), and only once the gate is open.
- The answer is 0 only with no boot pack, no video standard bits in the factory setting and no upper user bits (inferred: not on a set-up console).

## 6. A different pack than at boot: the reset sequence
The test is §5 step 4c: (SMC 0x04 & 7) against the boot pack. The boot pack is the cold boot's reading (§1), so a console started without a pack (7) resets
when any pack is put in, and a pack swapped for another kind resets; the pack code 7 itself never resets (step 4b comes first).

| # | 5838 | 4627 | Behaviour |
|---|---|---|---|
| 1 | 0x80014937 | 0x800148AE | final register ← 0x02, final value ← 0x01 |
| 2 | shutdown start 0x800148F0 | 0x80014867 | chain pointer ← step 4; SMBus write, slave 0x20, register 0x0B ← 1 (byte) |
| 3 | 0x8001B25C | 0x8001B068 | the same routine then enters a loop it never leaves: whenever the DPC queue is not empty it runs it. The DPC that was running never returns (inferred: no thread runs again; interrupts and DPCs go on) |
| 4 | continuation 0x80014899 | 0x80014846 | when the 0x0B write has ended (status not looked at). **5838:** chain pointer ← step 5, then one write to switch the encoder's outputs off: Xcalibur 0xE0 register 4 ← 0x0000000F (block); Focus 0xD4 word 0xA0 ← 0x020F; Conexant **port 0x80D3 ← 5 (byte)**, then 0x8A byte 0xBA ← 0x3F. **4627:** chain pointer ← 0, **port 0x80D3 ← 5 (byte)** for any encoder, no encoder write, then step 6 directly |
| 5 | 0x8001487F | — | 5838 only, when the encoder write has ended (status not looked at): chain pointer ← 0, then step 6 |
| 6 | 0x80014886 | 0x8001484D | must-complete count ≠ 0 → stop here, "continuing" (the bus stays taken; `IofCompleteRequest` calls step 7 when the count reaches 0: 0x80016660; 4627 0x800164D1). Count 0 → step 7 |
| 7 | final write 0x80014814 | 0x800147DB | only if the chain pointer is 0. (For the pairs 0x0D / 1 and 0x02 / 0x80 only, so not on this path: disk FLUSH CACHE and STANDBY IMMEDIATE, then a busy wait of 125 ticks.) Chain pointer ← step 8; SMBus write, slave 0x20, final register ← final value (byte): **SMC 0x02 ← 0x01** |
| 8 | final completion 0x800147E1 | 0x800147A8 | status negative → the same write again, without limit. Else: interrupts off and halt, for ever |

- In 5838 the encoder write of step 4 is the same per-encoder constant as the removal's (§4), plus the port write on the Conexant.
- The same sequence, with other final pairs, serves the power button, the tray resets and `HalInitiateShutdown` (spec 12 §4, spec 29 §2.2).
- Why the reset exists (inferred from the cold boot's no-pack wait, 0x80054781, 4627 0x80054EE1, called at a cold boot only): with a boot pack that maps
  to "none" on a console whose region word has bit 31 clear, the kernel writes SMC 0x1B ← 0, waits 300 s and then writes SMC 0x02 ← 0x80 (again every
  300 s). A pack put in during that wait differs from the boot pack and restarts the console through this sequence.

## 7. The SMBus transaction forms used (controller at I/O 0xC000)
| Step | 5838 (read start 0x800145A0, write start 0x800146D1) | 4627 (0x8001460C, 0x800146DF) |
|---|---|---|
| address, port 0xC004 (byte) | slave with bit 0 set for a read, cleared for a write | the same |
| register, port 0xC008 (byte) | the register number | the same |
| data of a write | byte or word: port 0xC006 ← the value (16-bit write). Block: the four bytes of the value to port 0xC009, low byte first, then port 0xC006 ← 4 (byte) | port 0xC006 ← the value (16-bit write); no block form |
| status, port 0xC000 (word) | read and written back | the same |
| start, port 0xC002 (byte) | 0x1A byte, 0x1B word, 0x1D block | 0x1A byte, 0x1B word |
| kept for the DPC | direction, the form, the value (a block write's data is sent again on a retry), retry count ← 20 | retry count ← 20 |

5838's form argument is 1 (byte), 2 (word) or 4 (block of four). `HalWriteSMBusValue` and `HalReadSMBusValue` choose it from their word flag: clear → byte;
set → word, or block when (slave & 0xF8) = 0xE0. The event routine passes the form itself.

## 8. How the encoder is known
| | 5838 | 4627 |
|---|---|---|
| What the event routine tests | `XboxHardwareInfo.Flags`, at three places (removal 0x80014B6A, insertion 0x80014960, shutdown continuation 0x80014899): bit 0x400 first → Xcalibur; else bit 0x20 → Focus; else Conexant. Slave addresses and registers are literals | nothing: it passes the encoder address byte 0x8003B354 as the slave address (0x800148EE, 0x80014A72) and always register 0xBA |
| Where the flags are set (cold boot only) | 0x80054921: byte at physical 0xFFF00078 ≥ 0x80 → bit 0x10; and then that byte = 0x90 → bit 0x400; otherwise port 0x80CE bit 5 set → bit 0x20 | 0x80055081: that byte = 0x80 → bit 0x10, and then port 0x80CE bit 5 set → bit 0x20. No bit 0x400 |
| The encoder address byte | 0x800315D4, at every boot: bit 0x20 → 0xD4; else bit 0x400 → 0xE0; else 0x8A (the opposite test order; the detection never sets both bits). Not used by the event routine | INIT 0x800626E0, cold boot: bit 0x20 → 0xD4 (0x80062771), else 0x8A (0x80062809) |

## 9. 4627 against 5838, per encoder
| Event | Encoder | 4627 | 5838 |
|---|---|---|---|
| Removed | Conexant | 0x8A byte 0xBA ← 0x3F | the same |
| Removed | Focus | 0xD4 **byte 0xBA ← 0x3F** | 0xD4 **word 0xA0 ← 0x020F** |
| Removed | Xcalibur | — (this kernel has no Xcalibur case: its flags never get bit 0x400) | 0xE0 register 4 ← 0x0000000F, block of 4 |
| Put back, same pack, gate open | Conexant | 0x8A byte 0xBA ← 0x20 \| bits; no mode → 0x20 | 0x8A byte 0xBA ← 0x20 \| bits; **no mode → 0x2F** |
| Put back, same pack, gate open | Focus | 0xD4 **byte 0xBA ← 0x20 \| bits**; no mode → 0x20 | 0xD4 **word 0xA0 ← 0x0200, or 0x020F when bits = 0x0F or no mode** |
| Put back, same pack, gate open | Xcalibur | — | 0xE0 register 4 ← bits, block of 4; no mode → 0x0F |
| Put back, gate closed | any | no write | no write |
| Put back, pack reads 7, or the SMC read fails | any | no write | no write |
| Put back, different pack | Conexant | SMC 0x0B ← 1; port 0x80D3 ← 5; SMC 0x02 ← 1; halt | SMC 0x0B ← 1; port 0x80D3 ← 5; 0x8A byte 0xBA ← 0x3F; SMC 0x02 ← 1; halt |
| Put back, different pack | Focus | as the Conexant (port 0x80D3 ← 5, no encoder write) | SMC 0x0B ← 1; 0xD4 word 0xA0 ← 0x020F; SMC 0x02 ← 1; halt. **No port write** |
| Put back, different pack | Xcalibur | — | SMC 0x0B ← 1; 0xE0 register 4 ← 0x0000000F; SMC 0x02 ← 1; halt. **No port write** |
| Either | manufacturing region | bit consumed, nothing done | the same |

Identical in both kernels: the interrupt path and the deferral (§2), the order of the bits (§3), the region test, the SMC 0x04 read and the pack tests, the
gate (§5.1), the retry rule (§2.2), and that no encoder register is read.

## 10. What the two branches do not touch
Read in full, the removal branch, the insertion branch and the insertion completion contain, besides the tests of §3–§5, only: the clearing of one bit of
the event byte, a store to the chain pointer, one SMBus transaction start (§7), and for a different pack the two stores of step 1 of §6.
- No NV2A register (no access through the GPU's base in 0x80014899–0x80014CA7; 4627 0x80014846–0x80014B84).
- No LED write (SMC 0x07 / 0x08), no SMC register other than 0x04 (read) and, on the reset path, 0x0B and 0x02.
- No port write except the SMBus controller's and, on the reset path only, port 0x80D3 (§6 step 4).
- No change to the mode word, the capability word, the boot pack (a pack put back does not update it), the boot flags or the tray state.
- No call into `AvSetDisplayMode` or `AvSendTVEncoderOption`; no event, timer or notification for a title.

## 11. OXOS
`SmcSetOutputs` (kernel/src/hardware/video/video.cpp), called by `HandleSmcEvents` (kernel/src/hardware/chipset/smbus.cpp) for the two events, both skipped
on a manufacturing region as in §3.

| | OXOS (2026-12-11) | Against the stock kernels |
|---|---|---|
| Removed | Conexant byte 0xBA ← 0x3F; Focus word 0xA0 ← 0x020F; Xcalibur register 4 ← 0x0F | as 5838 (§4) |
| Put back, same pack, a mode word held | Conexant byte 0xBA ← 0x20 \| bits; Focus word 0xA0 ← 0x0200, or 0x020F when the bits are all set; Xcalibur register 4 ← bits | as 5838 (§5) |
| Put back, same pack, no mode word | the "off" value again: Conexant 0x2F, Focus 0x020F, Xcalibur 0x0F | as 5838 with its gate open; 4627 writes 0x20, all DACs on |
| The gate | none on the capability word: the write is made whenever OXOS holds a mode word | **different on purpose.** OXOS keeps the mode word across a quick reboot, so a pack put back after one, before the new title's first option 6 query, gets its picture back; the stock kernels write nothing then and the outputs stay off until the next mode set |
| The bits | bits 24–27 of the mode word OXOS holds, which a quick reboot and a kernel handed the display keep | as §5 |
| A different pack | SMC 0x0B ← 1, port 0x80D3 ← 5, SMC 0x02 ← 1, halt, on every encoder | the 4627 sequence (§6); 5838's per-encoder "outputs off" write is not made |

- **Seen on consoles** (2026-12-11; the AV cable pulled and put back in the dashboard and inside a title): on a Conexant console and on an Xcalibur
  console (there at 720p and at 1080i) the picture came back each time. A Focus console was not tried: its word 0xA0 writes are checked in xemu only,
  and what they do to the picture in an HD mode (§12) is not known.
- **Checked in xemu** by a boot self-test on each of the three encoders (tests/kernel_self_tests/dismount_cache_phy.cpp `KiTestAvPack`): outputs off, on
  with the mode word's bits, on with the bits of a word handed over by another kernel, and off again with no mode.
- **Corrected with this spec** (2026-12-11): spec 12 §4 (the gate, the per-encoder writes, 5838's shutdown sequence), spec 18 (no port write on removal,
  the gate), spec 19 (the Focus in 5838: word 0xA0, not 0xBA), spec 20 (the gate) and spec 22 §14 (no port write on removal, the gate). Specs 19 and 22
  had contradicted each other on the Focus in 5838: spec 22 was right.

## 12. Inferred
- The names of the SMC event bits, of port 0x8020 bit 1 and of the registers 0x0B, 0x02, 0x04 are those of spec 12; the kernel shows only the numbers.
- The Focus constants equal the SD common block's value of register 0xA0 (0x0200: spec 19 §5.1.1, §5.2.1) without or with the four DAC bits; the HD
  rows hold 0x0400 there (spec 19 §5.1.3, §5.2.3). In an HD mode an AV pack event in 5838 therefore replaces the HD row's value of bits 4–15 with the SD
  one, and nothing writes the row's value back before the next full mode change (the same-mode path does not write the encoder's rows; option 9 changes
  bits 0–3 only). Whether the picture comes back in that state is not known (§13).
- 4627 on a Focus console sends 0x3F and 0x20 | bits to byte register 0xBA; what that register is on the Focus is spec 19's statement, not checked here.
- An event read can start between two SMBus transactions of a thread (the bus release routine starts the deferred read before it frees the bus), so an
  AV pack write can fall in the middle of a mode change's register writes.
- "No thread runs again" after §6 step 3: the loop is entered from a DPC and never left.
- If none of the kernel's own callers of option 6 runs at a quick reboot (§13), the capability word stays 0 after one until the title queries option 6,
  and a pack put back before that gets no write.

## 13. Unknown
- What the SMC does: when it raises bits 0x10 and 0x08, whether it debounces the pack lines, and whether reading register 0x11 clears them.
- The effect on a Focus of register 0xA0 = 0x0200 / 0x020F while an HD mode is set (§12), and of the 4627 byte writes to its register 0xBA. Not observed
  on hardware.
- The meaning of each of the four low bits of the Xcalibur's register 4 (spec 20 gives the disable meaning as inferred).
- Whether any of the kernel's own callers of option 6 (§5.1) runs at a quick reboot; they are in the INIT section and were not traced.
- Timing: how long after the cable is pulled the write reaches the encoder; nothing was measured.
- What a title sees: none of this is reported to it by these routines; whether a title's own polling of the AV pack reacts was not studied.
