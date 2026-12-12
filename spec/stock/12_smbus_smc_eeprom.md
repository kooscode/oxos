# Spec 12 — SMBus, SMC, EEPROM, firmware return

Evidence: batch_decompile `ev_4cc1cd36…` (AvGetSavedDataAddress, AvSendTVEncoderOption, HalReadSMBusValue, HalWriteSMBusValue, HalReturnToFirmware),
`ev_6316410b…` (SMBus transaction start 0x8001460c / 0x800146df), `ev_1ae40f50…` (ExQueryNonVolatileSetting, ExSaveNonVolatileSetting, HalReadSMCTrayState),
`ev_1f71a036…` (setting lookup, checksum, EEPROM shadow read/write), objdump of the SMBus DPC (0x80014bfa) and the SMC state machine (0x800147a8…), and the
setting tables at 0x80010918 / 0x80010930. **Status: implemented (milestones 4b-1/4b-2), except the SMC interrupt state machine and the per-mode AV tables.**

## 1. SMBus host (MCPX, I/O 0xC000)
- Registers: +0 status (written back to clear), +2 control, +4 address (slave << 1 | read), +6 data (byte/word), +8 command.
- A transaction writes the address, command (and data for writes), clears the status, then control **0x1A** (byte) / **0x1B** (word). This starts the cycle with
  the interrupt enabled.
- **Completion** (IRQ 11 → DPC), by status:
  - 0x02/0x04 (collision/protocol): retry after 2 ms, up to 20 retries (21 attempts)
  - 0x10: success; the data comes from +6
  - 0x20: STATUS_IO_TIMEOUT
  - anything else: STATUS_IO_DEVICE_ERROR
- `HalReadSMBusValue(slave, command, word, *value)` / `HalWriteSMBusValue(slave, command, word, value)` are serialised by a kernel lock inside a critical
  region. The caller waits on a per-transaction event.
- Ours polls the status register instead of using the interrupt (same retry policy).

## 2. SMC (slave 0x20)
- Register 0x03 tray state: `HalReadSMCTrayState(&state, &changeCount)` (4627 0x80014D86, 5838 0x80014F17). At DISPATCH_LEVEL it samples the cached state
  and the tray change count. A cached value other than −1 is returned as is. Otherwise it reads 0x03: on failure the SMBus status is returned (`state`
  gets the raw byte read); on success state = value & 0x70, kept only if 0x40 (no media) or 0x60 (media), else 0x10, and **it becomes the cached state**
  when the change count has not moved since the sample. `changeCount` (optional) gets the sampled count. After one good read the SMC is not read again
  until a tray event sets the cache to −1 (0x04, 0x02) or a value (0x20, 0x40) (§4). Cache (−1 in the image) and count (0) are `.data`: a quick reboot
  resets them; the cold boot sets the cache to 0x20 when it opens the tray for an eject.
- `HalReturnToFirmware(routine)` (ordinal 49; 4627 0x80015299, 5838 0x8001542D):
  - routine 2 (quick reboot): the shutdown-notification list is emptied from its head, one registration at a time: unlinked at DISPATCH_LEVEL, then its
    routine called with the registration at the caller's IRQL, until the list is empty (the list is in descending priority, so the highest goes first);
    then the kernel image is re-entered (4627 0x8001AF9C)
  - **every other routine** (0, 1, 3, 4, …) **resets at once, without notifications**: routine 4 (fatal error) first writes scratch (0x1B) ← 2; then,
    below DISPATCH_LEVEL only, SMC 0x02 ← 1 (one attempt, status ignored); then port **0xCF9 ← 0x0E**; then interrupts off and halt. Routine 0 is not
    "power off". No reset is marked pending (`HalIsResetOrShutdownPending` stays FALSE, spec 29 §2.1).
  - **Ours:** routine 2: the kernel extensions' exit (spec/oxos_internal/34 §4.3), the notifications, the quick reboot. Every other routine: routine 4
    writes scratch ← 2, the others flush the hard disk first (at passive level); then SMC 0x02 ← 1 at any IRQL (up to five tries), a 2 s wait, and only
    then port 0xCF9 ← 0x0E (spec/oxos_internal/22 §7).
- See §4 for SMC events, boot flags and the shutdown sequence.

## 3. EEPROM (slave 0xA8, 256 bytes)
- The 256 bytes are kept in a shadow (4627 0x8003AEE8, valid flag 0x8003AEE0; 5838 0x8003BEE8, 0x8003BEE0), both in **STICKY**, so a quick reboot keeps
  them. The shadow is filled by **128 word reads** (read address 0xA9, command = offset 0, 2, … 0xFE) whenever the flag is clear: the first failing read
  ends the fill with its status, a chip reading 0xFFFF in every word gives 0xC0000184, and both leave the flag clear (the next access reads again).
  After a good fill the chip is not read again until a write fails.
- Writes copy the new bytes into the shadow first (only while it is valid), then write 16-bit words (address 0xA8, command = offset); the first failing
  word clears the valid flag and its status is returned. A save writes only the words that changed (below).
- **Sections:**
  - security 0x00–0x2F, encrypted
  - factory 0x30–0x5F: checksum, serial[12], MAC[6], online key[16], video standard
  - user 0x60–0xBF: checksum, time zone, language, video/audio flags, …
- **Checksum:** the section's dwords added with end-around carry (32-bit sum, the carries added back). A section is valid when the result is 0xFFFFFFFF.
  A save zeroes the first dword, sums the section, and stores the complement there.
- **ExQueryNonVolatileSetting(index, &type, buffer, length, &resultLength):**
  - 0x104 → game region (REG_DWORD)
  - 0xFFFF → the whole EEPROM; 0xFFFE → the security section (REG_BINARY)
  - 0x100 + n → factory descriptor n; n < 0x100 → user descriptor n. Descriptors are {type, index, size, offset}; the full tables are in
    `src/hardware/chipset/eeprom.cpp`.
  - unknown index (0x200–0xFFFD other than 0x104, or no descriptor with that index) → STATUS_OBJECT_NAME_NOT_FOUND. Index 0xFF and 0x1FF are the whole
    user and factory sections (type 3).
  - **short buffer → STATUS_BUFFER_TOO_SMALL:** for 0x104, 0xFFFF and 0xFFFE `*ResultLength` (if given) is written first (4, 0x100, 0x30); for a
    descriptor setting nothing is written, and its section is read and checksum-checked before the length test, so a read error comes first.
  - bad section checksum → STATUS_DEVICE_DATA_ERROR (0xC000009C). On success the caller's whole buffer (`ValueLength` bytes) is zeroed and the setting
    copied to its start; `*Type` = the descriptor's type, `*ResultLength` = its size. 0xFFFF and 0xFFFE give type REG_BINARY, 0x104 REG_DWORD.
- **ExSaveNonVolatileSetting** (0x80013750; under the EEPROM critical section 0x80035900, in its critical region; the Type argument is not read):
  - index 0xFFFF: the length must be exactly 0x100 (else STATUS_INVALID_PARAMETER, before the lock); the caller's 256 bytes are the new image
  - index 0x100 and above (other than 0xFFFF), or an unknown one: STATUS_OBJECT_NAME_NOT_FOUND: only user settings and the whole image can be saved
  - a value longer than the setting → STATUS_INVALID_PARAMETER; a shorter one is accepted (the rest of the field is zeros)
  - a user setting: the user section (0x60, 0x60 bytes) is read with its checksum checked; the field is zeroed and filled; the section's first dword
    becomes the complement of its checksum
  - when the read worked, only the 16-bit words that changed are written, in rising order; the first write that fails ends it, marks the shadow not
    valid and is the status returned
  - **when the read did not work** (the SMBus failed; the chip read 0xFF throughout, 0xC0000184; or the section's checksum was wrong, 0xC000009C) the
    write is still made, whole: a user section of zeros with the one setting and a fresh checksum (every other user setting is lost), or the caller's
    whole image; only the write's status is returned. **Ours:** the same for a blank chip, a wrong checksum and the whole image; a user setting is
    not written when the SMBus read failed (the read's status goes back), so one failed read does not cost the other settings
  - no retry at this level: each SMBus transaction is retried by the HAL (20 retries, 2 ms apart)
- **ExQueryNonVolatileSetting** on a chip that cannot be read returns the SMBus status (0xC0000185 or 0xC00000B5), 0xC0000184 for a chip that reads 0xFF
  throughout, or 0xC000009C for a wrong section checksum, the caller's buffers untouched; a whole-image query is not checksum-checked; index 0x104
  never reads the EEPROM.
- **Security section** (0x00–0x2F): {HMAC-SHA1 digest[20], confounder[8], HD key[16], game region[4]}, the last 28 bytes RC4-encrypted. RC4 key =
  HMAC-SHA1(XboxEEPROMKey, digest); the confounder and then the 20 bytes of key and region are decrypted with one key stream; the section is authentic
  when HMAC-SHA1(XboxEEPROMKey, confounder ‖ HD key ‖ region) equals the digest.
- **The check at a cold boot** (4627 0x8005510C, 5838 0x800549C8; phase 1, before the no-AV-pack check of §4; never at a quick reboot): the section is
  queried (index 0xFFFE) and authenticated. Then the HD key → `XboxHDKey` and the region → the game region (4627 0x8003B158, 5838 0x8003C158; the value
  of `ExQueryNonVolatileSetting(0x104)` and of the XBE loader's region test). A failed query, a wrong digest, or a region that with bit 31 cleared has
  more than one bit set (0 passes) → SMC LED 0x08 ← 0xA0, 0x07 ← 1, and the phase-1 thread ends: no boot animation, no title, the console stays on.
- `XboxEEPROMKey`, `XboxHDKey` and the region are in STICKY (kept at a quick reboot). The region is 0x80000000 in the image until the check sets it.
  Region bit 31 marks a manufacturing console (name inferred): no AV-pack events or no-AV-pack power-off (§4), SMC 0x0E ← EEPROM byte 0xFA at the end of
  the cold boot (the byte is then cleared and the image saved), the fatal-error power cycle (SMC 0x02 ← 0x40).

## 4. AV (milestone 4b-2: partial)
Evidence: `ev_179f3a58…` (AV capabilities 0x8002fc8f, AvSetSavedDataAddress, encoder option write-back 0x8002fdd2), `ev_e1e1a834…` (AV pack mapping 0x8002fc57,
macrovision table writer 0x8002fa11), `ev_82a2118e…` (AvSetDisplayMode).
- **HalBootSMCVideoMode** = the SMC AV pack code (register 0x04). It maps to AV_PACK as 0→SCART(3), 1→HDTV(4), 2→VGA(5), 3→RFU(2), 4→S-Video(6), 6→standard(1),
  else none(0).
- **AV_QUERY_AV_CAPABILITIES (option 6)** = (user setting 8 & 0xFFFF0000) | AV pack | (factory setting 0x103 & 0xC0FF00, default 0x400100 = NTSC-M, 60 Hz).
- **Other options:**
  - 9 blanks/unblanks via VGA sequencer register 1 (0x21 off / 0x01 on, plus port 0x80D3 = 4 when on)
  - 0xC forgets the current mode
  - 0x10 → encoder is Focus
  - the rest program encoder registers over SMBus
- **AvSetDisplayMode(regs, step, mode, format, pitch, framebuffer):**
  - mode 0 = 0x0F010101
  - format 0x10/0x1C → CRTC 0x28 depth code 2; 0x11 → code 2 and RAMDAC general control 0x101030; else code 3 with control 0x100030
  - same mode: only RAMDAC general control (0x680600), CRTC 0x13/0x19/0x25 (pitch / 8), CRTC 0x28 (depth | 0x80) and the scanout start (0x600800) are rewritten,
    then the encoder flicker/size options
  - new mode: wait for vblank, unlock CRTC (0x1F = 0x57), disable (0x21 = 0xFF, 0x28 = 0), program the encoder table for the mode (mode & 0x7F), the
    RAMDAC/PCRTC register list ((mode >> 16) & 0xFF), the VGA attribute/graphics/ sequencer defaults and CRTC table ((mode >> 8) & 0xFF), then pitch/format,
    wait 3 vblanks, set the palette/scanout
- **Ours:**
  - AV capabilities, saved-data address, blank, null-mode and encoder-type options
  - for every mode: VGA 640x480 timings from the public VGA register model, plus the stock pitch/format/start programming. The per-mode encoder tables: spec 17
    §5 (sequence) and specs 18–20 (encoder steps and values).

- AvGetSavedDataAddress returns the persisted framebuffer pointer. AvSendTVEncoderOption is a large option switch (encoder at 0x8A Conexant / 0xD4 Focus / 0xE0
  Xcalibur).
- AvSetDisplayMode programs NV2A PRAMDAC/PCRTC (via the register file at 0xFD000000) and the encoder, from per-mode tables. The tables must be re-derived from
  hardware documentation, not copied.

## 4. SMC events, boot flags, shutdown (milestone 6b; 0x80014800–0x80014e9b, 0x80054f2d, 0x80030c14)
Evidence: disassembly of the SMBus completion chain (Ghidra does not see these as functions).

**SMC registers used** (slave 0x20; every call site, 4627 and 5838): 0x02 power/reset (1 reset, 0x40 power cycle, 0x80 power off), 0x03 tray, 0x04 AV pack
(& 7, 7 = none), 0x07 ← 1 after 0x08 ← an LED pattern (the error paths: 0xE1, 0xA0, 0x1E; spec 03 §2), 0x0B ← 1 "shutting down" (also ← 1 then ← 0 around
the boot animation's sound start), 0x0C tray (0 = open), **0x0D OS response** (1 ready to power off, 2 power button seen, 4 tray event seen, 8 reset for a
new disc), 0x0E ← EEPROM byte 0xFA (manufacturing consoles, end of the cold boot), **0x11 interrupt reason**, 0x19 reset-on-eject control (1 = the SMC
does not reset on eject), **0x1A ← 1 "the OS is ready"**, **0x1B scratch** (survives the reset).

**Interrupt path.** The SMC pulls EXTSMI#: ACPI GPE0 status (I/O 0x8020) bit 1, on the SCI = **IRQ 12**, level-triggered. The SCI handler also acknowledges PM1
status bit 0 (PM-timer overflow, I/O 0x8000) and folds it into the performance counter. GPE bit 1 → acknowledge (write 2) and queue the SMC DPC, which reads
register 0x11 (deferred if the SMBus is busy) and handles the bits one at a time, in this order:
- **0x01 power button**: 0x0D ← 2, then the shutdown sequence ending in 0x0D ← 1.
- **0x10 AV pack removed** (not on manufacturing units): the encoder's outputs off, one write: encoder register 0xBA ← 0x3F (4627, whichever encoder; 5838 on
  the Conexant). 5838 on the Focus: word 0xA0 ← 0x020F; on the Xcalibur: register 4 ← 0x0F (spec 35 §4).
- **0x08 AV pack inserted** (not manufacturing): read 0x04; none → ignore; a different pack than at boot → reset (the shutdown sequence below ending in
  0x02 ← 1); else, **if the AV capabilities (option 6 of `AvSendTVEncoderOption`) were queried since this boot** and the answer was not 0, encoder 0xBA ←
  0x20 | (mode word bits 24–27). 5838 writes each encoder's own register and takes the bits as 0x0F while no mode is set (spec 35 §5). Corrected 2026-12-11:
  this said "once a mode is set"; no mode is needed, the query is.
- **0x20 eject button**: tray change count++, cached tray state = 0x20, 0x0D ← 4 (retried). Then: boot flag 8 set → open the tray (0x0C ← 0); otherwise, before
  the first image load → flags |= 0x48, 0x19 ← 1, remember "ejected before launch", open the tray; otherwise (a title is running) → scratch ← scratch | 1 and
  reset.
- **0x04 tray opened (the disc is gone)**: cached tray state = unknown (−1), count++, the CD-ROM driver forgets the title-disc state (0x8002643e), the
  pinned disc title ID is cleared; if flag 8 is clear and an image has been loaded → reset with 0x0D ← 8; else 0x0D ← 4 (retried) and, if flag 8 is
  clear, flags |= 8, "ejected before launch" is remembered and 0x19 ← 1.
- **0x40 tray closing**: count++, cached tray state = 0. **0x02 drive settled**: count++, cached tray state = −1.
- **When the bits come** (a debug kit, 2026-12-10, the eject button pressed and the tray pushed shut with a title running): 0x20 at the press; 0x04
  about 1.3 s later, when the tray has opened; 0x40 as the tray
  starts to close; 0x02 when the drive has looked at what is in it, 9 to 20 s later, register 0x03 then reading 0x6x for a disc or 0x4x for none (and
  0x4x too for a disc the drive could not make out). At power-on with a disc in the tray one 0x02 comes once the drive has settled.

**"The OS is ready" (0x1A ← 1) decides whether the SMC waits at all** (a debug kit and a 1.4 console, 2026-12-10; a kernel answering the power button
in different ways; not measured on a 1.6):
| At the cold boot | Answer to the power button | The SMC cut the power after |
|---|---|---|
| nothing | none, or 0x0D ← 2 | about 0.2 s |
| 0x1A ← 1 | none | about 1 s |
| 0x1A ← 1 | 0x0D ← 2, then nothing | about 5.4 s |
| 0x1A ← 1 | 0x0D ← 2, then 0x0D ← 1 | at once |

The kernel writes 0x1A ← 1 once, at the end of a cold boot (4627 0x800158B9, 5838 0x80015A49): after the first title's image is loaded, before it waits
for the boot animation to end and enters the title (spec 03 §5). A quick reboot does not write it again.

**Shutdown sequence** (0x80014867): 0x0B ← 1; port 0x80D3 ← 5 (4627; 5838 switches the encoder's outputs off there instead, with the port write on the
Conexant only: spec 35 §6); then it waits, keeping the SMBus, until the count of must-complete requests (spec 11 §3,
0x80036834) is 0, resumed from `IofCompleteRequest`; for power-off (0x0D ← 1 or 0x02 ← 0x80): IDE FLUSH CACHE + STANDBY IMMEDIATE, wait 125 ms; then
the final register write, retried until it succeeds; halt. Once a reset or shutdown is pending the hard disk's start routine completes new requests
with STATUS_REQUEST_ABORTED.

`HalInitiateShutdown` (4627 0x80014E34, 5838 0x80014FC5): with the SMBus free it takes the bus, sets the final write 0x02 ← 0x80 and starts this sequence
in the caller's context: **it does not return** (only DPCs run from then on). With the SMBus busy it sets a "power-off wanted" byte (4627 0x8003682C) and
**returns**; the release of the transaction in flight starts the sequence (after a pending SMC interrupt read). `HalIsResetOrShutdownPending` = the
final-write register byte is set: FALSE until the sequence is chosen. **Ours:** spec/oxos_internal/58.

**Cold-boot SMC init → boot flags** (0x80054f2d; the flags at 0x8003B138 live next to the sticky keys):
- save the AV pack (0x04 & 7); read 0x11: bit 0x20 → "eject"; 0x04 or 0x20 → 0x0D ← 4
- read scratch 0x1B: bit 0 → "eject"; then `HalWriteSMCScratchRegister(4)`
- scratch bit 2 → flags 0x10; bit 1 → **0x20** (the last boot ended in a fatal error: phase 1 shows **fatal error 21**); bit 3 → **0x80** (start the dashboard
  with LDP type 5)
- "eject" → flags |= **0x48**, 0x19 ← 1, open the tray, cached tray state 0x20. Flag **0x40** makes title selection wait for the tray (spec 05 §3), flag
  **0x08** = reset-on-eject off.
- `HalEnableSecureTrayEject` clears flag 8 and writes 0x19 ← 0 (retried).

**No AV pack at a cold boot** (4627 0x80054EE1, 5838 0x80054781; phase 1, cold boot only, after the EEPROM check of §3): the boot AV pack is mapped as in
the AV section (codes 5 and 7 map to none). None, on a console whose game region has bit 31 clear: SMC 0x1B ← 0, then for ever: wait 300 s
(`KeDelayExecutionThread`, kernel mode, not alertable), SMC 0x02 ← 0x80 (power off). The boot goes no further; a pack put in meanwhile differs from the
boot pack and resets the console (spec 35 §6).

**Arming** (0x80014cc9, called by the XBE loader after the preload sections, spec 05 §4): marks "a title is loaded"; on cold boot for the dashboard with flag 8
clear → flags |= 8, 0x19 ← 1; returns "ejected before launch", which makes a non-dashboard load fail with 0xC000003A (→ plain dashboard).

**Ours** (`src/hardware/chipset/smbus.cpp`): same register traffic, done synchronously (polled SMBus) in the SCI DPC, like the reference's DPC-driven handling;
when a passive-level caller holds the SMBus the DPC retries 1 ms later from a timer. `HalInitiateShutdown` queues the DPC with the request and returns. (Until
milestone 13 a system thread did this; its 3-page stack counted against the title's memory, spec/stock/09 §7.) The disk standby is issued with polled port I/O.
xemu raises SMC events only from its UI, so the boot tests feed tray events to the handler directly and check that the SCI (PM-timer overflows) is delivered and
acknowledged.
