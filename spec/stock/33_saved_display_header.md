# Spec 33 — The saved display block's 0x40-byte header: what writes each dword, and who reads it (xboxkrnl 1.0.5838.1; 4627 and two XDK titles compared)

Clean-room behavioural spec. Sources: Ghidra 12.1.4 analysis (REA) of the shipped binaries below. Addresses are 5838 unless marked; 4627 addresses follow in
parentheses. No code is reproduced. Register and field names in parentheses are nouveau's / xemu's public names, used as labels only.

| Binary | Version | sha256 |
|---|---|---|
| `5838-unpacked/xboxkrnl.exe` (primary) | 1.0.5838.1 | 20adec79555237362a6df1838f69a12a1f7a4b614b099b6fa49889e0e96c1dde |
| `xboxkrnl-4627.exe` | 1.0.4627.1 | 6bf7aecdbea49ed67a44214366520b56649f6b395b75ff346d7dd3d7115c407f |
| Halo 2, the game's `default.xbe` (read from its disc image's XDVDFS root; 4 861 952 bytes; graphics library 1.0.5849) | XDK 5849 | ae485ae668199c33b40750f7742b63e109304b786f3227971e4bc0c1d428e840 |
| Brute Force, the game's `default.xbe` (same; 4 366 336 bytes; graphics library 1.0.5233) | XDK 5233 | ca4060343912df8a928b4b571b3f6a3178a92c9e8c1c830932547f8c088af968 |

The two XBEs were laid out at their base address 0x10000 (every section at its virtual address) and given a PE header so Ghidra could load them; title
addresses below are those virtual addresses. Kernel imports were identified through each XBE's kernel thunk table (retail-key-decoded address; Halo 2
0x00411520, Brute Force 0x00386340), one slot per ordinal:

| Ordinal | Export | Halo 2 slot | Brute Force slot |
|---|---|---|---|
| 1 | `AvGetSavedDataAddress` | 0x004116E8 | 0x00386358 |
| 2 | `AvSendTVEncoderOption` | 0x004116EC | 0x0038635C |
| 3 | `AvSetDisplayMode` | 0x004116F4 | 0x00386364 |
| 4 | `AvSetSavedDataAddress` | 0x004116F0 | 0x00386360 |
| 166 | `MmAllocateContiguousMemoryEx` | 0x00411560 | 0x0038636C |
| 171 | `MmFreeContiguousMemory` | 0x0041152C | 0x0038634C |
| 178 | `MmPersistContiguousMemory` | 0x00411520 | 0x00386354 |
| 180 | `MmQueryAllocationSize` | 0x00411564 | 0x00386350 |

What was searched:
- Both kernels: every occurrence of the dwords 0x81050001 and 0x01050001 in the image (5838: 0x80040D04, 0x80040D82 / 0x80040C32, 0x80040C80, and a data
  byte run in `.text` at 0x80011F8E that is not code; 4627: 0x80041464, 0x800414E2 / 0x80041392, 0x800413E0, data at 0x80011F96); every caller of the block
  builder and of the persist routine; the device-creation routine that builds the front buffers; the copy, wait, pitch and format helpers they call; the
  allocator `MmAllocateContiguousMemoryEx` (does it clear pages). The resident kernel's only reader of the block is the title-entry move (spec 28 §4.4), not
  repeated here.
- Both titles: every instruction that calls through the Get, Set and `AvSetDisplayMode` thunk slots (Halo 2: `AvGetSavedDataAddress` 0x003F8ADA, 0x003F9C7E, 0x003FC726,
  0x003FE4EC; `AvSetSavedDataAddress` 0x003F8AED, 0x003F8C13, 0x003F9CA2; `AvSetDisplayMode` 0x003F8BE2, 0x003F9C09 — Brute Force: Get 0x0036DECE,
  0x003748B6, 0x00376FF6; Set 0x0036DEF2; `AvSetDisplayMode` 0x0036DE59); no other instruction loads those slots except one that loads the
  `AvSendTVEncoderOption` slot into a register (Halo 2 0x003F9C1F, Brute Force 0x0036DE6F). Every occurrence of 0x81050001 in both images (Halo 2:
  0x003F8AA7 only; Brute Force: 0x000E982E, outside the graphics library, see §8.4). Kernel 5838: every caller of `AvGetSavedDataAddress` (0x8001EC34,
  0x8003DDF0, 0x8003ECB0, 0x80041000, 0x80046681).

## 1. Who makes a saved display block
| Maker | Routine | Called from | When |
|---|---|---|---|
| Kernel, boot animation | persist routine 0x8003ECB0 (0x8003F410) → block builder 0x80040D30 (0x80041490) | 0x80055ADA (0x800561D1), reached from 0x80055F60 after an event wait | last step of the cold-boot animation: a 100 × 17 linear X8R8G8B8 image (decoded from run-length data) is drawn straight onto the front buffer, then the front buffer is persisted |
| Kernel, fatal-error screen | same persist routine | 0x80054DDF (0x80055523) | after the error-code digits are drawn and presented; the routine then calls 0x80021DC0 (0x80021B78) with 0 (not followed further) |
| Title (XDK 5849, Halo 2) | persist routine 0x003F8AD0 → block builder 0x003F8A50 | the game's wrapper 0x0022376B (callers 0x002237D4, 0x0022387B, 0x002238F4; 0x002237D4 calls it just before launching another XBE on its disc) | on the title's request, before it launches another XBE |
| Title (XDK 5233, Brute Force) | none: the persist routine is not in the image (no 0x81050001 in its graphics library, `AvSetSavedDataAddress` called only with 0) | — | — |

## 2. The header (both kernels and the 5849 title library)
One contiguous allocation of **frame size + 0x40** bytes; the header is the first 0x40 bytes, the pixels start at block + 0x40.

| Offset | Dword | Value written by the builder | Changed later by | Value in the persisted boot-animation block (640 × 480, 32 bpp) |
|---|---|---|---|---|
| 0x00 | 0 | **0x81050001** (§3) | — | 0x81050001 |
| 0x04 | 1 | physical address of the pixels: (block + 0x40) masked with **0x03FFFFFF** (kernels) / **0x0FFFFFFF** (5849 title) | the kernel's title-entry move rebases it (spec 28 §4.4) | physical address of block + 0x40 (the block itself is page-aligned: the allocator rounds alignment 0x40 up to one page, §5.1 step 5) |
| 0x08 | 2 | **0** | **the GPU copy that fills the block** stores the device's current fence value here (§5.1) | a non-zero run-time fence number of the boot animation's device |
| 0x0C | 3 | format word (§4) | — | **0x0001122A** |
| 0x10 | 4 | size word (§4.3) | — | **0x271DF27F** |
| 0x14 | 5 | **0** (no parent surface) | — | 0 |
| 0x18–0x3F | 6–15 | **not written** | — | whatever the pages held before the allocation (§5.2) |

The builders write dword 0, then 1, 3, 4, 5, 2 (5838 0x80040D80–0x80040DA8; 4627 0x80041490; title 0x003F8A95–0x003F8AB8). The order has no effect.

## 3. Dword 0: the resource word
Read by the graphics libraries' reference and release logic (title 5849: release at 0x003FC720, destroy at 0x003FB520); the kernel never reads it.

| Bits | Value in the saved block | Meaning (as used by the release logic) |
|---|---|---|
| 0–15 | 1 | reference count; a release with count 1 destroys the resource, otherwise decrements |
| 16–18 | 5 | resource type: 5 = surface (tested as "word & 0x70000 = 0x50000"; for type 5 the release also follows dword 5, the parent) |
| 19–22 | 0 | a second count (tested as "word & 0x780000"; when non-zero a release only decrements) |
| 23 | 0 | — |
| 24 | 1 | set in every surface header the libraries build (also in device-owned front / back buffers and child surfaces, 0x01050001); meaning not determined |
| 25–30 | 0 | — |
| 31 | 1 | the surface **owns its pixel allocation**: on destroy, the pixel memory (dword 1 converted back to a cached virtual address) is freed only when bit 31 is set (title 0x003FB535 / 0x003FB54F) |

Surfaces whose header says 0x01050001 (bit 31 clear) borrow their memory: the device's front and back buffers (5838 0x80040C60, 4627 0x800413C0) and a
surface over memory a parent owns (dword 5 = parent; 4627 0x80041360, 5838 store at 0x80040C32). A stand-alone image surface (separate 0x18-byte header,
contiguous pixels; 5838 store at 0x80040D02, 4627 0x800413F0) and the saved block carry 0x81050001.

## 4. Dwords 3 and 4: the format and size words
Both come from one helper that builds every texture and surface header (5838 0x80042B10, 4627 0x80043270, title 5849 0x003FDE00). Its inputs: width,
height, depth, mip-level count, format code, pitch (0 = compute), a DMA-context flag, a cube-map flag, a volume flag. It returns the allocation size and the
two words. The block builders call it with depth 1, levels 1, the front buffer's format code, pitch 0, cube 0, volume 0 (kernel: context flag 1).

### 4.1 Dword 3, the format word
It is the **full 32-bit surface/texture format word** of a graphics-library surface, laid out like the NV2A texture-format method word (nouveau / xemu:
NV097_SET_TEXTURE_FORMAT). `AvSetDisplayMode`'s format argument is **not** stored; it is derived from bits 8–15 of this word (§4.2).

| Bits | Field (label) | Kernel value (boot animation) | 5849 title value | Rule |
|---|---|---|---|---|
| 0–1 | DMA context (CONTEXT_DMA) | **2** | **1** | kernel: 1 + (context flag ≠ 0), the block builder passes 1 → 2; title helper: always 1 |
| 2 | cube map (CUBEMAP_ENABLE) | 0 | 0 | set when the cube flag is set (the size is then rounded up to 128 bytes per face and multiplied by 6) |
| 3 | border source (BORDER_SOURCE) | 1 | 1 | always set |
| 4–7 | dimensionality (DIMENSIONALITY) | 2 | 2 | 2, or 3 when the volume flag is set |
| 8–15 | colour format code (COLOR) | **0x12** | front buffer's code | the format code given (§4.2) |
| 16–19 | mip levels (MIPMAP_LEVELS) | 1 | 1 | the level count given (0 → 1 for linear formats; computed for swizzled ones) |
| 20–23 | log2 width (BASE_SIZE_U) | 0 | 0 | 0 for linear formats; log2 of the width for swizzled / compressed ones |
| 24–27 | log2 height (BASE_SIZE_V) | 0 | 0 | as above, height |
| 28–31 | log2 depth (BASE_SIZE_P) | 0 | 0 | as above, depth |

Values for 640 × 480:
| Source | Format code | Dword 3 |
|---|---|---|
| Kernel boot animation (back buffer format 6 → front buffer 0x12, §5.3) | 0x12 (linear A8R8G8B8) | **0x0001122A** (both kernels) |
| Kernel fatal-error screen (back buffer format 7 → 0x1E) | 0x1E (linear X8R8G8B8) | 0x00011E2A (both kernels) |
| 5849 title, front buffer 0x12 / 0x1E / 0x11 (linear R5G6B5) | as the title's front buffer | 0x00011229 / 0x00011E29 / 0x00011129 |

"Linear" is decided per format code by a byte table (5838 0x800490F0, 4627 0x80049850, title 0x00403A50): bit 0 = swizzled, bits 2–5 = bits per pixel;
codes 0x0C, 0x0E and 0x0F (compressed) are also treated as non-linear. 0x12 and 0x1E: linear, 32 bits per pixel.

### 4.2 Format code → `AvSetDisplayMode` format
The persist routines pass byte 1 of the front buffer's format word through a fixed map (5838 0x80042330, 4627 0x80042A90, title 0x003FD780) and give the
result to `AvSetDisplayMode` as its format: 2 → 0x10, 3 → 0x1C, 5 → 0x11, 6 → 0x12, 7 → 0x1E, 0x2A → 0x2E, 0x2B → 0x2F, 0x2C → 0x30, 0x2D → 0x31; every
other code (0x12 and 0x1E included) unchanged. The device-creation routine uses the same map to turn the requested back-buffer format into the front
buffer's (linear) format code.

### 4.3 Dword 4, the size word
| Bits | Field | Unit | 640 × 480 × 32 bpp |
|---|---|---|---|
| 0–11 | width − 1 | pixels | 639 = 0x27F |
| 12–23 | height − 1 | lines | 479 = 0x1DF |
| 24–31 | pitch / 64 − 1 | 64-byte units | 2560 / 64 − 1 = 39 = 0x27 |
| | **dword 4** | | **0x271DF27F** (both kernels and the 5849 title library) |

- Pitch: the block builders pass pitch 0, so the helper computes it as bits-per-pixel × width / 8, rounded **up** to a multiple of 64 bytes (640 × 32 bpp →
  2560). The block's pitch is therefore the minimum pitch, whatever the front buffer's own pitch was (the device's back buffers, which are also its front
  buffers when there is no multisampling, take the first entry ≥ the minimum from a 16-entry pitch list, 5838 0x80049338; for 640 × 32 bpp that is also
  2560).
- Swizzled or compressed formats: the size word is **0** and readers take the width and height from the format word's log2 fields (bits 20–23, 24–27)
  instead. The persist routines and the pitch helper (5838 0x8003E0E0, 4627 0x8003E840, title 0x003F7600) handle both forms.
- Field widths limit a surface to 4096 × 4096 and a pitch to 16 384 bytes.

## 5. How the header is filled and persisted (both kernels; 5838 addresses, 4627 in parentheses)
### 5.1 The persist routine 0x8003ECB0 (0x8003F410)
| # | Step | Detail |
|---|---|---|
| 1 | Drop any saved display | `AvGetSavedDataAddress()`; if non-zero: `MmFreeContiguousMemory(old)`, `AvSetSavedDataAddress(0)`. Unconditional, before any check; the old block is **not** un-persisted first. |
| 2 | Device check | device (global 0x8004CEB0 (0x8004D610)) field +0x408 = 0 → return **0x80004005** (nothing made). |
| 3 | Wait for the pending flip | spin while the display state's pending-flip slot is non-zero (0x80045390 (0x80045AF0) on device + 0x2308: the dword at + 0x1B4 + 8 × index, index at + 0x1DC). No time-out. Inferred: no flip is waiting for a vertical blank. |
| 4 | Read the front buffer | the device's embedded front-buffer surface at device + 0x2168: format code = byte 1 of its format word (+0x2175); width / height from its size word (+0x2178), or from the log2 fields when the size word is 0. |
| 5 | Build the block | 0x80040D30 (0x80041490), §2: `MmAllocateContiguousMemoryEx(size + 0x40, 0, 0x03FFB000, 0x40, 0x404)` — lowest 0, highest 0x03FFB000, alignment 0x40 (the allocator rounds it up to one page), protect PAGE_READWRITE \| PAGE_WRITECOMBINE; top-down. Null → return **0x8007000E**. |
| 6 | Copy the picture | the library's surface-copy routine 0x8003E460 (0x8003EBC0) with no rectangles: the whole front buffer is copied by the GPU into block + 0x40 (it reads the source's format byte and both pitches, the source's and the block's dword 1). At its end it stores the device's current fence value (device + 0x1C) into **dword 2** of both surfaces (into the parent's dword 2 when a surface's dword 5 is non-zero). |
| 7 | Wait for the GPU | 0x800421A0 (0x80042900): wait until the GPU has passed that fence. |
| 8 | Point the display at the block | `AvSetDisplayMode(register base (device + 0x2308), step, current mode word (device + 0x2314), map(format code) (§4.2), pitch from the block's dword 4 ((bits 24–31) + 1) × 64, block's dword 1)`, repeated while it returns non-zero (it returns 0). Same mode word → the "same mode" path (spec 22 §2.2: 0x680600, CR13 / CR19 / CR28, **0x600800 ← block's dword 1**, encoder options 0x0B / 0x0E). No other PCRTC write. |
| 9 | Persist and publish | `MmPersistContiguousMemory(block, MmQueryAllocationSize(block), TRUE)`; `AvSetSavedDataAddress(block)`; return 0. |

### 5.2 Bytes 0x18–0x3F
Never written by any builder or by the copy. `MmAllocateContiguousMemoryEx` (5838 0x8001DE22) takes free pages off the free lists (0x8001FB7A) and moves the
contents of in-use unlocked pages away (0x8001FD74); it does not clear pages. So header bytes 0x18–0x3F hold whatever the page held before (stale data, not
zero). The kernel's move (spec 28 §4.4) copies them along unchanged.

### 5.3 Where the front buffer's format comes from
The boot animation creates its device (5838 0x800572E4 → 0x8003C400 → 0x800414C0 → surfaces 0x80041100; 4627 0x80057A5A → … 0x80041860) with
640 × 480, back-buffer format 6, one back buffer, multisample type 0x2021 (spec 22 §8.2). Multisampling makes the device build separate front buffers at
device + 0x2168 (+ 0x18 each), 640 × 480, format map(6) = **0x12**, pitch 0 (minimum, 2560), through the same helper with the same flags: their format word is
0x0001122A and size word 0x271DF27F, with dword 0 = 0x01050001. The block built from them gets the same two words. The fatal-error device (5838 0x80054B86,
4627 0x800552CA) asks for 640 × 480, format 7, no multisampling: its front buffer is the second of the back-buffer array (device + 0x2150 + 0x18), format
0x1E, pitch from the tile list (2560).

## 6. In short
1. **Dword 3 = 0x0001122A** for the boot animation in both kernels: the graphics library's surface format word (NV2A texture-format layout): DMA context 2
   (bits 0–1), border source 1 (bit 3), dimensionality 2 (bits 4–7), format code **0x12** (bits 8–15), one mip level (bits 16–19), log2 sizes 0 (linear).
   `AvSetDisplayMode`'s 0x12 is bits 8–15 passed through the map of §4.2. (Fatal-error screen: 0x00011E2A.)
2. **Dword 4 = 0x271DF27F**: bits 0–11 width − 1, bits 12–23 height − 1, bits 24–31 pitch / 64 − 1. **Dword 2** is 0 when built, then the device's fence
   value from the copy (non-zero). **Dword 5 = 0** (parent pointer, none). **0x18–0x3F**: not written, stale page contents.
3. Titles' graphics libraries read nothing of the header of a block they did not make (§7, §8).

## 7. Readers of a saved block the reader did not make
| Reader | Reads | Header dwords read |
|---|---|---|
| Kernel title-entry move, every boot (spec 28 §4.4) | dword 1 (rebased, written to PCRTC 0x600800) | 1 |
| Kernel boot animation, first presented frame (5838 0x8003DDF0; 4627 0x8003E550) | pointer only: `MmQueryAllocationSize`, `MmPersistContiguousMemory(…, FALSE)`, `MmFreeContiguousMemory`, `AvSetSavedDataAddress(0)` (spec 22 §8.1) | none |
| Kernel persist routine, step 1 (§5.1) | pointer only: freed | none |
| Kernel library, frame-buffer release 0x80041000 and GPU shut-down 0x80046681 (5838) | pointer only: zero → `AvSendTVEncoderOption(base, 9, 1, 0)` (screen off); non-zero → screen left on | none |
| 5849 / 5233 title libraries (§8.1) | pointer only | none |

No code in either kernel or either title reads dword 0, 2, 3, 4 or 5, or bytes 0x18–0x3F, of a saved block it did not build itself. The only header
reads of the format and size words are by the persist routines on their own new block (steps 6 and 8 of §5.1, steps 6 and 8 of §8.2).

## 8. The titles' graphics libraries
### 8.1 Every place that reads `AvGetSavedDataAddress` (Halo 2, 5849; Brute Force, 5233: same code at the addresses in brackets)
| # | Where | When | What it does with the block |
|---|---|---|---|
| 1 | 0x003F9C7E in 0x003F9B80 [0x0036DECE in 0x0036DDD0] | **the first presented frame**: called from the present path 0x003F9CC0 while the device's "display not yet set" flag (device + 0x1DE0 [+0x1980]) is set | non-zero → `MmPersistContiguousMemory(block, MmQueryAllocationSize(block), FALSE)`, `MmFreeContiguousMemory(block)`, `AvSetSavedDataAddress(0)`. Header not read. Full sequence below. |
| 2 | 0x003FC726 in 0x003FC720 [0x00376FF6 in 0x00376FF0] | release of the device's frame buffers (from 0x003F77C0 and the device release 0x003FC530) | only tested for zero: zero → `AvSendTVEncoderOption(register base, 9, 1, 0)` (screen off, SR01 ← 0x21); non-zero → the screen is left on, showing the saved picture. |
| 3 | 0x003FE4EC in 0x003FE4CB [0x003748B6 in 0x00374895] | GPU shut-down at device release (from 0x003FC530) | same zero test and screen-off as #2; then the GPU is idled, PFB 0x100200 / 0x100204 and PMC 0x200 / 0x140 restored, the shut-down notification removed (`HalRegisterShutdownNotification`, ordinal 47, with FALSE) and the interrupt disconnected (`KeDisconnectInterrupt`, ordinal 100). |
| 4 | 0x003F8ADA in 0x003F8AD0 (5849 only) | the title's own persist routine (§8.2) | non-zero → `MmFreeContiguousMemory(old)`, `AvSetSavedDataAddress(0)` (not un-persisted first). |

The first-present routine 0x003F9B80 [0x0036DDD0], in order:
1. Wait until the GPU has passed the device's fence (0x003FA970 (fence, 2)).
2. Pitch = device + 0x1C2C [+0x17CC], halved when device flag bit 24 (device + 0x1DDC [+0x197C]) is set; format = device + 0x1C34 [+0x17D4]; mode word =
   device + 0x1C30 [+0x17D0]; register base = device + 0x1C28 [+0x17C8]; frame buffer = dword 1 of the current front-buffer surface (pointer at device +
   0x1A18 [+0x15C4]).
3. Repeat: clear the vertical-blank event (device + 0x1DBC [+0x195C]), `KeWaitForSingleObject` on it, `AvSetDisplayMode(register base, step, mode word,
   format, pitch, frame buffer)`, until it returns 0.
4. Flag bit 24 set → `AvSendTVEncoderOption(base, 0x0B, 0, 0)`. Then `AvSendTVEncoderOption(base, 0x0F, 0, &field)`; the device's field counter
   (+0x1DE8 [+0x1988]) is stepped by one if its bit 0 equals the field read.
5. Two flip-state globals ← 0 (0x0040863C / 0x00408640 [0x0037B830 / 0x0037B834]); helper 0x003FEA5B [0x00374E25] (writes PRAMDAC 0x680680 / 0x6806A0
   for NV2A rows 0x0F, 0x10, 0x12 of the mode word; not studied further).
6. Saved block released as in #1 of the table.
7. `AvSendTVEncoderOption(base, 9, 0, 0)`: screen on (SR01 ← 0x01).
8. "Display not yet set" flag ← 0.

So in these libraries `AvSetDisplayMode` is called **only** at the first presented frame (and by the persist routine), never at device creation: the saved
picture stays on screen, untouched, from the title's start until its first frame is presented, and the block is released in the same step that switches the
scan-out to the title's front buffer. Nothing of the saved block's header is used for that.

### 8.2 The 5849 title library's own persist routine 0x003F8AD0
| # | Step | Detail / difference from the kernel (§5.1) |
|---|---|---|
| 1 | Drop any saved display | as kernel step 1 (`MmFreeContiguousMemory`, `AvSetSavedDataAddress(0)`, no un-persist). |
| 2 | Device check | device (global 0x00407488) + 0x938 = 0 → return 0x80004005. |
| 3 | Wait for the pending flip | spin while the dword at device + 0x1D9C or + 0x1DA8 (chosen by bit 0 of device + 0x1DE4) is non-zero. No time-out. |
| 4 | Read the front buffer | the surface the pointer at device + 0x1A18 names: format code = byte 1 of its dword 3; width / height from its dword 4 (log2 fields if 0). |
| 5 | Build the block 0x003F8A50 | `MmAllocateContiguousMemoryEx(size + 0x40, 0, **0x07FFFFFF**, 0x40, 0x404)`; null → return **0x80004005**. Header as §2, with dword 1 masked **0x0FFFFFFF** and dword 3's bits 0–1 = **1** (§4.1). For a 640 × 480 front buffer of format 0x1E: dword 3 = 0x00011E29, dword 4 = 0x271DF27F. |
| 6 | Copy the picture | surface-copy routine 0x003F7CA0 with no rectangles (GPU blit); at its end dword 2 of the block (and of the front buffer) ← device fence (device + 0x2C). |
| 7 | Wait for the GPU | 0x003FA970 (fence, 2). |
| 8 | Point the display at the block | `AvSetDisplayMode(*(device + 0x1C28), step, mode word (device + 0x1C30), map(format code), ((block dword 4 bits 24–31) + 1) × 64, block dword 1)` until 0. No direct PCRTC write. |
| 9 | Flip state | the two flip-state globals ← 0; helper 0x003FEA5B (as §8.1 step 5). |
| 10 | Persist and publish | `MmPersistContiguousMemory(block, MmQueryAllocationSize(block), TRUE)`; `AvSetSavedDataAddress(block)`; return 0. |

### 8.3 Header written by each maker
| Dword | Kernel 4627 / 5838 | Title library 5849 |
|---|---|---|
| 0 | 0x81050001 | 0x81050001 |
| 1 | (block + 0x40) & 0x03FFFFFF | (block + 0x40) & 0x0FFFFFFF |
| 2 | 0, then the copy's fence value | 0, then the copy's fence value |
| 3 | format word, bits 0–1 = 2 (boot animation 0x0001122A) | format word, bits 0–1 = 1 (e.g. 0x00011E29) |
| 4 | size word (0x271DF27F) | size word (0x271DF27F for 640 × 480 × 32 bpp) |
| 5 | 0 | 0 |
| 0x18–0x3F | not written | not written |
| Allocation | highest 0x03FFB000, alignment 0x40, protect 0x404 | highest 0x07FFFFFF, alignment 0x40, protect 0x404 |
| Failure codes | 0x80004005 (no device), 0x8007000E (no memory) | 0x80004005 for both |

### 8.4 Corroboration in game code
Code in Brute Force's `.text` section, outside its graphics library's `D3D` section (owner not identified), builds a surface header by hand at
0x000E982B for a square surface: dword 0 = 0x81050001, dword 3 = 0x00011E29 (format 0x1E, one level, 2-D, context 1, border bit), dword 4 = side − 1 in
bits 0–11 and 12–23 and pitch / 64 − 1 in bits 24–31, the pitch being 4 × side rounded up to a multiple of 64 (at least 64): the same encodings as §3–§4.

## 9. 4627 against 5838
| Item | 4627 | 5838 |
|---|---|---|
| Block builder | 0x80041490 | 0x80040D30 — identical arguments, values and write order |
| Format / size helper, format table | 0x80043270, 0x80049850 | 0x80042B10, 0x800490F0 — identical logic and entries for the codes used |
| Persist routine | 0x8003F410 | 0x8003ECB0 — identical steps |
| Boot-animation device parameters | 0x80057A5A: 640 × 480, format 6, multisample 0x2021 | 0x800572E4: same |
| Fatal-error device parameters | 0x800552CA: 640 × 480, format 7, no multisampling | 0x80054B86: same |
| Dword 3 / dword 4 (boot animation) | 0x0001122A / 0x271DF27F | 0x0001122A / 0x271DF27F |

## 10. Unknown / not studied
- The meaning of dword 0 bit 24 (set in every surface header both libraries build).
- The exact meaning of the device fields tested in step 2 (kernel + 0x408, title + 0x938) and of the pending-flip slots of step 3 (inferred from use only).
- What the PRAMDAC helper 0x003FEA5B is for (it is not part of the header); the flag byte it tests (0x80000143 bit 1) was not identified.
- Other XDK versions' libraries (only 5233 and 5849 were read); whether any title library reads a saved block's dwords 3 / 4 (none in these two).
- The value of dword 2 in a persisted block is a run-time fence number; its exact value was not observed on hardware or xemu.

## 11. Ours
OXOS's boot splash leaves its last picture as the saved display for the first title (spec/oxos_internal/00 §3, 2026-12-09), with the kernel's header of §2
and §4: dword 0 = 0x81050001, dword 1 = the pixels' physical address (block + 0x40), dword 3 = 0x0001122A, dword 4 = 0x271DF27F, dwords 2 and 5 and bytes
0x18–0x3F = 0. The picture is copied by the CPU (no fence value in dword 2), and the display is pointed at the block by PCRTC_START, latched at the next
vertical blank (the mode and pitch are already the splash's, so no `AvSetDisplayMode`); then `MmPersistContiguousMemory(block, size, TRUE)` and
`AvSetSavedDataAddress(block)`. Before the title starts the block moves low like any saved display (spec 28 §9).
