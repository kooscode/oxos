// Memory manager initialisation, the page database and the system PTE range (spec/stock/09 §1-3, §7).
#include <memory/memory.h>
#include <diagnostics/diagnostics.h>
#include <arch/arch.h>
#include <core/core.h>
#include <runtime/runtime.h>
#include <hardware/chipset/chipset.h>
#include <titles/titles.h>
#include <boot_splash/boot_splash.h>
#define OXOS_SDK_IN_KERNEL // oxos_sdk.h without oxos_kernel.h: the kernel has its own types
#include <oxos_sdk.h> // OXOS_KEPT_MEMORY_HIGHEST
#include <filesystems/filesystems.h>

namespace xk::memory {

constexpr ULONG MM_LOW_RESERVED_PFN = 0xF;          // the page directory; page 0 is reserved too
static ULONG *const PteArray = (ULONG *)0x83FF0000; // PTEs for 0x80000000-0x83FFFFFF = the page database

// The PTE bits for a PAGE_* protection (read-only or read/write, optionally uncached or write-combined); false for any other combination.
bool ProtectToPte(ULONG protect, ULONG *pteBits) {
    if (protect & ~(ULONG)(PAGE_READONLY | PAGE_READWRITE | PAGE_NOCACHE | PAGE_WRITECOMBINE))
        return false;
    ULONG bits;
    switch (protect & 6) {
    case PAGE_READONLY: bits = PTE_PRESENT | PTE_ACCESSED | PTE_DIRTY; break;
    case PAGE_READWRITE: bits = PTE_PRESENT | PTE_WRITE | PTE_ACCESSED | PTE_DIRTY; break;
    default: return false;
    }
    switch (protect & (PAGE_NOCACHE | PAGE_WRITECOMBINE)) {
    case 0: break;
    case PAGE_NOCACHE: bits |= PTE_PCD; break;
    case PAGE_WRITECOMBINE: bits |= PTE_PWT; break;
    default: return false;
    }
    *pteBits = bits;
    return true;
}

// --- Page database entries (not-present ones; a present entry is the page's own mapping).
// Free: low word = next, high word = previous page of the same colour, packed as (pfn >> 5) * 2 (MM_PACKED_NULL ends the list). Busy: bit 16, lock count in the
// low word (steps of 2, so bit 0 stays clear), bits 18-27 = index of the PTE that maps the page within its page table (a page table: its PDE index), bits 28-31
// = usage.
constexpr USHORT MM_PACKED_NULL = 0xFFFE;
constexpr ULONG MM_PFN_BUSY = 0x10000;
static inline USHORT PackPfnLink(ULONG pfn) {
    return (USHORT)((pfn >> 4) & 0xFFFE);
}

static inline ULONG UnpackPfnLink(USHORT packed, ULONG color) {
    return ((ULONG)packed << 4) | color;
}

static inline USHORT &PfnFlink(ULONG pfn) {
    return ((USHORT *)&PteArray[pfn])[0];
}

static inline USHORT &PfnBlink(ULONG pfn) {
    return ((USHORT *)&PteArray[pfn])[1];
}

static inline ULONG MiBusyUsage(ULONG e) {
    return e >> 28;
}

static inline ULONG BusyIndex(ULONG e) {
    return (e >> 18) & 0x3FF;
}

// The free pages of the low 64 MB, and of the upper 64 MB with 128 MB (spec/stock/09 §10). Upper pages count as available only while the running title is
// allowed them (AllowUpperMemory).
MMPFNREGION RetailPfnRegion;
static MMPFNREGION UpperPfnRegion;
static bool UpperMemoryAllowed;
static ULONG NextColor; // single pages take the colours in turn
// Set as a title's image loads (QueueKeptPagesLast), cleared at every boot: the free pages below the stock kernel's image end are reused last.
static bool KeptPagesLast;
constexpr ULONG MM_KEPT_LAST_PFN = OXOS_KEPT_MEMORY_HIGHEST >> PAGE_SHIFT; // the last page below 0x61000

// Page counts: free, all, and in use for each MMPFN_USAGE; the last page of RAM.
ULONG AvailablePages, NumberOfPhysicalPages;
ULONG AllocatedPagesByUsage[MmMaximumUsage];
ULONG HighestPhysicalPage = MM_LOW_PAGES - 1;

// A page's region, by its half of the RAM (as the reference: a table indexed by PFN >> 14).
static MMPFNREGION *const PfnRegions[2] = {&RetailPfnRegion, &UpperPfnRegion};
static inline MMPFNREGION &RegionOf(ULONG pfn) {
    return *PfnRegions[pfn / MM_LOW_PAGES];
}

// A free page joins (+1) or leaves (-1) its region's count, and AvailablePages when the page counts as available.
[[gnu::noinline]] static void CountFreePage(ULONG pfn, LONG change) {
    RegionOf(pfn).AvailablePages += change;
    if (pfn < MM_LOW_PAGES || UpperMemoryAllowed)
        AvailablePages += change;
}

// Callers hold DISPATCH_LEVEL for all of these.
static void InsertFreePage(ULONG pfn, bool atHead) {
    if (KeptPagesLast && pfn <= MM_KEPT_LAST_PFN)
        atHead = false;
    ULONG color = pfn & (MM_COLORS - 1);
    MMPFNFREE &list = RegionOf(pfn).FreePagesByColor[color];
    USHORT me = PackPfnLink(pfn);
    if (list.PackedPfnFlink == MM_PACKED_NULL) {
        PfnFlink(pfn) = PfnBlink(pfn) = MM_PACKED_NULL;
        list.PackedPfnFlink = list.PackedPfnBlink = me;
    } else if (atHead) {
        PfnFlink(pfn) = list.PackedPfnFlink;
        PfnBlink(pfn) = MM_PACKED_NULL;
        PfnBlink(UnpackPfnLink(list.PackedPfnFlink, color)) = me;
        list.PackedPfnFlink = me;
    } else {
        PfnFlink(pfn) = MM_PACKED_NULL;
        PfnBlink(pfn) = list.PackedPfnBlink;
        PfnFlink(UnpackPfnLink(list.PackedPfnBlink, color)) = me;
        list.PackedPfnBlink = me;
    }
    CountFreePage(pfn, 1);
}

static void UnlinkFreePage(ULONG pfn) {
    ULONG color = pfn & (MM_COLORS - 1);
    MMPFNFREE &list = RegionOf(pfn).FreePagesByColor[color];
    USHORT next = PfnFlink(pfn), prev = PfnBlink(pfn);
    if (prev == MM_PACKED_NULL)
        list.PackedPfnFlink = next;
    else
        PfnFlink(UnpackPfnLink(prev, color)) = next;
    if (next == MM_PACKED_NULL)
        list.PackedPfnBlink = prev;
    else
        PfnBlink(UnpackPfnLink(next, color)) = prev;
    CountFreePage(pfn, -1);
}

// The head of the next non-empty colour list, as the reference: colours in turn, so consecutive pages differ in colour, and each list in insertion order
// (boot-time pages ascending, freed system pages first). The low 64 MB first; upper pages once it is empty (callers checked AvailablePages, which counts them
// only when allowed).
static ULONG RemoveAnyPage() {
    MMPFNREGION &region = RetailPfnRegion.AvailablePages ? RetailPfnRegion : UpperPfnRegion;
    ULONG color = NextColor;
    for (ULONG tried = 0; region.FreePagesByColor[color].PackedPfnFlink == MM_PACKED_NULL; tried++) {
        if (tried == MM_COLORS) { // callers checked AvailablePages: the count and the lists disagree
            KeBugCheckEx(0x4E /*PFN_LIST_CORRUPT*/, 0x99, AvailablePages, region.AvailablePages, (ULONG)__builtin_return_address(0));
        }
        color = (color + 1) & (MM_COLORS - 1);
    }
    ULONG pfn = UnpackPfnLink(region.FreePagesByColor[color].PackedPfnFlink, color);
    UnlinkFreePage(pfn);
    NextColor = (color + 1) & (MM_COLORS - 1);
    return pfn;
}

// A free page above the stock kernel's image end, for a page that can live anywhere (one a title's contiguous request may move: stacks, pool, the file
// cache, system memory): the pages below 0x61000 stay for what must lie there (contiguous memory the hardware reads while a title runs, a toast's picture;
// spec/oxos_internal/34 §8.2). Any page when none is free above.
static ULONG RemovePageAboveKept() {
    MMPFNREGION &region = RetailPfnRegion.AvailablePages ? RetailPfnRegion : UpperPfnRegion;
    for (ULONG tried = 0; tried < MM_COLORS; tried++) {
        ULONG color = (NextColor + tried) & (MM_COLORS - 1);
        for (USHORT link = region.FreePagesByColor[color].PackedPfnFlink; link != MM_PACKED_NULL;) {
            ULONG pfn = UnpackPfnLink(link, color);
            if (pfn > MM_KEPT_LAST_PFN) {
                UnlinkFreePage(pfn);
                NextColor = (color + 1) & (MM_COLORS - 1);
                return pfn;
            }
            link = PfnFlink(pfn);
        }
    }
    return RemoveAnyPage();
}

static ULONG BusyEntry(ULONG usage, ULONG *ownerPte) {
    return usage << 28 | (((ULONG)ownerPte & 0xFFC) << 16) | MM_PFN_BUSY;
}

ULONG AllocatePage(ULONG usage, ULONG *ownerPte, bool zero) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (!AvailablePages) {
        KfLowerIrql(old);
        return 0;
    }
    // Page tables cannot be moved: they keep taking the lowest pages, out of the way of titles' fixed-range claims (from 0x61000).
    bool pageTable = usage == MmVirtualPageTableUsage || usage == MmSystemPageTableUsage;
    ULONG pfn = pageTable ? RemoveAnyPage() : RemovePageAboveKept();
    XK_MARK("mark: mm: page taken from the free list");
    ULONG alias = MM_SYSTEM_PHYSICAL_MAP | (pfn << PAGE_SHIFT);
    if (zero) { // through a temporary mapping at 0x80000000|PA, as the reference
        PteArray[pfn] = (pfn << PAGE_SHIFT) | PTE_PRESENT | PTE_WRITE | PTE_ACCESSED | PTE_DIRTY;
        memset((PVOID)alias, 0, PAGE_SIZE);
        XK_MARK("mark: mm: page zeroed");
    }
    PteArray[pfn] = BusyEntry(usage, usage == MmVirtualPageTableUsage ? nullptr : ownerPte);
    InvalidatePage(alias);
    AllocatedPagesByUsage[usage]++;
    KfLowerIrql(old);
    return pfn;
}

// Single pages go back to the head of their list (reused first).
void FreePage(ULONG pfn) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    AllocatedPagesByUsage[MiBusyUsage(PteArray[pfn])]--;
    InsertFreePage(pfn, true);
    KfLowerIrql(old);
}

// The free pages below 0x61000 go to the tails of their lists, and stay there while the title runs: a title's pages come from above them, as on the stock
// kernel, whose image lies there, and the kernel's few contiguous pages for the title's time (a toast's picture, spec/oxos_internal/34 §8.2) find them free.
// Before this the kernel's own pages took them first, out of the way of titles' fixed-range claims (from 0x61000).
void QueueKeptPagesLast() {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KeptPagesLast = true;
    for (ULONG pfn = 0; pfn <= MM_KEPT_LAST_PFN && pfn <= HighestPhysicalPage; pfn++) {
        if (!(PteArray[pfn] & (PTE_PRESENT | MM_PFN_BUSY))) {
            UnlinkFreePage(pfn);
            InsertFreePage(pfn, false);
        }
    }
    KfLowerIrql(old);
#if XK_DEBUG_SERIAL
    LogKeptPages("the title's image loads");
#endif
}

#if XK_DEBUG_SERIAL
// The debug log: the free pages below 0x61000 and their longest run (what a toast's picture needs), When naming the moment.
void LogKeptPages(const char *When) {
    ULONG free = 0, run = 0, longest = 0;
    for (ULONG pfn = 0; pfn <= MM_KEPT_LAST_PFN && pfn <= HighestPhysicalPage; pfn++) {
        bool isFree = !(PteArray[pfn] & (PTE_PRESENT | MM_PFN_BUSY));
        free += isFree;
        run = isFree ? run + 1 : 0;
        longest = run > longest ? run : longest;
    }
    XK_SERIAL("mm: %s: %lu free pages below 0x61000, the longest run %lu\n", When, free, longest);
}
#endif

// Contiguous pages go to the tail (reused last).
void FreeContiguousPage(ULONG pfn) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    InvalidatePage(MM_SYSTEM_PHYSICAL_MAP | (pfn << PAGE_SHIFT));
    AllocatedPagesByUsage[MmContiguousUsage]--;
    InsertFreePage(pfn, false);
    KfLowerIrql(old);
}

// --- Boot-only pages (spec/oxos_internal/18_boot_memory.md): the image's last pages, holding its discardable sections
// (boot-only code and data, and the tables of every video encoder). FreeBootPages frees them before the first title starts; a quick reboot re-enters this image
// with them still free (InitMemoryManager counts them as free memory, re-adopting any persisted allocation there).
constexpr ULONG IMAGE_SCN_MEM_DISCARDABLE = 0x02000000;
static ULONG BootFirstPfn, BootEndPfn;
XK_PERSIST static ULONG BootPagesFreed[2]; // bit n: page BootFirstPfn + n has been freed
static bool BootPageFreed(ULONG pfn) {
    ULONG n = pfn - BootFirstPfn;
    return pfn >= BootFirstPfn && n < 64 && (BootPagesFreed[n / 32] >> (n % 32) & 1);
}

ULONG FreeBootPages(ULONG_PTR KeepStart, ULONG_PTR KeepEnd) {
    if (BootPagesFreed[0] | BootPagesFreed[1])
        return 0;
    ULONG freed = 0;
    for (ULONG pfn = BootFirstPfn; pfn < BootEndPfn && pfn - BootFirstPfn < 64; pfn++) {
        ULONG_PTR va = MM_SYSTEM_PHYSICAL_MAP | (pfn << PAGE_SHIFT);
        if (va < KeepEnd && va + PAGE_SIZE > KeepStart)
            continue;
        ULONG n = pfn - BootFirstPfn;
        BootPagesFreed[n / 32] |= 1u << (n % 32);
        FreeContiguousPage(pfn);
        freed++;
    }
    return freed;
}

bool BootPagesPresent() {
    return !(BootPagesFreed[0] | BootPagesFreed[1]);
}

// --- Moving a page that is in use (for a contiguous request). Its mapping is found from the busy entry: page
// tables through the page directory, title pages through the title page tables, the rest through the system PTE range. The copy and the switch run with
// interrupts off, so the page may be the current stack.

volatile ULONG Relocations; // diagnostics (tests): pages moved

static ULONG *FindOwnerPte(ULONG pfn, ULONG e) {
    ULONG *pd = (ULONG *)0xC0300000, index = BusyIndex(e);
    auto frame = [&](ULONG pte) { return pte >> PAGE_SHIFT == pfn; };
    switch (MiBusyUsage(e)) {
    case MmVirtualPageTableUsage:
        for (ULONG i = 0; i < 0x200; i++) {
            if ((pd[i] & PTE_PRESENT) && frame(pd[i]))
                return &pd[i];
        }
        return nullptr;
    case MmSystemPageTableUsage:
        return &pd[index];
    case MmFsCacheUsage: { // bits 17-27 = cache element
        ULONG *pte = filesystems::CachePte((e >> 17) & 0x7FF);
        return pte && frame(*pte) ? pte : nullptr;
    }
    case MmVirtualMemoryUsage:
    case MmImageUsage:
        for (ULONG i = 0; i < 0x200; i++) {
            ULONG *pte = (ULONG *)(0xC0000000 + (i << PAGE_SHIFT)) + index;
            if ((pd[i] & PTE_PRESENT) && *pte && frame(*pte)) // committed no-access pages are not present
                return pte;
        }
        return nullptr;
    default: // system memory: the kernel modules' window, the code window or the system PTE window (nothing between them maps a page used as such)
        for (ULONG i = MM_MODULES_WINDOW_PDE; i < MM_SYSTEM_PTE_END >> 22; i++) {
            ULONG *pte = (ULONG *)(0xC0000000 + (i << PAGE_SHIFT)) + index;
            if ((pd[i] & PTE_PRESENT) && (*pte & PTE_PRESENT) && frame(*pte))
                return pte;
        }
        return nullptr;
    }
}

// Fixed registers: the compiler must not share one between the copy source (advanced by rep movsl) and the address to invalidate, although they start out
// equal.
static void CopyAndSwitch(ULONG src, ULONG dst, ULONG *pte, ULONG value, bool pageTable) {
    ULONG n = PAGE_SIZE / 4, va = (ULONG)pte << 10;
    ULONG flags = save_flags_cli();
    if (pageTable) { // its self-map entries change too
        __asm__ volatile("rep movsl\n\tmovl %%edx, (%%ebx)\n\tmovl %%cr3, %%eax\n\tmovl %%eax, %%cr3" : "+S"(src), "+D"(dst), "+c"(n), "+a"(va) : "b"(pte),
                         "d"(value) : "memory");
    } else {
        __asm__ volatile("rep movsl\n\tmovl %%edx, (%%ebx)\n\tinvlpg (%%eax)"
                         : "+S"(src), "+D"(dst), "+c"(n)
                         : "b"(pte), "d"(value), "a"(va)
                         : "memory");
    }
    restore_flags(flags);
}

// Moves a busy page to a free one: its contents are copied through the cached map of physical memory and its owner's entry is pointed at the new page.
// memoryTypes collects the owners' entries: when one is uncached or write-combined the caller flushes the caches before that owner runs again, since the copy
// left the new page in them as ordinary cached memory.
static bool RelocatePage(ULONG pfn, ULONG &memoryTypes) {
    ULONG e = PteArray[pfn];
    ULONG *pte = FindOwnerPte(pfn, e);
    Relocations = Relocations + 1;
    if (!pte || !AvailablePages)
        return false;
    memoryTypes |= *pte;
    NextColor = pfn & (MM_COLORS - 1); // the replacement keeps the colour
    ULONG to = RemoveAnyPage();
    PteArray[to] = (to << PAGE_SHIFT) | PTE_PRESENT | PTE_WRITE | PTE_ACCESSED | PTE_DIRTY;
    ULONG usage = MiBusyUsage(e);
    bool pageTable = usage == MmVirtualPageTableUsage || usage == MmSystemPageTableUsage;
    CopyAndSwitch((ULONG)pte << 10, MM_SYSTEM_PHYSICAL_MAP | (to << PAGE_SHIFT), pte, (*pte & 0xFFF) | (to << PAGE_SHIFT), pageTable);
    PteArray[to] = e;
    InvalidatePage(MM_SYSTEM_PHYSICAL_MAP | (to << PAGE_SHIFT));
    return true;
}

// A page a contiguous request may take: free, or busy and unlocked (it is moved).
static inline bool CanTake(ULONG e) {
    return !(e & PTE_PRESENT) && (!(e & MM_PFN_BUSY) || !(USHORT)e);
}

bool AllocateContiguousPages(ULONG count, ULONG lowPfn, ULONG highPfn, ULONG alignPages, ULONG pteBits, ULONG *firstPfn, bool moveBusy) {
    if (!count || highPfn < lowPfn || count > highPfn - lowPfn + 1)
        return false;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    bool found = false;
    // Where the stock kernel puts a run (spec/stock/09 §4): below the highest page allowed, or below a page found in the way, by the run's length rounded
    // up to its alignment, then rounded down to the alignment. So a run whose length is no multiple of its alignment lies one step lower than it could,
    // and a title that claims a fixed range afterwards finds free what it found free there.
    ULONG span = (count + alignPages - 1) & ~(alignPages - 1);
    LONG start = (LONG)((highPfn + 1 - span) & ~(alignPages - 1)); // negative when no run fits below
    if (count <= AvailablePages) {
        while (start >= (LONG)lowPfn) {
            ULONG i = count;
            while (i && CanTake(PteArray[start + i - 1]) && (moveBusy || !(PteArray[start + i - 1] & MM_PFN_BUSY)))
                i--;
            if (!i) {
                found = true;
                break;
            }
            start = (LONG)((start + i - 1 - span) & ~(alignPages - 1));
        }
    }
    // Take the free pages first, so that a moved page cannot land inside the run, then move the rest.
    ULONG busy = 0;
    if (found) {
        for (ULONG i = 0; i < count; i++) {
            if (PteArray[start + i] & MM_PFN_BUSY)
                busy++;
        }
        found = busy <= AvailablePages - (count - busy);
    }
    if (found) {
        for (ULONG i = 0; i < count; i++) {
            ULONG pfn = start + i;
            if (!(PteArray[pfn] & MM_PFN_BUSY)) {
                UnlinkFreePage(pfn);
                PteArray[pfn] = MM_PFN_BUSY | 2; // held (locked) until mapped below
            }
        }
        ULONG memoryTypes = pteBits; // the block's own entry bits and those of the owners of every page moved out of it
        for (ULONG i = 0; i < count && found; i++) {
            ULONG pfn = start + i;
            if (PteArray[pfn] != (MM_PFN_BUSY | 2)) {
                found = RelocatePage(pfn, memoryTypes);
                if (found)
                    PteArray[pfn] = MM_PFN_BUSY | 2; // held as well: freed below if a later page cannot be moved
            }
        }
        // The run leaves the caches before its new memory type, and so do the pages moved out of it whose owners map them uncached or write-combined.
        if (memoryTypes & (PTE_PCD | PTE_PWT))
            FlushCaches();
        for (ULONG i = 0; i < count; i++) {
            ULONG pfn = start + i;
            if (found) {
                PteArray[pfn] = (pfn << PAGE_SHIFT) | pteBits | (i == count - 1 ? PTE_END_OF_ALLOCATION : 0);
                AllocatedPagesByUsage[MmContiguousUsage]++;
            } else if (PteArray[pfn] == (MM_PFN_BUSY | 2)) {
                InsertFreePage(pfn, false);
            }
            InvalidatePage(MM_SYSTEM_PHYSICAL_MAP | (pfn << PAGE_SHIFT));
        }
        *firstPfn = start;
    }
    KfLowerIrql(old);
    return found;
}

// --- System PTE range 0xD0000000-0xEFFFFFFF, in the reference's format (MmGlobalData->SystemPteRange): free runs
// are kept in their own not-present PTEs, in address order. The first PTE of a run holds the address of the next run's first PTE (0xFFFFFFFC ends the list) and
// bit 1 when the run is one PTE long; otherwise the second PTE holds the length << 2. Page tables are added at the end of the committed part as needed and
// never freed.

constexpr ULONG MM_PTE_LIST_END = 0xFFFFFFFC;
volatile ULONG PteDoubleFrees; // diagnostics: releases that overlapped free system PTEs (refused)
volatile ULONG PteListDamaged; // diagnostics: the system PTE free list failed its checks
// Filled in at build time, from constants only: the kernel never runs static constructors (tools/check_kernel_layout.py refuses them), and with a function
// call here LLVM 21's -Og build (DEBUG=1) made one of it, so the range stayed empty and the first pool page failed (bug check 0x5E).
MMPTERANGE SystemPteRange = {MM_PTE_LIST_END, (ULONG *)PteAddressOf(MM_SYSTEM_PTE_BASE), (ULONG *)PteAddressOf(MM_SYSTEM_PTE_BASE),
                             (ULONG *)PteAddressOf(MM_SYSTEM_PTE_END), &AvailablePages, AllocatePage};

static inline ULONG RunLength(ULONG *run) {
    return (run[0] & 2) ? 1 : run[1] >> 2;
}

static inline ULONG *RunNext(ULONG link) {
    return (ULONG *)(link & ~3u);
}

static inline void SetRun(ULONG *run, ULONG length, ULONG nextLink) {
    run[0] = (nextLink & ~3u) | (length == 1 ? 2 : 0);
    if (length > 1)
        run[1] = length << 2;
}

static inline void SetLink(ULONG *link, ULONG *to) {
    *link = (ULONG)to | (*link & 3);
}

static void InsertPteRun(ULONG *start, ULONG count, PVOID caller = nullptr, PVOID caller2 = nullptr) {
    // Find the neighbours first: a range that overlaps a free run is being freed twice. Inserting it would make the list overlap itself (a search that loops,
    // or slots handed out twice and their live PTEs zeroed): refuse it.
    ULONG *link = &SystemPteRange.Head, *prev = nullptr;
    while ((*link & ~3u) != MM_PTE_LIST_END && RunNext(*link) < start) {
        prev = RunNext(*link);
        link = prev;
    }
    ULONG next0 = *link & ~3u;
    if ((prev && prev + RunLength(prev) > start) ||
        (next0 != MM_PTE_LIST_END && RunNext(next0) < start + count)) {
        PteDoubleFrees = PteDoubleFrees + 1;
        XK_SERIAL("*** mm: system PTEs %p (+%lu, va %08lx) freed while (partly) free; callers %p %p\n", start, count, (ULONG)start << 10, caller, caller2);
        return;
    }
    memset(start, 0, count * 4);
    ULONG next = *link & ~3u;
    if (next != MM_PTE_LIST_END && start + count == RunNext(next)) { // join the following run
        ULONG *following = RunNext(next);
        count += RunLength(following);
        next = following[0] & ~3u;
    }
    if (prev && prev + RunLength(prev) == start) { // join the previous run
        SetRun(prev, RunLength(prev) + count, next);
        return;
    }
    SetRun(start, count, next);
    SetLink(link, start);
}

// Report a damaged free list once: where the bad link was read, its value, the run before it, and the physical pages behind them (the page tables of the system
// PTE range).
static void PteListDamage(ULONG *link, ULONG *cand, ULONG *last) {
    ULONG n = PteListDamaged;
    PteListDamaged = n + 1;
    if (n >= 4)
        return;
    [[maybe_unused]] ULONG linkPa = MmGetPhysicalAddress(link);
    XK_SERIAL("*** mm: system PTE list damaged: link at %p (pa %08lx) = %08lx -> run %p; previous run %p (len %lu)\n", link, linkPa, *link, cand, last,
              last ? RunLength(last) : 0);
    [[maybe_unused]] auto w = (const ULONG *)((ULONG)link & ~0x1Fu);
    XK_SERIAL("    around it: %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx\n", w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
}

PVOID ReserveSystemPtes(ULONG count) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    MMPTERANGE &r = SystemPteRange;
    for (;;) {
        ULONG *link = &r.Head, *last = nullptr;
        while ((*link & ~3u) != MM_PTE_LIST_END) { // first fit, lowest address first
            // A damaged list (a stray write into these page tables) must not be followed: each run lies inside the committed PTEs, after the previous one, with
            // a sane length.
            ULONG *cand = RunNext(*link);
            if (cand < r.FirstCommittedPte || cand >= r.LastCommittedPte || (last && cand <= last) || RunLength(cand) == 0 ||
                cand + RunLength(cand) > r.LastCommittedPte) {
                PteListDamage(link, cand, last);
                KfLowerIrql(old);
                return nullptr;
            }
            ULONG *run = RunNext(*link), length = RunLength(run), next = run[0] & ~3u;
            if (length >= count) {
                if (length == count) {
                    *link = (*link & 3) | next;
                } else {
                    SetRun(run + count, length - count, next);
                    *link = (*link & 3) | (ULONG)(run + count);
                }
                memset(run, 0, count * 4);
                KfLowerIrql(old);
                return (PVOID)((ULONG)run << 10);
            }
            last = run;
            link = run;
        }
        // Commit page tables at the end; a free run ending there counts towards the request.
        ULONG needed = count;
        if (last && last + RunLength(last) == r.LastCommittedPte)
            needed -= RunLength(last);
        ULONG ptes = (needed + 0x3FF) & ~0x3FFu, tables = ptes >> 10;
        if ((ULONG)(r.LastPte - r.LastCommittedPte) < ptes || tables > *r.AvailablePages) {
            KfLowerIrql(old);
            return nullptr;
        }
        ULONG *first = r.LastCommittedPte;
        for (ULONG i = 0; i < tables; i++) {
            ULONG *pde = (ULONG *)(((ULONG)r.LastCommittedPte >> 10 & 0x3FFFFC) + 0xC0000000);
            ULONG pfn = r.AllocatePageTable(MmSystemPageTableUsage, pde, true);
            *pde = (pfn << PAGE_SHIFT) | PTE_PRESENT | PTE_WRITE | PTE_ACCESSED | PTE_DIRTY;
            InvalidatePage((ULONG)r.LastCommittedPte);
            r.LastCommittedPte += 0x400;
        }
        InsertPteRun(first, ptes);
    }
}

void ReleaseSystemPtes(PVOID va, ULONG count) {
    if (!count) // a run of no PTEs would be linked into the list over a live PTE
        return;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    ULONG *first = PteAddress((ULONG)va);
    for (ULONG i = 0; i < count; i++)
        InvalidatePage((ULONG)va + (i << PAGE_SHIFT));
    // The caller's caller through the frame-pointer chain (kernel built with frame pointers).
    auto frame = (ULONG *)__builtin_frame_address(0);
    PVOID caller2 = frame && frame[0] >= 0x80000000 ? (PVOID)((ULONG *)frame[0])[1] : nullptr;
    InsertPteRun(first, count, __builtin_return_address(0), caller2);
    KfLowerIrql(old);
}

// --- Initialisation

volatile ULONG PersistedPages;              // pages re-adopted by the last quick reboot
volatile ULONG GpuSizeBefore, GpuSizeAfter; // diagnostics: PFB 0x10020C before / after the 64 MB set-up
// The cold boot's RAM size, kept for quick reboots: 1 = 64 MB (the top of memory says so, or address bit 26 aliases), 2 = memory above 64 MB (128 MB), 3 =
// unclear (used as 64 MB).
XK_PERSIST volatile ULONG RamProbe;

static inline void ReloadCr3() {
    ULONG cr3;
    __asm__ volatile("mov %%cr3, %0\n\tmov %0, %%cr3" : "=r"(cr3)::"memory");
}

// The cold boot's RAM set-up runs once, before the boot-only pages are freed: boot-only code (spec/oxos_internal/18_boot_memory.md).
#pragma code_seg(".xkb")

// How much RAM answers (cold boot, before the page directory switch: the 2BL's large pages map 0-256 MB at 0 and at 0x80000000): a marker written at 64 MB + x
// either appears at x (only 64 MB, the address wraps) or not.
static void ProbeRamSize() {
    // The boot code's memory test left the size in the host bridge's top of memory (0:0:0 0x84). 64 MB is taken as it is (the retail kernel does not read
    // the size: it writes 0x03 to the dword's top byte, 0x87, at every boot, so it always runs in 64 MB; spec/stock/23 §2.2 step 4): on a 64 MB console the
    // marker below would leave the RAM (nothing wraps on a 1.6, the write goes out on the LPC bus to the modchip). Only a 128 MB setting is checked, since
    // an older 2BL could leave it on a 64 MB console.
    outl(0xCF8, 0x80000084);
    if (inl(0xCFC) == 0x03FFFFFF) {
        RamProbe = 1;
        return;
    }
    // Through the 2BL's 0x80000000 large pages (the same RAM as its identity mapping at 0).
    auto low = (volatile ULONG *)0x80000FF0, high = (volatile ULONG *)(0x84000000 + 0x0FF0);
    ULONG saved = *low;
    *low = 0x13579BDF;
    *high = 0x2468ACE0;
    __asm__ volatile("wbinvd" ::: "memory");
    ULONG l = *low, h = *high;
    RamProbe = l == 0x2468ACE0 ? 1 : (l == 0x13579BDF && h == 0x2468ACE0) ? 2 : 3;
    *low = saved;
}

// The 2BL's MTRRs make only the low 64 MB write-back (variable range 0: base 0, mask 0xFC000800, as the reference 2BL leaves it), so with 128 MB the upper half
// would be uncached. Range 0 is widened to 128 MB at a cold boot with Intel's procedure: caches off and flushed, the MTRRs off while the mask is written, then
// a TLB flush. A 2BL that already covers 128 MB (or sets the MTRRs some other way) is left as it is.
static void CacheUpperMemory() {
    constexpr ULONG MTRR_PHYSICAL_MASK_0 = 0x201, MTRR_DEFAULT_TYPE = 0x2FF, MTRR_ENABLE = 0x800, CR0_CD = 0x40000000;
    constexpr ULONGLONG MASK_64_MB = 0xFFC000800ULL, MASK_128_MB = 0xFF8000800ULL;
    if (rdmsr(MTRR_PHYSICAL_MASK_0) != MASK_64_MB)
        return;
    ULONG flags = save_flags_cli();
    ULONG cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %0, %%cr0\n\twbinvd" ::"r"(cr0 | CR0_CD) : "memory");
    ULONGLONG defaultType = rdmsr(MTRR_DEFAULT_TYPE);
    wrmsr(MTRR_DEFAULT_TYPE, defaultType & ~(ULONGLONG)MTRR_ENABLE);
    wrmsr(MTRR_PHYSICAL_MASK_0, MASK_128_MB);
    __asm__ volatile("wbinvd" ::: "memory");
    ReloadCr3();
    wrmsr(MTRR_DEFAULT_TYPE, defaultType);
    __asm__ volatile("mov %0, %%cr0" ::"r"(cr0) : "memory");
    restore_flags(flags);
}

// Cold boot: the RAM size, and the GPU, host bridge and caches set up for it. Not inlined: it stays boot-only code.
[[gnu::noinline]] static void SetUpRam() {
    ProbeRamSize();
    // The GPU places its instance memory (channel contexts, hash table) at the top of the memory it believes it has (PFB 0x10020C); at 128 MB that is memory a
    // 64 MB console does not have, so a title's FIFO never starts. Our 2BL sizes the DRAM as the retail X-codes do (spec/stock/22 §6.3); on a retail 64 MB
    // console of four 128 Mbit chips that ends with 0x100200 0x03070003 and 0x100204 0x11448000 (bit 8 clear). Only an older 2BL that left 0x03070103 with
    // 0x11448000 on a 64 MB console needs this fallback: PFB 0x100200 bit 8 clear, as the retail probe and Cromwell leave it.
    auto pfb = (volatile ULONG *)0xFD100200;
    GpuSizeBefore = pfb[3];
    if (RamProbe != 2 && pfb[1] != 0x11338000 && (pfb[0] & 0x100))
        pfb[0] = pfb[0] & ~0x100u;
    GpuSizeAfter = pfb[3];
    // And the host bridge's top of memory (bus 0 device 0 register 0x84): 64 MB - 1, not 128 MB - 1.
    if (RamProbe != 2) {
        outl(0xCF8, 0x80000084);
        if (inl(0xCFC) == 0x07FFFFFF)
            outl(0xCFC, 0x03FFFFFF);
    } else {
        CacheUpperMemory();
    }
}

#pragma code_seg()

#if XK_TRACE_IMPORTS == 2
// TRACE_IMPORTS=2 builds: the tracer's ring and stubs (titles/title_tracer.cpp) are kept from the memory manager.
static bool IsTraceRingPage(ULONG pfn) {
    return pfn >= (XK_TRACE_HIGH_PHYSICAL >> PAGE_SHIFT) && pfn < ((XK_TRACE_HIGH_PHYSICAL + XK_TRACE_HIGH_BYTES + PAGE_SIZE - 1) >> PAGE_SHIFT);
}
#else
static bool IsTraceRingPage(ULONG) {
    return false; // the ring is ordinary contiguous memory in other builds
}
#endif

// The GPU instance memory: below the top 64 KB of the low 64 MB, and on 128 MB again below the top of the upper half.
static bool IsGpuInstancePage(ULONG pfn) {
    ULONG inHalf = pfn & (MM_LOW_PAGES - 1);
    return inHalf >= MM_GPU_INSTANCE_FIRST_PFN && inHalf < MM_PAGE_TABLES_FIRST_PFN;
}

// Lets the running title use the upper 64 MB (spec/stock/09 §10).
void AllowUpperMemory() {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (!UpperMemoryAllowed) {
        UpperMemoryAllowed = true;
        AvailablePages += UpperPfnRegion.AvailablePages;
    }
    KfLowerIrql(old);
}

void InitMemoryManager(bool QuickReboot) {
    if (!QuickReboot)
        SetUpRam();
    // With 128 MB the page tables run on past 64 MB: one page of PTEs per 4 MB of RAM.
    HighestPhysicalPage = (RamProbe == 2 ? MM_MAX_PAGES : MM_LOW_PAGES) - 1;
    ULONG pageTablesEndPfn = MM_PAGE_TABLES_FIRST_PFN + ((HighestPhysicalPage + 1) >> 10);
    // Kernel image extent from our own PE header; .text (first section) becomes read-only.
    auto image = (UCHAR *)0x80010000;
    ULONG lfanew = *(ULONG *)(image + 0x3C);
    ULONG sizeOfImage = *(ULONG *)(image + lfanew + 24 + 56);
    USHORT optSize = *(USHORT *)(image + lfanew + 20);
    UCHAR *sections = image + lfanew + 24 + optSize;
    ULONG textEnd = *(ULONG *)(sections + 12) + *(ULONG *)(sections + 8); // VA + VirtualSize of .text
    ULONG imageEndPfn = (0x10000 + sizeOfImage + PAGE_SIZE - 1) >> PAGE_SHIFT;
    ULONG textEndPfn = (0x10000 + (textEnd & ~(PAGE_SIZE - 1))) >> PAGE_SHIFT;
    // The boot-only pages (FreeBootPages): from the first page that holds only discardable sections (the linker places those last) to the end of the image. A
    // cold boot starts with all of them in use.
    ULONG discardVa = sizeOfImage;
    for (USHORT i = 0, n = *(USHORT *)(image + lfanew + 6); i < n; i++) {
        UCHAR *h = sections + 40 * i;
        if ((*(ULONG *)(h + 36) & IMAGE_SCN_MEM_DISCARDABLE) && *(ULONG *)(h + 12) < discardVa)
            discardVa = *(ULONG *)(h + 12);
    }
    BootFirstPfn = (0x10000 + discardVa + PAGE_SIZE - 1) >> PAGE_SHIFT;
    // Titles read the kernel image up to a fixed address: XBMC4Gamers searches 0x80010000-0x8003AF90 byte by byte for an instruction of the stock kernel, so a
    // freed page below its end is an access violation in the title (spec/oxos_internal/18 §3).
    constexpr ULONG MI_TITLE_SCAN_END_PFN = 0x3B;
    if (BootFirstPfn < MI_TITLE_SCAN_END_PFN)
        BootFirstPfn = MI_TITLE_SCAN_END_PFN;
    BootEndPfn = imageEndPfn > BootFirstPfn ? imageEndPfn : BootFirstPfn;
    if (!QuickReboot)
        BootPagesFreed[0] = BootPagesFreed[1] = 0;

    // 1. The page database (still reachable through the 2BL large pages, which map 256 MB). Pages 1-14 (below the page directory), those between the image and
    //    the GPU memory, and with 128 MB those above the page tables (but the second GPU instance memory) are allocatable; a quick reboot re-adopts persisted
    //    allocations (PTE bit 10) there.
    const ULONG rw = PTE_PRESENT | PTE_WRITE | PTE_ACCESSED | PTE_DIRTY;
    auto allocatable = [&](ULONG pfn) {
        bool low = (pfn >= 1 && pfn < MM_LOW_RESERVED_PFN) || (pfn >= imageEndPfn && pfn <= MM_HIGHEST_CONTIGUOUS_PFN);
        bool upper = pfn >= pageTablesEndPfn && !IsTraceRingPage(pfn);
        return (low || upper || BootPageFreed(pfn)) && !titles::IsNetbootTitlePage(pfn) && !boot_splash::IsSplashPage(pfn);
    };
    //    On a quick reboot this array is also the live page table for 0x80000000 (the kernel re-enters on its own page directory), so each entry is written
    //    once with its final value: clearing the kernel's own entries first, even briefly, unmaps the code and stack running this loop as soon as a cached
    //    translation is evicted.
    memset(AllocatedPagesByUsage, 0, sizeof(AllocatedPagesByUsage));
    ULONG persisted = 0;
    for (ULONG pfn = 0; pfn <= HighestPhysicalPage; pfn++) {
        ULONG pte = 0;
        if (pfn >= MM_PAGE_TABLES_FIRST_PFN && pfn < pageTablesEndPfn) {
            pte = (pfn << PAGE_SHIFT) | rw | PTE_PERSIST;
        } else if (IsGpuInstancePage(pfn)) {
            pte = (pfn << PAGE_SHIFT) | rw | PTE_PWT | PTE_PCD;
        } else if (!allocatable(pfn)) {
            // Held (contiguous usage): a netbooted title's files and the splash copy until used, the tracer's ring.
            if (titles::IsNetbootTitlePage(pfn) || boot_splash::IsSplashPage(pfn) || IsTraceRingPage(pfn))
                pte = (pfn << PAGE_SHIFT) | rw;
            if (pfn < imageEndPfn) // the kernel image (.text read-only) and the reserved low pages
                pte = ((pfn << PAGE_SHIFT) | rw | PTE_PERSIST) & ((pfn >= 0x10 && pfn < textEndPfn) ? ~PTE_WRITE : ~0u);
        } else if (QuickReboot &&
                   (PteArray[pfn] & (PTE_PRESENT | PTE_PERSIST)) == (PTE_PRESENT | PTE_PERSIST)) {
            persisted++;
            continue; // a persisted allocation: re-adopted as it is
        }
        PteArray[pfn] = pte;
    }
    PersistedPages = persisted;

    // 2. Free lists: every allocatable page, ascending, at the tails (the reference's order). The mapped pages count as contiguous memory. Each title starts
    //    without the upper 64 MB (AllowUpperMemory).
    for (ULONG c = 0; c < MM_COLORS; c++) {
        RetailPfnRegion.FreePagesByColor[c] = {MM_PACKED_NULL, MM_PACKED_NULL};
        UpperPfnRegion.FreePagesByColor[c] = {MM_PACKED_NULL, MM_PACKED_NULL};
    }
    RetailPfnRegion.AvailablePages = UpperPfnRegion.AvailablePages = AvailablePages = 0;
    UpperMemoryAllowed = false;
    NextColor = 0;
    KeptPagesLast = false;
    for (ULONG pfn = 0; pfn <= HighestPhysicalPage; pfn++) {
        if (!PteArray[pfn])
            InsertFreePage(pfn, false);
        else
            AllocatedPagesByUsage[MmContiguousUsage]++;
    }
    NumberOfPhysicalPages = HighestPhysicalPage + 1;

    // 3. Switch the page directory: 4 KB PTEs for RAM at 0x80000000, nothing above the RAM, no user mappings, and the reference MMIO windows (spec/stock/02
    //    §4).
    ULONG *pd = (ULONG *)0xC0300000;
    ULONG pageTables = pageTablesEndPfn - MM_PAGE_TABLES_FIRST_PFN;
    for (ULONG i = 0; i < pageTables; i++)
        pd[0x200 + i] = ((MM_PAGE_TABLES_FIRST_PFN + i) << PAGE_SHIFT) | rw;
    for (ULONG i = 0x200 + pageTables; i < 0x240; i++)
        pd[i] = 0;
    for (ULONG i = 0; i < 0x200; i++) // no title mappings
        pd[i] = 0;
    for (ULONG i = 0x340; i < 0x3C0; i++) // system PTE window 0xD0000000-0xEFFFFFFF starts empty
        pd[i] = 0;
    pd[MM_CODE_WINDOW_PDE] = 0; // and so do the code window and the kernel modules': their page tables, as everything not persisted, are free again
    pd[MM_MODULES_WINDOW_PDE] = 0;
    for (ULONG i = 0x3C0; i < 0x3E0; i++) // 0xF0000000-0xF7FFFFFF: write-through large pages
        pd[i] = (i << 22) | rw | PTE_PWT | PTE_LARGE;
    for (ULONG i = 0x3E0; i < 0x3FE; i++) // 0xF8000000-0xFF7FFFFF: uncached large pages
        pd[i] = (i << 22) | rw | PTE_PWT | PTE_PCD | PTE_LARGE;
    // PDE 0x3FF (flash, 0xFFC00000) is cleared, as the reference does (spec/stock/09). The 2BL maps it write-back, and the top 512 KB is write-protect in the
    // MTRRs, a type the CPU may read speculatively: left mapped, stray speculative reads reach the flash over LPC, and real consoles freeze hard at
    // layout-dependent points (spec/oxos_internal/13). Quick reboot uses KernelEntry's RAM copy of .data.
    pd[0x3FF] = 0;
    ReloadCr3();

    SystemPteRange.Head = MM_PTE_LIST_END;
    SystemPteRange.LastCommittedPte = SystemPteRange.FirstCommittedPte;
    InitPool();
    InitializeVirtualMemory();
}

} // namespace xk::memory
