// tests/conformance_title: the memory manager's checks (Mm*, and the Nt*VirtualMemory calls): system memory, contiguous memory, mapped device memory, and
// virtual memory's placement, statuses and reported protections.
#include "conformance.h"

#include <initializer_list>

namespace conformance {
namespace {

// A page's State as NtQueryVirtualMemory reports it, or the query's status when it fails.
ULONG QueryState(PVOID address) {
    MEMORY_BASIC_INFORMATION information = {};
    NTSTATUS status = NtQueryVirtualMemory(address, &information);
    return NT_SUCCESS(status) ? information.State : static_cast<ULONG>(status);
}

// Releases a whole region reserved by NtAllocateVirtualMemory; the status.
NTSTATUS ReleaseRegion(PVOID base) {
    SIZE_T size = 0;
    return NtFreeVirtualMemory(&base, &size, MEM_RELEASE);
}

// Reserves (and with commit, commits) a region anywhere; nullptr when the kernel refuses.
PVOID AllocateRegion(SIZE_T size, bool commit, ULONG protect = PAGE_READWRITE) {
    PVOID base = nullptr;
    NTSTATUS status = NtAllocateVirtualMemory(&base, 0, &size, commit ? MEM_RESERVE | MEM_COMMIT : MEM_RESERVE, protect);
    return NT_SUCCESS(status) ? base : nullptr;
}

// --- System memory

void CheckSystemMemoryAllocateFree() {
    ULONG before = CountAvailablePages();
    PVOID base = MmAllocateSystemMemory(3 * PAGE_SIZE, PAGE_READWRITE);
    Record(base != nullptr);
    if (!base)
        return;
    Record(before - CountAvailablePages());
    Record(MmQueryAllocationSize(base));
    Record(MmQueryAddressProtect(base));
    Record(MmIsAddressValid(base));
    auto words = static_cast<volatile ULONG *>(base);
    words[0] = 0x12345678;
    words[2 * PAGE_SIZE / sizeof(ULONG)] = 0x9ABCDEF0;
    Record(words[0] + words[2 * PAGE_SIZE / sizeof(ULONG)]);
    Record(MmFreeSystemMemory(base, 3 * PAGE_SIZE));
    Record(before - CountAvailablePages());
    Record(MmIsAddressValid(base));
}

void CheckSystemMemoryFreeZeroSize() {
    ULONG before = CountAvailablePages();
    PVOID base = MmAllocateSystemMemory(2 * PAGE_SIZE, PAGE_READWRITE);
    Record(base != nullptr);
    if (!base)
        return;
    Record(MmFreeSystemMemory(base, 0));
    Record(before - CountAvailablePages());
    Record(MmIsAddressValid(base));
    PVOID again = MmAllocateSystemMemory(2 * PAGE_SIZE, PAGE_READWRITE);
    Record(again != nullptr);
    Record(again == base);
    if (again)
        Record(MmFreeSystemMemory(again, 2 * PAGE_SIZE));
    Record(before - CountAvailablePages());
}

// --- Contiguous memory

void CheckContiguousBasics() {
    ULONG before = CountAvailablePages();
    PVOID base = MmAllocateContiguousMemory(2 * PAGE_SIZE + PAGE_SIZE / 2);
    Record(base != nullptr);
    if (!base)
        return;
    Record(before - CountAvailablePages());
    Record(MmQueryAllocationSize(base));
    Record(MmQueryAddressProtect(base));
    Record(reinterpret_cast<ULONG>(base) >> 28);
    Record(reinterpret_cast<ULONG>(base) - MmGetPhysicalAddress(base));
    MmSetAddressProtect(base, PAGE_SIZE, PAGE_READONLY);
    Record(MmQueryAddressProtect(base));
    MmSetAddressProtect(base, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Record(MmQueryAddressProtect(base));
    MmSetAddressProtect(base, PAGE_SIZE, PAGE_READWRITE);
    Record(MmQueryAddressProtect(base));
    MmFreeContiguousMemory(base);
    Record(before - CountAvailablePages());
}

void CheckContiguousProtections() {
    constexpr ULONG PROTECTIONS[] = {PAGE_READWRITE | PAGE_NOCACHE, PAGE_READWRITE | PAGE_WRITECOMBINE, PAGE_READONLY, PAGE_EXECUTE_READWRITE,
                                     PAGE_NOACCESS, 0, PAGE_READWRITE | PAGE_GUARD};
    for (ULONG protect : PROTECTIONS) {
        PVOID base = MmAllocateContiguousMemoryEx(PAGE_SIZE, 0, 0xFFFFFFFF, 0, protect);
        Record(base ? MmQueryAddressProtect(base) : 0xFFFFFFFF);
        if (base)
            MmFreeContiguousMemory(base);
    }
}

// The pages stay allocated: nothing here says how the kernel frees a page it handed out with this flag, and the memory is never touched.
void CheckContiguousOldVideoFlag() {
    constexpr ULONG PAGE_OLD_VIDEO = 0x800;
    PVOID base = MmAllocateContiguousMemoryEx(PAGE_SIZE, 0, 0xFFFFFFFF, 0, PAGE_READWRITE | PAGE_OLD_VIDEO);
    Record(base != nullptr);
    if (!base)
        return;
    Record(reinterpret_cast<ULONG>(base) >> 28);
    Record(MmQueryAddressProtect(base));
    Record(MmGetPhysicalAddress(base) >> 28);
    Record(reinterpret_cast<ULONG>(base) - MmGetPhysicalAddress(base));
}

// The requests name a range in the middle of the console's memory, far from what the kernel and the title hold, so the addresses answered are the
// placement rule's alone.
void CheckContiguousRangeAndAlignment() {
    struct REQUEST {
        ULONG Bytes, Lowest, Highest, Alignment;
    };
    constexpr REQUEST REQUESTS[] = {
        {3 * PAGE_SIZE, 0, 0x01FF5FFF, 0},        {3 * PAGE_SIZE, 0, 0x01FF5FFF, 0x10000},          {0x13 * PAGE_SIZE, 0, 0x01FF5FFF, 0x10000},
        {PAGE_SIZE, 0x01000000, 0x01000FFF, 0},   {2 * PAGE_SIZE, 0x01000000, 0x01000FFF, 0},       {PAGE_SIZE, 0x01800000, 0x017FFFFF, 0},
        {3 * PAGE_SIZE, 0, 0x01FF5FFF, 0x4000},   {PAGE_SIZE / 2, 0x01400000, 0x01403FFF, 0x2000},
    };
    for (const REQUEST &request : REQUESTS) {
        PVOID base = MmAllocateContiguousMemoryEx(request.Bytes, request.Lowest, request.Highest, request.Alignment, PAGE_READWRITE);
        Record(base ? MmGetPhysicalAddress(base) : 0xFFFFFFFF);
        if (base)
            MmFreeContiguousMemory(base);
    }
}

// --- Mapped device memory

void CheckMapIoSpace() {
    // The GPU's registers, which every kernel maps for itself.
    PVOID gpu = MmMapIoSpace(0xFD000000, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Record(reinterpret_cast<ULONG>(gpu));
    if (gpu)
        MmUnmapIoSpace(gpu, PAGE_SIZE);
    Record(MmIsAddressValid(reinterpret_cast<PVOID>(0xFD000000)));

    // Two pages of ordinary memory, mapped a second time.
    auto pages = static_cast<volatile ULONG *>(MmAllocateContiguousMemory(2 * PAGE_SIZE));
    Record(pages != nullptr);
    if (pages) {
        pages[0] = 0x600DF00D;
        ULONG before = CountAvailablePages();
        ULONG physical = MmGetPhysicalAddress(const_cast<ULONG *>(pages));
        auto mapped = static_cast<volatile ULONG *>(MmMapIoSpace(physical, 2 * PAGE_SIZE, PAGE_READWRITE));
        Record(mapped != nullptr);
        if (mapped) {
            Record(mapped != pages);
            Record(reinterpret_cast<ULONG>(mapped) >> 28);
            Record(MmIsAddressValid(const_cast<ULONG *>(mapped)));
            Record(MmGetPhysicalAddress(const_cast<ULONG *>(mapped)) - physical);
            Record(MmQueryAddressProtect(const_cast<ULONG *>(mapped)));
            Record(MmIsAddressValid(const_cast<ULONG *>(mapped)) ? mapped[0] : 0);
            Record(before - CountAvailablePages());
            if (mapped != pages)
                MmUnmapIoSpace(const_cast<ULONG *>(mapped), 2 * PAGE_SIZE);
            Record(mapped != pages && MmIsAddressValid(const_cast<ULONG *>(mapped)));
        }
        MmFreeContiguousMemory(const_cast<ULONG *>(pages));
    }

    // The flash memory's image below the top one: only the address answered, never read.
    PVOID flash = MmMapIoSpace(0xFF800000, PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    Record(reinterpret_cast<ULONG>(flash));
    Record(flash ? MmIsAddressValid(flash) : 0xFFFFFFFF);
    if (flash)
        MmUnmapIoSpace(flash, PAGE_SIZE);
}

// --- Virtual memory

void CheckVirtualReserveCommitQuery() {
    PVOID base = nullptr;
    SIZE_T size = 0x30000;
    Record(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE, PAGE_READWRITE));
    if (!base)
        return;
    Record(reinterpret_cast<ULONG>(base) & 0xFFFF);
    Record(size);
    MEMORY_BASIC_INFORMATION information = {};
    Record(NtQueryVirtualMemory(base, &information));
    Record(reinterpret_cast<ULONG>(information.AllocationBase) - reinterpret_cast<ULONG>(base));
    Record(information.AllocationProtect);
    Record(information.RegionSize);
    Record(information.State);
    Record(information.Protect);
    Record(information.Type);

    PVOID page = static_cast<UCHAR *>(base) + 2 * PAGE_SIZE;
    SIZE_T pageSize = PAGE_SIZE;
    Record(NtAllocateVirtualMemory(&page, 0, &pageSize, MEM_COMMIT, PAGE_READONLY));
    information = {};
    NtQueryVirtualMemory(static_cast<UCHAR *>(base) + 2 * PAGE_SIZE, &information);
    Record(reinterpret_cast<ULONG>(information.BaseAddress) - reinterpret_cast<ULONG>(base));
    Record(information.RegionSize);
    Record(information.State);
    Record(information.Protect);
    information = {};
    NtQueryVirtualMemory(static_cast<UCHAR *>(base) + 3 * PAGE_SIZE, &information);
    Record(information.RegionSize);
    Record(information.State);
    Record(information.Protect);
    information = {};
    NtQueryVirtualMemory(static_cast<UCHAR *>(base) + 2 * PAGE_SIZE + 0x123, &information);
    Record(reinterpret_cast<ULONG>(information.BaseAddress) - reinterpret_cast<ULONG>(base));
    Record(ReleaseRegion(base));
    information = {};
    Record(NtQueryVirtualMemory(base, &information));
    Record(information.State);
}

void CheckVirtualDecommitZeroSize() {
    // From the region's base.
    auto region = static_cast<UCHAR *>(AllocateRegion(4 * PAGE_SIZE, true));
    Record(region != nullptr);
    if (!region)
        return;
    PVOID base = region;
    SIZE_T size = 0;
    Record(NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT));
    Record(size);
    Record(reinterpret_cast<ULONG>(base) - reinterpret_cast<ULONG>(region));
    Record(QueryState(region));
    Record(QueryState(region + 2 * PAGE_SIZE));
    Record(ReleaseRegion(region));

    // From an address inside its second page.
    region = static_cast<UCHAR *>(AllocateRegion(4 * PAGE_SIZE, true));
    if (!region)
        return;
    base = region + PAGE_SIZE + 0x234;
    size = 0;
    Record(NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT));
    Record(size);
    Record(reinterpret_cast<ULONG>(base) - reinterpret_cast<ULONG>(region));
    Record(QueryState(region));
    Record(QueryState(region + PAGE_SIZE));
    Record(QueryState(region + 2 * PAGE_SIZE));
    Record(ReleaseRegion(region));
}

void CheckVirtualFreeStatuses() {
    constexpr ULONG PIECE = 0x10000, PIECES = 4;
    auto region = static_cast<UCHAR *>(AllocateRegion(PIECES * PIECE, false));
    Record(region != nullptr);
    if (!region)
        return;

    // A release of the region's first piece, then of a piece in its middle.
    PVOID base = region;
    SIZE_T size = PIECE;
    Record(NtFreeVirtualMemory(&base, &size, MEM_RELEASE));
    Record(size);
    Record(QueryState(region));
    Record(QueryState(region + PIECE));
    base = region + 2 * PIECE;
    size = PIECE;
    Record(NtFreeVirtualMemory(&base, &size, MEM_RELEASE));
    Record(QueryState(region + 2 * PIECE));
    Record(QueryState(region + 3 * PIECE));

    // Calls that free nothing.
    base = region + 3 * PIECE;
    size = PAGE_SIZE;
    Record(NtFreeVirtualMemory(&base, &size, 0));
    base = region + 3 * PIECE;
    size = PAGE_SIZE;
    Record(NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT | MEM_RELEASE));
    base = reinterpret_cast<PVOID>(0x60000000);
    size = 0;
    Record(NtFreeVirtualMemory(&base, &size, MEM_RELEASE));
    base = region + 3 * PIECE + PAGE_SIZE;
    size = 0;
    Record(NtFreeVirtualMemory(&base, &size, MEM_RELEASE));
    base = region + 3 * PIECE;
    size = PAGE_SIZE;
    Record(NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT));

    // What is left of the region, piece by piece, and the last piece once more.
    ULONG released = 0;
    for (ULONG piece = 0; piece < PIECES; piece++) {
        if (NT_SUCCESS(ReleaseRegion(region + piece * PIECE)))
            released++;
    }
    Record(released);
    Record(ReleaseRegion(region + 3 * PIECE));
}

void CheckVirtualAllocateStatuses() {
    struct REQUEST {
        ULONG Base, ZeroBits, Bytes, Type, Protect;
    };
    constexpr ULONG FREE_BASE = 0x50000000; // far above what the title and its heap use
    constexpr REQUEST REQUESTS[] = {
        {0, 0, 0x10000, MEM_RESERVE | 0x400000, PAGE_READWRITE},                    // a type bit outside reserve, commit, top-down and reset
        {0, 0, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, 0x08},                          // PAGE_WRITECOPY
        {0, 0, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, 0x80},                          // PAGE_EXECUTE_WRITECOPY
        {0, 0, PAGE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS | PAGE_GUARD},
        {FREE_BASE + 0x100000, 1, 0x10000, MEM_RESERVE, PAGE_READWRITE},            // zero bits with a fixed address
        {0, 22, 0x10000, MEM_RESERVE, PAGE_READWRITE},                              // more zero bits than an address has room for
        {0, 0, 0, MEM_RESERVE, PAGE_READWRITE},                                     // no size
        {0, 0, PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE},                              // commit alone, no address
        {FREE_BASE + 0x200000, 0, PAGE_SIZE, MEM_COMMIT, PAGE_READWRITE},           // commit alone at an address nothing reserved
        {0, 0, PAGE_SIZE, 0, PAGE_READWRITE},                                       // no type
        {0, 0, PAGE_SIZE, MEM_RESERVE, 0},                                          // no protection
        {0x80000000, 0, 0x10000, MEM_RESERVE, PAGE_READWRITE},                      // a kernel address
        {0x1000, 0, PAGE_SIZE, MEM_RESERVE, PAGE_READWRITE},                        // below the first 64 KB
        {0, 0, 0x80000000, MEM_RESERVE, PAGE_READWRITE},                            // more than the address space
        {FREE_BASE + 0x301234, 0, 0x10000, MEM_RESERVE, PAGE_READWRITE},            // a fixed address inside a page
    };
    for (const REQUEST &request : REQUESTS) {
        PVOID base = reinterpret_cast<PVOID>(request.Base);
        SIZE_T size = request.Bytes;
        NTSTATUS status = NtAllocateVirtualMemory(&base, request.ZeroBits, &size, request.Type, request.Protect);
        Record(status);
        if (NT_SUCCESS(status))
            ReleaseRegion(base);
    }

    // The same fixed range twice.
    PVOID first = reinterpret_cast<PVOID>(FREE_BASE);
    SIZE_T size = 0x10000;
    Record(NtAllocateVirtualMemory(&first, 0, &size, MEM_RESERVE, PAGE_READWRITE));
    PVOID second = reinterpret_cast<PVOID>(FREE_BASE);
    size = 0x10000;
    NTSTATUS status = NtAllocateVirtualMemory(&second, 0, &size, MEM_RESERVE, PAGE_READWRITE);
    Record(status);
    ReleaseRegion(first);
}

void CheckVirtualProtect() {
    auto region = static_cast<UCHAR *>(AllocateRegion(0x10000, false));
    Record(region != nullptr);
    if (!region)
        return;
    PVOID base = region;
    SIZE_T size = 3 * PAGE_SIZE;
    NtAllocateVirtualMemory(&base, 0, &size, MEM_COMMIT, PAGE_READWRITE);

    // One page read-only, then all three back: the second call's range holds pages of two protections.
    ULONG old = 0xAAAAAAAA;
    base = region + PAGE_SIZE;
    size = PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_READONLY, &old));
    Record(old);
    Record(MmQueryAddressProtect(region + PAGE_SIZE));
    old = 0xAAAAAAAA;
    base = region;
    size = 3 * PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_READWRITE, &old));
    Record(old);
    old = 0xAAAAAAAA;
    base = region;
    size = 3 * PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_NOACCESS, &old));
    Record(old);
    Record(MmQueryAddressProtect(region));
    Record(MmIsAddressValid(region));
    base = region;
    size = 3 * PAGE_SIZE;
    NtProtectVirtualMemory(&base, &size, PAGE_READWRITE, &old);

    // Calls that should change nothing.
    old = 0xAAAAAAAA;
    base = region;
    size = 0;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_READONLY, &old));
    Record(old);
    base = region;
    size = PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, 0, &old));
    base = region + 4 * PAGE_SIZE; // reserved, never committed
    size = PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_READONLY, &old));
    base = reinterpret_cast<PVOID>(0x60000000);
    size = PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_READONLY, &old));
    base = region + 2 * PAGE_SIZE; // the last committed page and the first that is not
    size = 2 * PAGE_SIZE;
    Record(NtProtectVirtualMemory(&base, &size, PAGE_READONLY, &old));
    Record(MmQueryAddressProtect(region + 2 * PAGE_SIZE));
    Record(ReleaseRegion(region));
}

// Each protection on a page of its own: what the two queries say afterwards. The pages are never touched.
void CheckVirtualProtectionsReported() {
    constexpr ULONG PROTECTIONS[] = {PAGE_READWRITE | PAGE_GUARD, PAGE_READWRITE | PAGE_NOCACHE, PAGE_READWRITE | PAGE_WRITECOMBINE, PAGE_READONLY | PAGE_GUARD,
                                     PAGE_EXECUTE_READWRITE,      PAGE_EXECUTE_READ,             PAGE_EXECUTE,                       PAGE_NOACCESS};
    for (ULONG protect : PROTECTIONS) {
        PVOID base = nullptr;
        SIZE_T size = PAGE_SIZE;
        NTSTATUS status = NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE | MEM_COMMIT, protect);
        if (!NT_SUCCESS(status)) {
            Record(status);
            Record(status);
            continue;
        }
        MEMORY_BASIC_INFORMATION information = {};
        NtQueryVirtualMemory(base, &information);
        Record(information.Protect);
        Record(MmQueryAddressProtect(base));
        ReleaseRegion(base);
    }
}

void CheckVirtualTopDown() {
    constexpr ULONG SIZES[] = {0x10000, 0x10000, PAGE_SIZE, 0x18000};
    PVOID regions[4] = {};
    for (ULONG i = 0; i < 4; i++) {
        SIZE_T size = SIZES[i];
        NTSTATUS status = NtAllocateVirtualMemory(&regions[i], 0, &size, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE);
        Record(NT_SUCCESS(status) ? reinterpret_cast<ULONG>(regions[i]) : static_cast<ULONG>(status));
    }
    for (PVOID region : regions) {
        if (region)
            ReleaseRegion(region);
    }
}

// Where regions go when the caller names no address: distances from the first one, so the title's own layout does not show.
void CheckVirtualPlacement() {
    auto a = reinterpret_cast<ULONG>(AllocateRegion(0x10000, false));
    auto b = reinterpret_cast<ULONG>(AllocateRegion(0x10000, false));
    auto c = reinterpret_cast<ULONG>(AllocateRegion(0x10000, false));
    Record(a && b && c);
    if (!a || !b || !c)
        return;
    Record(a & 0xFFFF);
    Record(b - a);
    Record(c - a);
    ReleaseRegion(reinterpret_cast<PVOID>(a));
    auto d = reinterpret_cast<ULONG>(AllocateRegion(0x10000, false));
    Record(d - a);
    auto e = reinterpret_cast<ULONG>(AllocateRegion(0x10000, false));
    Record(e - a);
    ReleaseRegion(reinterpret_cast<PVOID>(b));
    auto f = reinterpret_cast<ULONG>(AllocateRegion(0x20000, false));
    Record(f - a);
    auto g = reinterpret_cast<ULONG>(AllocateRegion(PAGE_SIZE, false));
    Record(g - a);
    for (ULONG region : {c, d, e, f, g}) {
        if (region)
            ReleaseRegion(reinterpret_cast<PVOID>(region));
    }
}

void CheckStatistics() {
    MM_STATISTICS statistics = {};
    statistics.Length = sizeof(statistics);
    Record(MmQueryStatistics(&statistics));
    Record(statistics.TotalPhysicalPages);
    MM_STATISTICS wrong = {};
    Record(MmQueryStatistics(&wrong));
    wrong.Length = sizeof(wrong) - 4;
    Record(MmQueryStatistics(&wrong));
    wrong.Length = sizeof(wrong) + 4;
    Record(MmQueryStatistics(&wrong));

    // A region's first page is committed before the counts are taken, so the page table it needs is not counted with the sixteen pages that follow.
    auto region = static_cast<UCHAR *>(AllocateRegion(0x20000, false));
    Record(region != nullptr);
    if (!region)
        return;
    PVOID base = region;
    SIZE_T size = PAGE_SIZE;
    NtAllocateVirtualMemory(&base, 0, &size, MEM_COMMIT, PAGE_READWRITE);
    MM_STATISTICS before = {}, committed = {}, decommitted = {};
    before.Length = committed.Length = decommitted.Length = sizeof(MM_STATISTICS);
    MmQueryStatistics(&before);
    base = region + PAGE_SIZE;
    size = 16 * PAGE_SIZE;
    NtAllocateVirtualMemory(&base, 0, &size, MEM_COMMIT, PAGE_READWRITE);
    MmQueryStatistics(&committed);
    Record(before.AvailablePages - committed.AvailablePages);
    Record(committed.VirtualMemoryBytesCommitted - before.VirtualMemoryBytesCommitted);
    Record(committed.VirtualMemoryBytesReserved - before.VirtualMemoryBytesReserved);
    base = region + PAGE_SIZE;
    size = 16 * PAGE_SIZE;
    NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT);
    MmQueryStatistics(&decommitted);
    Record(before.AvailablePages - decommitted.AvailablePages);
    Record(decommitted.VirtualMemoryBytesCommitted - before.VirtualMemoryBytesCommitted);
    ReleaseRegion(region);
    MmQueryStatistics(&decommitted);
    Record(before.VirtualMemoryBytesReserved - decommitted.VirtualMemoryBytesReserved);
}

void CheckAddressQueries() {
    constexpr ULONG ADDRESSES[] = {0x00000000, 0x00010000, 0x7FFE0000, 0x80000000, 0x80010000, 0xD0000000,
                                   0xFD000000, 0xFEC00000, 0xFF800000, 0xFFC00000, 0xFFFFF000};
    for (ULONG address : ADDRESSES)
        Record(MmIsAddressValid(reinterpret_cast<PVOID>(address)));
    Record(MmQueryAddressProtect(reinterpret_cast<PVOID>(0x00010000)));
    Record(MmQueryAddressProtect(reinterpret_cast<PVOID>(0x80010000)));
    Record(MmQueryAddressProtect(reinterpret_cast<PVOID>(0x00000000)));
    Record(MmQueryAddressProtect(reinterpret_cast<PVOID>(0xFD000000)));
    Record(MmGetPhysicalAddress(reinterpret_cast<PVOID>(0x80010000)));
    ULONG onStack = 0;
    Record(MmQueryAddressProtect(&onStack));
}

const CHECK CHECKS[] = {
    {"mm.system_memory.allocate_free",
     "allocated,pages_taken,allocation_size,protect,valid,sum_read_back,free_returns,pages_missing_after_free,valid_after_free", CheckSystemMemoryAllocateFree},
    {"mm.contiguous.basics",
     "allocated,pages_taken,allocation_size,protect,address_top_digit,address_minus_physical,protect_after_readonly,protect_after_nocache,"
     "protect_after_readwrite,pages_missing_after_free",
     CheckContiguousBasics},
    {"mm.contiguous.protections",
     "readwrite_nocache,readwrite_writecombine,readonly,execute_readwrite,noaccess,protect_zero,readwrite_guard", CheckContiguousProtections},
    {"mm.contiguous.range_and_alignment",
     "below_1ff6000,below_1ff6000_align_64k,big_below_1ff6000_align_64k,one_page_range,two_pages_in_one_page_range,lowest_above_highest,"
     "below_1ff6000_align_16k,half_page_align_8k",
     CheckContiguousRangeAndAlignment},
    {"mm.map_io_space",
     "gpu_address,gpu_valid_after_unmap,pages_allocated,mapped,mapped_elsewhere,mapped_top_digit,mapped_valid,physical_difference,mapped_protect,"
     "read_through_mapping,pages_taken,valid_after_unmap,flash_address,flash_valid",
     CheckMapIoSpace},
    {"mm.virtual.reserve_commit_query",
     "reserve_status,base_low_16_bits,reserved_size,query_status,allocation_base_offset,allocation_protect,region_size,state,protect,type,commit_status,"
     "committed_base_offset,committed_region_size,committed_state,committed_protect,next_region_size,next_state,next_protect,inside_page_base_offset,"
     "release_status,query_after_release_status,state_after_release",
     CheckVirtualReserveCommitQuery},
    {"mm.virtual.decommit_zero_size",
     "allocated,status,size_returned,base_offset_returned,first_page_state,third_page_state,release_status,inside_status,inside_size_returned,"
     "inside_base_offset_returned,inside_first_page_state,inside_second_page_state,inside_third_page_state,inside_release_status",
     CheckVirtualDecommitZeroSize},
    {"mm.virtual.free_statuses",
     "reserved,first_piece_status,first_piece_size,first_piece_state,second_piece_state,middle_piece_status,third_piece_state,fourth_piece_state,"
     "no_type_status,decommit_and_release_status,nothing_allocated_status,not_at_base_status,decommit_reserved_status,pieces_released_at_end,"
     "release_again_status",
     CheckVirtualFreeStatuses},
    {"mm.virtual.allocate_statuses",
     "type_bit_400000,writecopy,execute_writecopy,noaccess_guard,zero_bits_fixed_address,zero_bits_22,size_zero,commit_alone,commit_alone_unreserved,"
     "type_zero,protect_zero,kernel_address,below_64k,size_2gb,address_inside_page,fixed_first,fixed_again",
     CheckVirtualAllocateStatuses},
    {"mm.virtual.protect",
     "reserved,readonly_status,readonly_old,readonly_queried,mixed_range_status,mixed_range_old,noaccess_status,noaccess_old,noaccess_queried,"
     "noaccess_valid,size_zero_status,size_zero_old,protect_zero_status,not_committed_status,not_allocated_status,partly_committed_status,"
     "partly_committed_queried,release_status",
     CheckVirtualProtect},
    {"mm.virtual.protections_reported",
     "readwrite_guard,readwrite_guard_mm,readwrite_nocache,readwrite_nocache_mm,readwrite_writecombine,readwrite_writecombine_mm,readonly_guard,"
     "readonly_guard_mm,execute_readwrite,execute_readwrite_mm,execute_read,execute_read_mm,execute,execute_mm,noaccess,noaccess_mm",
     CheckVirtualProtectionsReported},
    {"mm.virtual.top_down", "first_64k,second_64k,one_page,then_96k", CheckVirtualTopDown},
    {"mm.virtual.placement",
     "reserved,first_low_16_bits,second_offset,third_offset,after_first_freed_offset,next_offset,128k_after_second_freed_offset,one_page_offset",
     CheckVirtualPlacement},
    {"mm.statistics",
     "status,total_pages,length_zero_status,length_short_status,length_long_status,reserved,commit_16_pages_taken,commit_16_bytes_committed,"
     "commit_16_bytes_reserved,pages_missing_after_decommit,bytes_committed_after_decommit,bytes_reserved_given_back",
     CheckStatistics},
    {"mm.address_queries",
     "valid_0,valid_10000,valid_7ffe0000,valid_80000000,valid_80010000,valid_d0000000,valid_fd000000,valid_fec00000,valid_ff800000,valid_ffc00000,"
     "valid_fffff000,protect_10000,protect_80010000,protect_0,protect_fd000000,physical_80010000,protect_stack",
     CheckAddressQueries},
    {"mm.system_memory.free_zero_size",
     "allocated,free_zero_returns,pages_missing_after_free,valid_after_free,allocated_again,same_address_again,free_again_returns,pages_missing_at_end",
     CheckSystemMemoryFreeZeroSize, LAST},
    {"mm.contiguous.old_video_flag", "allocated,address_top_digit,protect,physical_top_digit,address_minus_physical", CheckContiguousOldVideoFlag, LATE},
};

} // namespace

const CHECK_BLOCK MemoryChecks = {CHECKS, sizeof(CHECKS) / sizeof(CHECKS[0])};

} // namespace conformance
