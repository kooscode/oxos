# Spec 09 — Memory manager (xboxkrnl 1.0.4627.1, 64 MB retail)

Clean-room behavioural spec. Evidence: batch_decompile `ev_1928c381…` (MmInitSystem physical init, MmAllocateContiguousMemoryEx, MmGetPhysicalAddress,
MmCreateKernelStack), `ev_ef3f9b35…` (system-PTE allocator, MmAllocateSystemMemory, MmMapIoSpace, MmFreeContiguousMemory, free-list helpers), `ev_dc8155bd…`
(protect→PTE, MmPersistContiguousMemory, MmQueryAllocationSize, MmLockUnlockPhysicalPage, MmClaimGpuInstanceMemory, ExQueryPoolBlockSize), objdump of
ExAllocatePoolWithTag, the system-PTE descriptor at 0x800360F0, MmGlobalData, and a live dump of the 2BL page directory. Virtual memory: batch_decompile
`ev_e049cd4d…` (NtAllocateVirtualMemory, NtFreeVirtualMemory). **Status: implemented (2c parts 1 and 2).**

## 1. Hand-off from the 2BL
- Page directory at physical 0xF000 (CR3), self-mapped at PDE 0x300 (0xC0300000). **Only 4 MB large pages** (0xE3): 0–256 MB identity at VA 0 and at 0x80000000;
  NV2A (0xFD000000) uncached; flash 0xFFC00000.

## 2. Physical layout and the 0x80000000 mapping
| Physical | Use | PTE at 0x83FF0000[pfn] |
|---|---|---|
| 0x00000–0x0FFFF | reserved; page 0 and the page directory (0xF000) | page 0 = 0x663, page 0xF = 0xF663 |
| 0x10000–end of image | kernel | pa\|0x463; .text pages read-only (RW bit cleared) |
| image end – 0x3FDFFFF | free (free-list encoded in the not-present PTEs) | — |
| 0x3FE0000–0x3FEFFFF | GPU instance memory (64 KB initial claim) | pa\|0x7B (uncached) |
| 0x3FF0000–0x3FFFFFF | page tables for VA 0x80000000–0x83FFFFFF | pa\|0x463 |
- VA **0x80000000 + PA** maps all 64 MB with **4 KB PTEs**. The PTE array (16 K entries) is itself at VA 0x83FF0000.
- PDE changes: 0x200–0x20F point at those page tables; 0x210–0x23F cleared (no RAM above 64 MB in this kernel; 128 MB: §10); 0x000–0x1FF cleared (user space);
  0x3C0–0x3DF = 4 MB write-through (0xF0000000–0xF7FFFFFF, 0xEB); 0x3E0–0x3FE = 4 MB uncached (0xF8000000–0xFFBFFFFF, 0xFB; 31 entries, the loop
  ends at PDE 0x3FE inclusive: 4627 0x8001E8D7, 5838 0x8001EADE). The reference clears PDE 0x3FF (flash). Ours clears it too
  (spec/oxos_internal/13).
- Pages 1–14 (below the page directory) are free in the reference: the LaunchDataPage is moved there before a title starts (spec 05 §5). Ours matches since
  milestone 5e.
- PTE software bits: **bit 9 = last page of an allocation**, **bit 10 = persist across quick reboot**.

## 3. Protection → PTE (MiProtectToPte)
Only PAGE_READONLY (2), PAGE_READWRITE (4), PAGE_NOCACHE (0x200) and PAGE_WRITECOMBINE (0x400) are accepted. Anything else makes the call fail (returns NULL /
does nothing). RO → 0x61, RW → 0x63; NOCACHE → |0x10 (PCD); WRITECOMBINE → |0x08 (PWT).

## 4. APIs
- `MmAllocateContiguousMemoryEx(size, low, high, align, protect)`:
  - high is capped at PFN 0x3FDF (below the GPU instance memory); a low above it is lowered to it, so the result can then lie below the requested low (only the
    highest page qualifies)
  - finds a run that starts on an `align` boundary and whose pages are free or in use but unlocked, from the top down; pages in use are moved out of the
    way (§8). **Where it looks:** the first place is `high + 1` rounded down to `align`, less the run's length rounded up to `align`; when a page of that
    place cannot be taken, the next place is that page rounded down to `align`, less the same rounded length. A run whose length is no multiple of `align`
    so lies one alignment step below the highest place it would fit. Observed on the 4627 kernel with OXOS's conformance title
    (`mm.contiguous.range_and_alignment`): below 0x01FF6000, 3 and 19 pages aligned to 64 KB lie at 0x01FE0000 and 0x01FD0000, 3 pages aligned to 16 KB at
    0x01FF0000, 3 pages with no alignment at 0x01FF3000. (Until 2026-12-11 this section said "the highest run", and OXOS put the two 64 KB ones one step
    higher.)
  - maps them with the protection bits and sets bit 9 on the last page
  - flushes caches for NOCACHE/WRITECOMBINE
  - returns **0x80000000 | PA**
  - the reference also has a protect flag 0x800 (PAGE_OLD_VIDEO in the public headers) that adds 0x40000 to the page frame (a physical alias above
    1 GB). Observed on the 4627 kernel with OXOS's conformance title (`mm.contiguous.old_video_flag`): the call returns memory at 0x8xxxxxxx that reads
    back as PAGE_READWRITE, and `MmGetPhysicalAddress` of it is 0x40000000 above its place. OXOS takes the flag and maps the frame itself (until
    2026-12-11 it returned nothing)
- `MmAllocateContiguousMemory(size)` = Ex(size, 0, ~0, 0, PAGE_READWRITE).
- `MmFreeContiguousMemory(va)`: free pages up to and including the bit-9 page, with invlpg.
- `MmQueryAllocationSize(va)`: at DISPATCH_LEVEL, count PTEs up to bit 9 → bytes (no bound: the caller passes the base of a live allocation).
  `MmPersistContiguousMemory(va, size, b)`: set/clear bit 10.
- `MmGetPhysicalAddress(va)`: PDE (large → 4 MB frame) / PTE walk; 0 if not present. `MmIsAddressValid`: same walk.
- **System PTE range 0xD0000000–0xEFFFFFFF** (descriptor at 0x800360F0: PTEs 0xC0340000–0xC03C0000). Page tables are created on demand.
  - `MmAllocateSystemMemory(size, protect)`: one physical page per PTE, last PTE bit 9.
    `MmFreeSystemMemory(va, size)` (4627 0x8001E7FC, 5838 0x8001EA03), at DISPATCH_LEVEL: with size ≠ 0, the present PTEs of ⌈size / 4096⌉ pages from
    va's page are cleared and their pages freed; with **size 0**, every PTE from va's page up to and including the one with bit 9 (the allocation's last
    page). The PTEs walked go back to the system PTE range; returns their count. `ExFreePool` frees a page-aligned block the same way (size 0).
  - `MmCreateKernelStack(size, debugger)`: size + 1 guard PTE (not present) below; returns base+0x1000+size (the stack top). `MmDeleteKernelStack(base, limit)`.
  - `MmMapIoSpace(pa, size, protect)`:
    - protect == RW|NOCACHE with pa in [0xF8000000, 0xFFC00000) → return pa (already large-page mapped)
    - protect == RW|WRITECOMBINE with pa in [0xF0000000, 0xF8000000) → flush caches, return pa
    - otherwise map system PTEs and return va + (pa & 0xFFF)
    `MmUnmapIoSpace` only unmaps addresses inside the system range.
- `MmLockUnlockPhysicalPage(pa, unlock)` / `MmLockUnlockBufferPages`: per-page lock counts (steps of 2, §8). A page in use with a non-zero count is
  never moved: a contiguous request treats it as taken (§4, §8); an unlocked page in use can be moved to make room for one.
- `MmClaimGpuInstanceMemory(size, *padding)`: *padding = 0x10000. Unless size == ~0, frees the pages between the old and new claim; the region grows down from
  0x3FF0000. Returns **0x83FF0000** (0x84000000 − padding).

## 5. Executive pool
- `ExAllocatePoolWithTag(size, tag)`: **size > 0xFD8 → whole pages** from system memory (page-aligned pointer).
  Smaller requests use small blocks: **8-byte header** {PreviousSize, PoolIndex, PoolType, **BlockSize (32-byte units, header included)**, Tag}, so returned
  pointers are 8-byte aligned (≡ 8 mod 32).
- `ExQueryPoolBlockSize(p)`: page-aligned → MmQueryAllocationSize; else BlockSize × 32 − 8.
- `ExAllocatePool(size)` uses tag 'None'. `ExFreePool`: page-aligned → MmFreeSystemMemory, else return the block.
- Small blocks (evidence: batch_decompile of ExAllocatePoolWithTag 0x80012e11, ExFreePool 0x80012fc8, pool init 0x80012dc2, S-list push 0x80012c84; data at
  0x80036328–0x80036810):
  - units = (size + 0x27) >> 5. Header: PoolIndex **0x80** while handed out, PoolType 1 in use / 0 free, PreviousSize = units of the block in front in the same
    page (0 at a page start). A free block holds a LIST_ENTRY after its header. On allocation the tag is stored and the first 8 body bytes are cleared.
  - **Lookaside lists** for units 1–8 (descriptor 0x18 bytes: S-list header, max depth 2 set at init, total allocations and hits). Allocation pops one first (no
    lock); ExFreePool pushes the block while the list's depth is below 2 (the block keeps PoolType 1, PoolIndex 0).
  - **Free lists**: 128 list heads; list *i* holds free blocks of *i* + 1 units. An allocation of *n* units takes the first block of the first non-empty list
    from *n* up (so always a larger block), else maps a new page, which becomes one free 128-unit block. Splitting: a block at a page start (PreviousSize 0)
    gives its front, the rest following; any other block gives its end and stays in place, smaller. The block after the split pair learns its PreviousSize
    (unless at a page end); the free part goes to the tail of its list.
  - ExFreePool bug-checks **0xC2 (7, 0x376, header, block)** when PoolIndex is not 0x80, then clears it. It merges with a free block behind it (unless at a page
    end) and in front of it (PreviousSize ≠ 0). A block that then spans its whole page goes back to the memory manager; otherwise it is inserted at the tail of
    its list if merged (the block behind learns the new PreviousSize), at the head if not.
  - All of it except the lookaside lists runs at DISPATCH_LEVEL, page mapping included.

## 6. Title virtual memory (user range 0x00010000–0x7FFDFFFF)
- `NtAllocateVirtualMemory(*Base, ZeroBits, *Size, Type, Protect)`:
  - **Validation**, in this order: ZeroBits ≤ 21; Type ⊆ {COMMIT 0x1000, RESERVE 0x2000, RESET 0x80000, TOP_DOWN 0x100000, **NOZERO 0x800000**} (any
    other bit, 0x400000 included, is refused) and must include COMMIT, RESERVE or RESET; RESET is only allowed on its own (all three →
    STATUS_INVALID_PARAMETER); a bad protection → STATUS_INVALID_PAGE_PROTECTION; then Base > 0x7FFDFFFF, size 0, or a size past 0x7FFE0000 →
    STATUS_INVALID_PARAMETER (4627 0x8001EEAC, 5838 0x8001F0EB).
  - **Reserve** (base 0 or MEM_RESERVE):
    - with base 0, the size is rounded to pages and placed on a **64 KB** boundary, bottom-up or top-down (MEM_TOP_DOWN), below 0x7FFDFFFF or, with
      ZeroBits, below 0xFFFFFFFF >> ZeroBits (ZeroBits 1 with base 0 → STATUS_INVALID_PARAMETER); no room → STATUS_NO_MEMORY (0xC0000017)
    - bottom-up is next-fit from a free hint (4627 0x800203AE, the hint at 0x8003AB7C = MmGlobalData's VadFreeHint): with ZeroBits 0 and a hint, the
      first 64 KB boundary after the hint region is taken when the size is smaller than the gap to the next region (or to 0x7FFF0000). Otherwise
      first fit from the bottom (0x80020120): 0x10000 when the size in pages is smaller than the lowest region's start page − 0x10 (the hint is then
      cleared), else the first 64 KB boundary after a region whose gap to the next region holds the size, else the one after the last region; the
      region the new one follows becomes the hint.
    - a new region (explicit bases included) becomes the hint when it starts at most 16 pages after the hint region's end; when the hint region is
      released, its predecessor in address order becomes the hint. So after a free that is not of the newest region, a smaller reservation goes after
      the newest region, not into the hole.
    - top-down, the first place tried is `limit − size` rounded down to 64 KB (not `limit + 1 − size`), then each 64 KB boundary below it: a size that
      is a multiple of 64 KB leaves the highest 64 KB free, and a later, smaller request gets it. Observed on the 4627 kernel with OXOS's conformance
      title (`mm.virtual.top_down`): 64 KB, 64 KB, one page and 96 KB reserved in that order lie at 0x7FFC0000, 0x7FFB0000, 0x7FFD0000 and 0x7FF90000.
      (OXOS started one byte higher until 2026-12-11, which put the first three at 0x7FFD0000, 0x7FFC0000 and 0x7FFB0000.)
      With no region reserved at all the first place is (`limit + 1 − size`) rounded down to 64 KB (4627 0x8002020A, 5838 0x80020470).
    - the ZeroBits limit counts with base 0 only: a reservation at an explicit base succeeds with ZeroBits 1 (observed with the same title,
      `mm.virtual.allocate_statuses`; OXOS answered STATUS_INVALID_PARAMETER until 2026-12-11)
    - with an explicit base, the base is rounded down to 64 KB; an overlap → STATUS_CONFLICTING_ADDRESSES (0xC0000018)
    - a VAD records the range (pool tag 'VadS'), and `VirtualMemoryBytesReserved` grows
  - **Commit:**
    - the range must lie inside one VAD, otherwise STATUS_CONFLICTING_ADDRESSES; MEM_RESET is a no-op success
    - pages needed = uncommitted pages in the range + page tables to be created; more than AvailablePages → STATUS_NO_MEMORY (no reserve is kept: titles such as
      Halo 2 commit down to the last free pages)
    - page tables are created on demand (PDE flags 0x67)
    - new pages are zeroed unless MEM_NOZERO is given
    - already-committed pages take the new protection
    - caches are flushed for NOCACHE/WRITECOMBINE
    Returns the page-aligned base and size.
- `NtFreeVirtualMemory(*Base, *Size, Type)` (4627 0x8001F2E0, 5838 0x8001F51F):
  - **Validation:** Type must be exactly DECOMMIT (0x4000) or RELEASE (0x8000); `*Base` above 0x7FFEFFFF or `*Size` past 0x7FFEFFFF →
    STATUS_INVALID_PARAMETER. The range is `*Base` rounded down to a page up to (`*Base` + `*Size` − 1) | 0xFFF. No VAD holding its start →
    STATUS_MEMORY_NOT_ALLOCATED (0xC00000A0); range past the VAD end → STATUS_UNABLE_TO_FREE_VM (0xC000001A).
  - **Size 0 with RELEASE:** the whole VAD; the base must lie in the VAD's first page (else STATUS_FREE_VM_NOT_AT_BASE 0xC000009F).
  - **Size 0 with DECOMMIT** is not widened: with a page-aligned base the range is empty, nothing is decommitted and `*Size` comes back 0; with an
    unaligned base only the base's page is decommitted (`*Size` 0x1000). (Desktop NT decommits the whole region here; the Xbox kernel does not.)
  - RELEASE removes, trims or splits the VAD (a split that cannot get its second VAD → STATUS_INSUFFICIENT_RESOURCES 0xC000009A, nothing changed).
    Freeing decommits every committed page of the range, and a page table is released when its last PTE goes. Returns the page-aligned base and size.
- `NtQueryVirtualMemory(base, MEMORY_BASIC_INFORMATION*)`:
  - inside a VAD: the run of pages with the same state and protection (Type MEM_PRIVATE, AllocationBase = VAD start)
  - outside: MEM_FREE up to the next VAD
- `NtProtectVirtualMemory(*Base, *Size, New, *Old)` (4627 0x8001ED29, 5838 0x8001EF68): New is checked first (a protection §6 refuses →
  STATUS_INVALID_PAGE_PROTECTION); `*Base` above 0x7FFEFFFF, a size past it, or size 0 → STATUS_INVALID_PARAMETER; the page-rounded range must lie
  inside one VAD (else STATUS_CONFLICTING_ADDRESSES 0xC0000018) and every page must be committed (else STATUS_NOT_COMMITTED 0xC000002D). At
  DISPATCH_LEVEL every page whose protection differs from New takes it; caches are flushed for NOCACHE/WRITECOMBINE. `*Old` is the old protection of
  the first page, in address order, that differed from New; when none differed it is New as the PTE holds it. It is read back from the PTE, so it is
  PAGE_READONLY or PAGE_READWRITE (never an EXECUTE_ form), PAGE_NOACCESS, or with PAGE_GUARD, PAGE_NOCACHE or PAGE_WRITECOMBINE.
  Returns the page-aligned base and size.
- `MmQueryStatistics(MM_STATISTICS*)` (4627 0x8001E547): Length must equal 0x24 (else STATUS_INVALID_PARAMETER). Filled at DISPATCH_LEVEL: +4 total
  pages, +8 available pages, +0xC committed VM bytes ((VM + image pages) × 4096), +0x10 reserved VM bytes, +0x14 cache pages, +0x18 pool pages, +0x1C
  stack pages, +0x20 image pages (usage counts of §8).
- `MmGlobalData` (ordinal 102): a table of pointers into Mm internals for debug tools.
- VM protections (4627 0x8001E3E4, table 0x80010CF4; 5838 0x8001E59A): exactly one of NOACCESS, READONLY, READWRITE, EXECUTE, EXECUTE_READ,
  EXECUTE_READWRITE; WRITECOPY and EXECUTE_WRITECOPY, two of them together, none, a bit above 0x400, NOCACHE with WRITECOMBINE, and NOACCESS with
  GUARD, NOCACHE or WRITECOMBINE → STATUS_INVALID_PAGE_PROTECTION. NOACCESS → committed but not present; READONLY/EXECUTE/EXECUTE_READ → RO;
  READWRITE/EXECUTE_READWRITE → RW; plus NOCACHE (PCD) / WRITECOMBINE (PWT). Pages committed with an EXECUTE protection count as image pages
  (usage 7), the rest as VM pages (usage 5). The queries read the PTE back, so they report READONLY or READWRITE, never an EXECUTE form.
  GUARD: the page is committed not present, with bit 9 of its PTE as the guard mark; its first
    touch takes the mark off, makes the page present and raises STATUS_GUARD_PAGE_VIOLATION (0x80000001) with the write flag and the address
    (spec/stock/30 §11.3), and until then the protection queries report the base protection with PAGE_GUARD (spec/stock/27 §4; observed on the 4627
    kernel with OXOS's conformance title, `mm.virtual.protections_reported`: 0x104 and 0x102). OXOS does the same from 2026-12-11 (before, it
    accepted the flag and made an ordinary page). With PAGE_NOACCESS the stock kernel refuses the pair (0xC0000045); OXOS makes a no-access page.

## 7. Memory budget at the title's entry point (milestone 13)
Evidence: `ev_e3d73cd7…` (0x800557f4, physical init), `ev_c2735117…` (MmAllocateContiguousMemoryEx, MmQueryStatistics, MmFreeContiguousMemory), `ev_18eb456e…`
(free-list routines), objdump of the stack creation sites (0x8001c73d, 0x80021cb6, 0x80055fe5). Measurements: xemu 0.8.136, retail BIOS vs ours, stopped by a
hardware breakpoint on the `call [0x10128]` that enters the title (stock 0x800158da), PTE array and Mm counters read through the gdb stub (scratch tool
`mmstat.py`).

**Reference behaviour.**
- Physical pages the kernel keeps for itself (observed, 0x800557f4): page 0 (0x663), the page directory (page 0xF, 0xF663), the kernel image from 0x10000
  (pa|0x463, .text read-only; **45 pages** once INIT is freed), the GPU instance memory 0x3FE0000–0x3FEFFFF (16 pages, pa|0x7B) and the 16 page tables at
  0x3FF0000–0x3FFFFFF (pa|0x463) that map 0x80000000–0x83FFFFFF. Those 16 pages are the **only** page bookkeeping: the PTE array at 0x83FF0000 is the page
  database (§8). Everything else is counted as available. TotalPhysicalPages = 16384 (every page is counted once, as free or as contiguous).
- At the entry point (observed): 2 kernel stacks of 3 pages (the DPC stack, 0x3000 at 0x8001c73d; the phase-1 thread that calls the title,
  `PsCreateSystemThread` default 0x3000 at 0x80021cb6; the boot-animation thread's 0x4000 stack, 0x80055fe5, is gone by then), 5 pool pages, 2 page tables, 16
  file-cache pages (§16), the title image, and no boot framebuffer (spec/stock/17 §6).

| Title (at entry) | Stock available | Ours before | Ours after |
|---|---|---|---|
| Dashboard (MS) | 15876 | 15560 | 15881 |
| Halo | 15347 | 15042 | 15350 |
| Halo 2 | 14880 | 14575 | 14883 |
| Half-Life 2 | 16166 | 15861 | 16169 |

Stock at Halo's entry, by usage: Stack 6, VirtualPageTable 1, SystemPageTable 1, Pool 5, VirtualMemory 1, Image 928, Cache 16, Contiguous 79. During play (QMP
snapshots every 10 s, scratch tool `snaplog.py`) the titles run close to the limit: Halo 2 keeps 209–217 pages free, Halo ~273, Half-Life 2 drops to 69 (it
loads sections on demand: Image 109 → 2470 pages, VirtualMemory and Contiguous rise and fall); the dashboard sets the file cache to 256 pages.

During play the same sessions on ours (QMP snapshots; the user played each title for a few minutes) give the same usage breakdown: Halo 2 steady at 211 free
(stock 217) with Stack 74/71, Pool 239/237, Image+VM 1965/1965, Contiguous 13874/13873, Cache 16/16; Halo 269 free (stock 273), Stack 146/143, Pool 147/147;
Half-Life 2 Pool 131/131, title page tables 59/59, Image 2471/2470, Cache 16/16; the dashboard idles at 9688 (stock 9691) with its cache at 256 pages. Those
snapshots predate the last change below (the SMC thread, 3 stack pages).

**Ours.** Before milestone 13 the difference (−305 pages for every title) was: the boot splash kept as the persisted display (301 pages), a 16-page stack for
the title launcher thread (the reference runs it on 3 pages), our SMC thread (3 pages, no reference counterpart), the system PTE slot bitmap (4 pages), against
16 cache pages and ~3 pool pages fewer.
Now: the splash is freed before the title starts and its thread is waited for, so its stack is gone (spec/oxos_internal/00_boot_splash.md §3); the launcher
stack is 0x3000; SMC events run in a DPC (spec/stock/12); system PTE runs live in the PTEs (§8); the 16 cache pages are allocated at boot (spec/stock/16); the
image is 45 resident pages again (title page-table use counts moved into the page database, bits 17–27 of a title page table's entry; the disk unlock buffer
moved to the stack). At entry: Stack 6, Contiguous 79, Cache 16 as stock; pool 1–2 pages (stock 5). Later features grew the image to 69 pages; since 2026-10-27
the kernel is built for size and frees its boot-only code and the tables of the encoders the console does not have before the first title starts: 43 resident
pages (45 with an Xcalibur), see spec/oxos_internal/18_boot_memory.md.

## 8. Page database and allocation order (milestone 13)
Evidence: `ev_e3d73cd7…` (0x800557f4 physical init), `ev_c2735117…` (0x8001dc6c MmAllocateContiguousMemoryEx, 0x8001e331 MmFreeContiguousMemory), `ev_18eb456e…`
(0x8001f93b unlink, 0x8001f899 insert, 0x8001fb3c relocate, 0x8001e5bd system-PTE page allocation), objdump of 0x8001f9af (page picker), 0x8001fa21 / 0x8001fa52
(allocate / free a page by usage), 0x8001fabd (zeroed page), 0x8001fcbc (copy and switch), 0x8001f91a (boot-time insert), `ev_d465a17f…` (0x8001f745 /
0x8001f664 system PTE runs, 0x8001e076 MmLockUnlockPhysicalPage, 0x8001e6a1 free mapped pages), `ev_bf671c80…` (0x8001dfe7 MmLockUnlockBufferPages),
`ev_c2735117…` (0x8001e547 MmQueryStatistics).

**Reference behaviour.**
- **One entry per physical page**, the PTE at 0x83FF0000 + 4·PFN (observed). Three forms:
  - *present* (bit 0): the page's own mapping at 0x80000000|PA: kernel image, page 0, page directory, GPU memory, the page tables, contiguous allocations (bit 9
    = last page, bit 10 = persist);
  - *free* (bit 0 and bit 16 clear): low word = next, high word = previous free page **of the same colour**, packed as `(PFN >> 5) * 2` (0xFFFE = none); PFN =
    packed·16 + colour. The packing keeps bits 0 and 16 clear;
  - *busy* (bit 0 clear, bit 16 set): low word = lock count in steps of 2 (MmLockUnlockPhysicalPage/BufferPages add or subtract 2), bits 18–27 = index of the
    PTE that maps the page within its page table (for a system page table: its PDE index; for the file cache: bits 17–27 = cache element index), bits 28–31 =
    usage: 0 unknown, 1 stack, 2 title page table, 3 system page table, 4 pool, 5 VM, 6 system memory, 7 image, 8 file cache, 9 contiguous, 10 debugger.
    Per-usage page counts at 0x8003AB40[11], AvailablePages at 0x8003AB6C (inferred names from the MmQueryStatistics mapping and the counters each routine
    updates).
- **Colours (observed):** 32 lists (colour = PFN & 31), heads at 0x80036108 {USHORT head, tail} ×32, region count at +0x80. At boot 0x8001f91a inserts pages
  0–15 and image end–0x3FDF **ascending at the tails**, then unlinks page 0 and 0xF; the INIT section is inserted later (tail), so it is used last.
- **Single pages (observed, 0x8001f9af):** the head of the next non-empty list, starting at the colour after the previous allocation (0x8003AB70); so
  consecutive pages rotate through the colours and come out **bottom-up**. Why (inferred): rotating colours spreads consecutive allocations over the CPU cache's
  sets. A page in use is freed to the **head** of its list (reused next); contiguous pages and the boot-time pages go to the **tail**.
- **Allocating a page (0x8001fa21 / 0x8001fabd):** pick a page, write the busy entry (usage, owner PTE index), bump the usage count; zeroed pages are cleared
  through a temporary present entry (pa|0x63) at 0x80000000|PA. The caller maps the page (system PTE range, title PTE or PDE). Pages in use are **not**
  reachable at 0x80000000|PA.
- **Contiguous requests (0x8001dc6c):** high capped at 0x3FDF; the run is searched from the top as §4 says (first place `high + 1` rounded down to
  `align`, less the run's length rounded up to `align`), and may contain pages that are free or busy with lock count 0 (present pages and locked pages
  stop the run). Free pages of the run are unlinked first, then each busy page is **moved** (0x8001fb3c): its mapping is found from the
  usage (page tables through the PDEs, VM/image pages through the title page tables at the recorded index, cache pages through the cache element, everything
  else through the system PTE range), a replacement of the same colour is taken, and 0x8001fcbc copies the page and rewrites the PTE with interrupts off (CR3
  reload for page tables, else `invlpg`). Why (inferred): titles claim fixed physical ranges (Halo 0x61000–0x19A5FFF, Halo 2 0x61000–0x3144FFF) after the kernel
  has already put its own pages there; moving them lets single pages be handed out bottom-up.
- **System PTE range (0x800360F0, observed):** {Head, FirstCommittedPte 0xC0340000, LastCommittedPte, LastPte 0xC03C0000, &AvailablePages, page-table
  allocator}. Free runs live in their own not-present PTEs, sorted by address: the first PTE holds the next run's first PTE address (0xFFFFFFFC = end) and bit 1
  for a one-PTE run; a longer run keeps its length << 2 in its second PTE. Reserve = first fit (split from the front); release zeroes the PTEs and merges with
  both neighbours; when nothing fits, whole page tables (usage 3, PDE 0x67) are added at LastCommittedPte (the request minus a free run ending there, rounded to
  1024 PTEs) and never removed. Kernel stacks take one more PTE, left zero, as the guard page.
- **MmQueryStatistics (0x8001e547):** Total = pages counted at boot (16384), Available, VM committed = (VM + image pages)·4096, reserved bytes (0x8003AB78),
  cache, pool, stack and image pages from the usage counts.
- Stock contiguous request sequence for the D3D start-up of Halo 2 (QMP/gdb log): 0x2000→0x3FDE000, 0x6000→ 0x3FD8000, 4→0x3FD7000, 0x8000 (align
  0x8000)→0x3FC8000, 0x4020 (align 0x4000)→0x3FD0000, … — each placed by §4's rule, holes reused.

**Ours.** The same database format, colour lists, picker, free order, relocation and system PTE runs (`src/memory/init.cpp`); usage counts feed
MmQueryStatistics; page locks are kept as the reference does. Differences:
- Measured layout at Halo's entry: the kernel (45 pages), page 0, PD, GPU memory and page tables as stock; the title image starts at PFN 0x3D (stock 0xAC: its
  INIT section, 0x3D–0xAB, is still allocated while the title loads and is freed afterwards). Our extra stacks (SMC thread, a terminated thread's stack waiting
  to be freed) sit in pages 1–14 like the reference's early pages.
- System page tables use PDE flags 0x63 (the reference 0x67, user bit set); not visible to titles.
- MmLockUnlockBufferPages counts only present PTEs (the reference also adjusts the page a not-present PTE's frame bits happen to name).
- The same contiguous call sequence gives the same relative placement as stock; absolute addresses differ by what was allocated before (our splash buffers vs
  the reference's boot animation).

## 9. MmGlobalData (ordinal 102) (milestone 13)
Evidence: the 13 dwords at 0x80010d04 read from the image, and the data they point to (initial values in .data). **Reference behaviour (observed):** 8 pointers:
RetailPfnRegion 0x80036108 (§8 colour heads + count), SystemPteRange 0x800360F0 (§8), AvailablePages 0x8003AB6C, AllocatedPagesByUsage 0x8003AB40 (ULONG[11]),
AddressSpaceLock 0x800360D4 (an RTL_CRITICAL_SECTION: synchronization event {1, 0, 4, 0}, LockCount −1, RecursionCount 0, OwningThread 0; taken by every
VM service and the page-fault path with `RtlEnterCriticalSectionAndRegion` / `RtlLeaveCriticalSectionAndRegion`, so a thread holding it cannot be suspended
by a normal kernel APC), VadRoot 0x8003AB84,
VadHint 0x8003AB80, VadFreeHint 0x8003AB7C (pointers to the VAD tree's address nodes). Who reads it (inferred): the debug monitor and memory-dump tools on
development kits; no retail title we traced imports it. **Ours, and why:** the first five entries point at structures **in the reference's format** (our page
database and system PTE range are now built that way for allocation-order parity, and the address-space lock is an RTL_CRITICAL_SECTION), so tools that walk
them see the same data. Our VADs are an address-sorted list, not the reference's address-node tree; rather than hand tools a list they would misread as a tree,
the three VAD entries point at a NULL root (an empty tree). Making the VADs a tree would only serve those tools, so it is left undone.

## 10. 128 MB (development-kit kernel)
Evidence: the 4627 **debug** kernel (`xboxkrnl-original-debug.exe`, sha256 19c376b2…): batch_decompile `ev_55f7258d…` (MmInitSystem phase 0 and the physical
init), `ev_8523a0c0…` (MmClaimGpuInstanceMemory), `ev_f9182fe3…` (page removal), `ev_e6e48d7d…` (free-list unlink, page move), `ev_7cc1e848…`
(MmAllocateContiguousMemoryEx, MmQueryStatistics), the XBE loader's assembly (`ev_69b04205…`, 0x800312a2). The **retail** 4627 kernel has none of this: its
MmClaimGpuInstanceMemory returns 0x84000000 − padding (`ev_bf720775…`) and it manages 64 MB only (§2). **Reference behaviour (debug kernel, observed):**
- The last page of RAM is (PCI 0:0 config byte **0x87**) × 0x1000 + 0xFFF: 0x3FFF (64 MB) or 0x7FFF (128 MB).
- **Page tables**: one per 4 MB of RAM, from physical 0x3FF0000: 16 (0x3FF0–0x3FFF) or 32 (0x3FF0–0x400F), so the PTE array at 0x83FF0000 continues past
  0x84000000. PDEs 0x200–0x21F point at them; the rest up to 0x23F are cleared.
- **Free pages**: 0–0xF, image end – 0x3FDF, and with 128 MB 0x4010–0x7FFF, except **0x7FE0–0x7FEF**, which are mapped uncached (0x7B) like the low GPU instance
  memory 0x3FE0–0x3FEF (both are reserved).
- **Two free regions**, picked by PFN ≥ 0x4000: the retail region (MmGlobalData's RetailPfnRegion) and a second one for the upper half. A page is taken from the
  retail region; from the upper one only when the retail region is empty. MmAvailablePages counts the retail region only, until the XBE loader calls the routine
  that adds the upper region's count to it and sets a flag that makes later frees and removals in that region count as well.
- **The XBE loader** calls that routine after loading the image unless the XBE's init flags (header **+0x124**) have bit **0x4** set (the XDK's "limit to 64
  MB"). Retail XBEs normally set it; a quick reboot starts the next title without the upper region.
- **Contiguous memory** is still capped at PFN 0x3FDF (§4), as in the retail kernel.
- **MmClaimGpuInstanceMemory** returns (last page + 1) × 0x1000 + 0x80000000 − padding (0x87FF0000 with 128 MB); when shrinking it frees each page of the low
  instance memory and, with 128 MB, the same page + 0x4000.
- MmQueryStatistics's TotalPhysicalPages is the page count of the RAM.

**Ours:** the same layout, regions, XBE flag rule and GPU instance memory (memory/init.cpp, memory/memory.cpp, titles/title_loader.cpp), with these differences:
- the RAM size comes from the cold boot's probe (64 MB + x aliasing x or not, MiRamProbe), kept across quick reboots;
- the kernel widens MTRR range 0 from 64 to 128 MB at a cold boot when the 2BL left it at 64 MB, so the upper half is cached;
- the debug kernel's second system-PTE range (debugger memory) does not exist; nothing else takes upper pages;
- the IDE bus master accepts buffers anywhere in the RAM (hardware/ide/ide_channel.cpp);
- TRACE_IMPORTS=2 builds keep the tracer's ring at physical 0x7C00000 out of the free pages (spec/oxos_internal/01_kernel_call_tracer.md).

## Implementation notes (internal, ABI-neutral)
- The boot splash framebuffer is allocated below 16 MB and freed before the title starts (§7, spec/oxos_internal/00_boot_splash.md).
- VADs are kept in an address-sorted list (the reference uses a tree), under an RTL_CRITICAL_SECTION taken with the ...AndRegion calls, as the
  reference does.
- Thread stacks are freed by the next thread to run after a thread terminates. Thread objects are kept until Ob reference counting exists (milestone 3).
