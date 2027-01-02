// Memory manager (spec/stock/09). Physical layout of the low 64 MB (all the RAM of a retail console):
//   physical 0x00000-0x0FFFF reserved (page directory at 0xF000), kernel image from 0x10000, free RAM up to 0x3FDFFFF, GPU instance memory 0x3FE0000-0x3FEFFFF
//   (uncached), page tables for the 0x80000000 mapping from 0x3FF0000: 16 pages, or 32 with 128 MB (to 0x400FFFF).
// With 128 MB (spec/stock/09 §10) the upper 64 MB is free RAM from 0x4010000, except a second GPU instance memory at 0x7FE0000-0x7FEFFFF; a title gets it only
// when its XBE does not ask for the 64 MB limit.
// Virtual: 0x80000000 + PA maps all RAM with 4 KB PTEs (PTE array at 0x83FF0000); contiguous memory is returned at 0x80000000|PA. System memory, kernel stacks
// and I/O mappings use 0xD0000000-0xEFFFFFFF.
#pragma once
#include <runtime/types.h>

constexpr ULONG PAGE_SIZE = 0x1000, PAGE_SHIFT = 12;
constexpr ULONG MM_LOW_PAGES = 0x4000; // 64 MB: a retail console's RAM; contiguous memory stays in it
constexpr ULONG MM_MAX_PAGES = 0x8000; // 128 MB: development kits and upgraded consoles
constexpr ULONG MM_GPU_INSTANCE_FIRST_PFN = 0x3FE0, MM_PAGE_TABLES_FIRST_PFN = 0x3FF0;
constexpr ULONG MM_HIGHEST_CONTIGUOUS_PFN = 0x3FDF;
constexpr ULONG MM_SYSTEM_PHYSICAL_MAP = 0x80000000;
constexpr ULONG MM_SYSTEM_PTE_BASE = 0xD0000000, MM_SYSTEM_PTE_END = 0xF0000000;
// Kept code (extension images, trainers): 4 MB just below the code segment's limit (0xBFFFFFFF, spec/stock/23 §6.4: system memory at 0xD0000000 cannot run),
// one page table, emptied at every boot; its pages are movable, as system memory (spec/oxos_internal/34 §8.2).
constexpr ULONG MM_CODE_WINDOW = 0xBFC00000, MM_CODE_WINDOW_PDE = MM_CODE_WINDOW >> 22;
// The kernel modules' image, at its link address (spec/oxos_internal/43): a page table of its own, there while the image is mapped; movable pages too.
constexpr ULONG MM_MODULES_WINDOW = 0xB0000000, MM_MODULES_WINDOW_PDE = MM_MODULES_WINDOW >> 22;

// Win32 protection flags accepted by the Mm APIs (others fail, as in the reference).
constexpr ULONG PAGE_READONLY = 0x02, PAGE_READWRITE = 0x04, PAGE_NOCACHE = 0x200, PAGE_WRITECOMBINE = 0x400;

// PTE bits. Bit 9 marks the last page of an allocation; bit 10 marks persistent pages.
constexpr ULONG PTE_PRESENT = 0x01, PTE_WRITE = 0x02, PTE_PWT = 0x08, PTE_PCD = 0x10, PTE_ACCESSED = 0x20, PTE_DIRTY = 0x40, PTE_LARGE = 0x80,
                PTE_END_OF_ALLOCATION = 0x200, PTE_PERSIST = 0x400;

namespace xk::memory {

// The address of va's PTE as a number: a constant, so tables the kernel fills at build time can use it (static initialisers may not call a function).
constexpr ULONG PteAddressOf(ULONG va) {
    return 0xC0000000 + ((va >> 12) << 2);
}

inline ULONG *PteAddress(ULONG va) {
    return (ULONG *)PteAddressOf(va);
}

inline ULONG *PdeAddress(ULONG va) {
    return (ULONG *)(0xC0300000 + ((va >> 22) << 2));
}

inline void InvalidatePage(ULONG va) {
    __asm__ volatile("invlpg (%0)" ::"r"(va) : "memory");
}

inline void FlushCaches() {
    __asm__ volatile("wbinvd" ::: "memory");
}

void InitMemoryManager(bool QuickReboot = false);
void InitializeVirtualMemory();
bool ProtectToPte(ULONG protect, ULONG *pteBits);

} // namespace xk::memory

// Physical pages (spec/stock/09 §7). The PTE array at 0x83FF0000 is also the page database, in the reference's format: a present entry maps the page at
// 0x80000000|PA (kernel image, contiguous memory); a free page holds its colour list links; any other page in use holds a busy entry with its usage and lock
// count.
enum MMPFN_USAGE : ULONG {
    MmUnknownUsage, MmStackUsage, MmVirtualPageTableUsage, MmSystemPageTableUsage, MmPoolUsage,
    MmVirtualMemoryUsage, MmSystemMemoryUsage, MmImageUsage, MmFsCacheUsage, MmContiguousUsage, MmDebuggerUsage,
    MmMaximumUsage
};
namespace xk::memory {

extern ULONG AllocatedPagesByUsage[MmMaximumUsage];
extern ULONG AvailablePages, NumberOfPhysicalPages;
extern ULONG HighestPhysicalPage; // MM_LOW_PAGES - 1, or MM_MAX_PAGES - 1 with 128 MB
// Lets the running title's allocations use the upper 64 MB: its free pages count as available from now until the next quick reboot (the XBE loader calls it for
// an XBE without the 64 MB limit flag). Nothing to do with 64 MB.
void AllowUpperMemory();
// Pages for code kept while a title runs, in MM_CODE_WINDOW: movable (a title's contiguous request moves them away, as the stock kernel's pool pages), never
// in its way. Null when the window or the memory is full. FreeCodePages gives them back, and the window's page table with the last of them.
PVOID AllocateCodePages(ULONG Bytes);
void FreeCodePages(PVOID Base, ULONG Bytes);
// The same pages at Base, which nothing uses (the kernel modules at MM_MODULES_WINDOW); false, with nothing taken, when they do not all fit.
bool MapCodePages(ULONG Base, ULONG Bytes);
#if XK_DEBUG_SERIAL
// The pages the kernel keeps that no request can move (present: contiguous or persisted) from the stock kernel's image end (0x61000) to the top of the
// contiguous memory, Allowed's block left out (the saved display, which titles free): counted and logged just before a title is entered. It must be 0
// (spec/oxos_internal/34 §8.2; test_extensions checks it).
extern volatile ULONG UnmovablePagesForTitle;
void CountUnmovablePagesForTitle(PVOID Allowed);
#endif
// A page for `usage`, mapped by *ownerPte (or, for a user page table, by a user PDE): zeroed unless asked not to. The caller writes the mapping. Returns the
// PFN, or 0 when no page is free.
ULONG AllocatePage(ULONG usage, ULONG *ownerPte, bool zero = true);
void FreePage(ULONG pfn);
// Contiguous run inside [lowPfn, highPfn]: the highest one that is free or can be freed by moving pages that are in use but not locked. The pages are mapped at
// 0x80000000|PA with pteBits, the last one marked; returns the first PFN.
bool AllocateContiguousPages(ULONG count, ULONG lowPfn, ULONG highPfn, ULONG alignPages, ULONG pteBits, ULONG *firstPfn, bool moveBusy = true);
// Contiguous memory for the kernel's own use while titles run, at 0x80000000|PA. Lowest..Highest as MmAllocateContiguousMemoryEx's; freed with
// MmFreeContiguousMemory; null when no run fits. BeforeTitle: the launch's title is not loaded yet, so the pages in use there are the kernel's own, which may
// be moved; otherwise free pages only: a title's pages are never moved under it (the stock kernel moves none; spec/oxos_internal/34 §8.2).
PVOID AllocateKeptMemory(ULONG Bytes, ULONG Lowest, ULONG Highest, ULONG Protect, bool BeforeTitle = false);
void FreeContiguousPage(ULONG pfn);
// A title's image is about to load: the free pages below 0x61000 are given out last from now until the next boot (spec/oxos_internal/34 §8.2).
void QueueKeptPagesLast();
#if XK_DEBUG_SERIAL
void LogKeptPages(const char *When); // the debug log: the free pages below 0x61000 and their longest run
#endif
// Frees the boot-only pages (the image's discardable sections) except those overlapping [KeepStart, KeepEnd), once; quick reboots keep them free. Returns the
// number of pages freed.
ULONG FreeBootPages(ULONG_PTR KeepStart, ULONG_PTR KeepEnd);
// True until FreeBootPages has run: during a cold boot, before the first title starts. Code that may also run later asks it before it calls boot-only code
// (spec/oxos_internal/18 §2).
bool BootPagesPresent();

// System PTE range 0xD0000000-0xEFFFFFFF
PVOID ReserveSystemPtes(ULONG count);
void ReleaseSystemPtes(PVOID va, ULONG count);

} // namespace xk::memory

XBAPI PVOID NTAPI MmAllocateContiguousMemory(ULONG NumberOfBytes);
XBAPI PVOID NTAPI MmAllocateContiguousMemoryEx(ULONG NumberOfBytes, ULONG LowestAcceptableAddress, ULONG HighestAcceptableAddress, ULONG Alignment,
                                               ULONG Protect);
XBAPI void NTAPI MmFreeContiguousMemory(PVOID BaseAddress);
XBAPI void NTAPI MmPersistContiguousMemory(PVOID BaseAddress, ULONG NumberOfBytes, BOOLEAN Persist);
XBAPI ULONG NTAPI MmQueryAllocationSize(PVOID BaseAddress);
XBAPI PHYSICAL_ADDRESS NTAPI MmGetPhysicalAddress(PVOID BaseAddress);
XBAPI BOOLEAN NTAPI MmIsAddressValid(PVOID VirtualAddress);
XBAPI PVOID NTAPI MmAllocateSystemMemory(ULONG NumberOfBytes, ULONG Protect);
XBAPI ULONG NTAPI MmFreeSystemMemory(PVOID BaseAddress, ULONG NumberOfBytes);
XBAPI PVOID NTAPI MmCreateKernelStack(ULONG NumberOfBytes, BOOLEAN DebuggerThread);
XBAPI void NTAPI MmDeleteKernelStack(PVOID KernelStackBase, PVOID KernelStackLimit);
XBAPI PVOID NTAPI MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, ULONG NumberOfBytes, ULONG Protect);
XBAPI void NTAPI MmUnmapIoSpace(PVOID BaseAddress, ULONG NumberOfBytes);
XBAPI void NTAPI MmSetAddressProtect(PVOID BaseAddress, ULONG NumberOfBytes, ULONG NewProtect);
XBAPI ULONG NTAPI MmQueryAddressProtect(PVOID VirtualAddress);
XBAPI void NTAPI MmLockUnlockPhysicalPage(PHYSICAL_ADDRESS PhysicalAddress, BOOLEAN UnlockPage);
XBAPI void NTAPI MmLockUnlockBufferPages(PVOID BaseAddress, ULONG NumberOfBytes, BOOLEAN UnlockPages);
XBAPI PVOID NTAPI MmClaimGpuInstanceMemory(ULONG NumberOfBytes, ULONG *NumberOfPaddingBytes);

typedef enum _POOL_TYPE { NonPagedPool = 0, PagedPool = 1 } POOL_TYPE;
XBAPI PVOID NTAPI ExAllocatePool(SIZE_T NumberOfBytes);
XBAPI PVOID NTAPI ExAllocatePoolWithTag(SIZE_T NumberOfBytes, ULONG Tag);
XBAPI void NTAPI ExFreePool(PVOID P);
XBAPI ULONG NTAPI ExQueryPoolBlockSize(PVOID PoolBlock);
namespace xk::memory {

void InitPool();

} // namespace xk::memory

// --- Title virtual memory (spec/stock/09 §6)
constexpr ULONG MEM_COMMIT = 0x1000, MEM_RESERVE = 0x2000, MEM_DECOMMIT = 0x4000, MEM_RELEASE = 0x8000, MEM_FREE = 0x10000, MEM_PRIVATE = 0x20000,
                MEM_RESET = 0x80000, MEM_TOP_DOWN = 0x100000, MEM_NOZERO = 0x800000;
constexpr ULONG PAGE_NOACCESS = 0x01, PAGE_WRITECOPY = 0x08, PAGE_EXECUTE = 0x10, PAGE_EXECUTE_READ = 0x20, PAGE_EXECUTE_READWRITE = 0x40,
                PAGE_EXECUTE_WRITECOPY = 0x80, PAGE_GUARD = 0x100;
constexpr ULONG MM_LOWEST_USER_ADDRESS = 0x00010000, MM_HIGHEST_USER_ADDRESS = 0x7FFDFFFF;
constexpr ULONG ALLOCATION_GRANULARITY = 0x10000;
constexpr ULONG PTE_COMMITTED_NOACCESS = 0x800; // software bit: committed page with PAGE_NOACCESS
// In a PTE that is not present: a guard page, as the stock kernel marks one (spec/stock/27 §4). The same bit as PTE_END_OF_ALLOCATION, which only
// present PTEs carry.
constexpr ULONG PTE_GUARD = 0x200;

typedef struct _MEMORY_BASIC_INFORMATION {
    PVOID BaseAddress;
    PVOID AllocationBase;
    ULONG AllocationProtect;
    ULONG RegionSize;
    ULONG State;
    ULONG Protect;
    ULONG Type;
} MEMORY_BASIC_INFORMATION, *PMEMORY_BASIC_INFORMATION;

typedef struct _MM_STATISTICS {
    ULONG Length;
    ULONG TotalPhysicalPages;
    ULONG AvailablePages;
    ULONG VirtualMemoryBytesCommitted;
    ULONG VirtualMemoryBytesReserved;
    ULONG CachePagesCommitted;
    ULONG PoolPagesCommitted;
    ULONG StackPagesCommitted;
    ULONG ImagePagesCommitted;
} MM_STATISTICS, *PMM_STATISTICS;

XBAPI NTSTATUS NTAPI NtAllocateVirtualMemory(PVOID *BaseAddress, ULONG ZeroBits, PSIZE_T RegionSize, ULONG AllocationType, ULONG Protect);
XBAPI NTSTATUS NTAPI NtFreeVirtualMemory(PVOID *BaseAddress, PSIZE_T RegionSize, ULONG FreeType);
XBAPI NTSTATUS NTAPI NtQueryVirtualMemory(PVOID BaseAddress, PMEMORY_BASIC_INFORMATION Info);
XBAPI NTSTATUS NTAPI NtProtectVirtualMemory(PVOID *BaseAddress, PSIZE_T RegionSize, ULONG NewProtect, PULONG OldProtect);
XBAPI NTSTATUS NTAPI MmQueryStatistics(PMM_STATISTICS Statistics);

namespace xk::memory {

// Used outside the memory manager (memory/memory.cpp, memory/virtual.cpp, memory/pool.cpp).
PVOID AllocateMappedPages(ULONG pages, ULONG pteBits, bool guardPage, ULONG usage);
NTSTATUS CommitImageMemory(PVOID *BaseAddress, PSIZE_T RegionSize);
// The protection a PTE stands for (memory.cpp): its base protection and cache bits, PAGE_NOACCESS when it is not present, and with PAGE_GUARD when it
// is not present and carries the guard mark.
ULONG PteToProtect(ULONG pte);
// A page fault at Address (virtual.cpp, spec/stock/30 §11.3): when the page is a title's guard page, the guard comes off and the page is there from now
// on; true then, and the caller raises STATUS_GUARD_PAGE_VIOLATION instead of an access violation. Takes the address-space lock: interrupts on, below
// DISPATCH_LEVEL.
bool TakeGuardPage(ULONG Address);
extern volatile ULONG PoolPages, PoolLargePages, PoolBlocks; // pool statistics (memory/pool.cpp)
extern volatile ULONG PteListDamaged; // diagnostics: the system PTE free list failed its checks
extern volatile ULONG PteDoubleFrees; // diagnostics: releases that overlapped free system PTEs (refused)
extern volatile ULONG Relocations;    // diagnostics: pages moved for contiguous requests
extern volatile ULONG CommitFailures; // diagnostics: commits refused for lack of pages
extern volatile ULONG RamProbe; // 1 = 64 MB, 2 = memory above 64 MB (128 MB), 3 = unclear (64 MB is used)
extern volatile ULONG GpuSizeBefore, GpuSizeAfter; // diagnostics: PFB 0x10020C before / after the set-up

} // namespace xk::memory

// The reference's free-page region (MmGlobalData->RetailPfnRegion, memory/init.cpp): per-colour list heads, then the page count.
constexpr ULONG MM_COLORS = 32;
struct MMPFNFREE {
    USHORT PackedPfnFlink, PackedPfnBlink;
};
struct MMPFNREGION {
    MMPFNFREE FreePagesByColor[MM_COLORS];
    ULONG AvailablePages;
};
namespace xk::memory {

extern MMPFNREGION RetailPfnRegion;

} // namespace xk::memory

// A range of system PTEs and its free runs (memory/init.cpp, MmGlobalData->SystemPteRange).
struct MMPTERANGE {
    ULONG Head; // as a run's first PTE: the first free run
    ULONG *FirstCommittedPte, *LastCommittedPte, *LastPte;
    ULONG *AvailablePages;
    ULONG (*AllocatePageTable)(ULONG usage, ULONG *ownerPte, bool zero);
};
namespace xk::memory {

extern MMPTERANGE SystemPteRange;

} // namespace xk::memory

