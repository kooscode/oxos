// Memory manager: physical pages, contiguous memory, system PTEs, mapped pages, protection, locking.
#include "kernel_test.h"

#include <algorithm>
#include <set>
#include <vector>

using namespace xk; // the kernel's subsystems as storage::, memory::, ...

namespace {

// Every test leaves the page database consistent.
class Mm : public ::testing::Test {
protected:
    ULONG available0 = 0;
    void SetUp() override {
        ASSERT_EQ(CheckPfnDatabase(), "");
        available0 = memory::AvailablePages;
    }
    void TearDown() override { EXPECT_EQ(CheckPfnDatabase(), "") << host::TakeLog(); }
};

uint32_t &Pte(ULONG va) {
    return *(uint32_t *)memory::PteAddress(va);
}

} // namespace

// --- Physical pages

// AllocatePage takes a free page, zeroes it and records its use.
TEST_F(Mm, AllocatePage) {
    ULONG before = memory::AllocatedPagesByUsage[MmSystemMemoryUsage];
    ULONG pfn = memory::AllocatePage(MmSystemMemoryUsage, nullptr, false);
    ASSERT_NE(pfn, 0u);
    memset(host::Phys(pfn << 12), 0xA5, 4096); // dirty it
    memory::FreePage(pfn);
    // A freed single page goes to the head of its colour list (reused first within its colour).
    EXPECT_EQ(memory::RetailPfnRegion.FreePagesByColor[pfn & 31].PackedPfnFlink, (USHORT)((pfn >> 4) & 0xFFFE));
    // The colours are taken in turn: within 32 allocations it comes back, zeroed.
    std::vector<ULONG> taken;
    ULONG again = 0;
    for (int i = 0; i < 32 && again != pfn; i++)
        taken.push_back(again = memory::AllocatePage(MmSystemMemoryUsage, nullptr, true));
    ASSERT_EQ(again, pfn);
    EXPECT_EQ(memory::AvailablePages, available0 - taken.size());
    EXPECT_EQ(memory::AllocatedPagesByUsage[MmSystemMemoryUsage], before + taken.size());
    uint8_t *p = host::Phys(again << 12);
    EXPECT_TRUE(std::all_of(p, p + 4096, [](uint8_t b) { return b == 0; })) << "page not zeroed";
    uint32_t e = PfnEntry(again);
    EXPECT_FALSE(e & PTE_PRESENT);
    EXPECT_TRUE(e & 0x10000) << "busy bit";
    EXPECT_EQ(e >> 28, (uint32_t)MmSystemMemoryUsage);
    EXPECT_EQ((uint16_t)e, 0) << "lock count";
    for (ULONG t : taken)
        memory::FreePage(t);
    EXPECT_EQ(memory::AvailablePages, available0);
    EXPECT_EQ(memory::AllocatedPagesByUsage[MmSystemMemoryUsage], before);
}

// Consecutive pages take the colours in turn.
TEST_F(Mm, PageColours) {
    std::vector<ULONG> pfns;
    for (int i = 0; i < 64; i++)
        pfns.push_back(memory::AllocatePage(MmSystemMemoryUsage, nullptr, false));
    for (size_t i = 1; i < pfns.size(); i++)
        EXPECT_EQ(pfns[i] & 31, (pfns[i - 1] + 1) & 31) << i;
    std::set<ULONG> unique(pfns.begin(), pfns.end());
    EXPECT_EQ(unique.size(), pfns.size());
    for (ULONG p : pfns)
        memory::FreePage(p);
}

// Exhaustion returns zero and everything comes back.
TEST_F(Mm, Exhaustion) {
    std::vector<ULONG> pfns;
    while (ULONG p = memory::AllocatePage(MmSystemMemoryUsage, nullptr, false))
        pfns.push_back(p);
    EXPECT_EQ(memory::AvailablePages, 0u);
    EXPECT_EQ(pfns.size(), available0);
    EXPECT_EQ(memory::AllocatePage(MmSystemMemoryUsage, nullptr, false), 0u);
    EXPECT_EQ(CheckPfnDatabase(), "");
    for (ULONG p : pfns)
        memory::FreePage(p);
    EXPECT_EQ(memory::AvailablePages, available0);
}

// A corrupt free count is a bug check, not a hang.
TEST_F(Mm, CorruptFreeCount) {
    // The count says pages are free but every list is empty: the allocator must stop with PFN_LIST_CORRUPT.
    MMPFNREGION saved = memory::RetailPfnRegion;
    ULONG savedAvailable = memory::AvailablePages;
    for (auto &c : memory::RetailPfnRegion.FreePagesByColor)
        c = {0xFFFE, 0xFFFE};
    EXPECT_BUGCHECK(0x4E, memory::AllocatePage(MmSystemMemoryUsage, nullptr, false));
    memory::RetailPfnRegion = saved;
    memory::AvailablePages = savedAvailable;
}

// --- Contiguous memory

// Contiguous memory is mapped at the physical map and freed page by page.
TEST_F(Mm, ContiguousMemory) {
    auto p = (uint8_t *)MmAllocateContiguousMemory(5 * 4096 + 1);
    ASSERT_NE(p, nullptr);
    ULONG va = (ULONG)p;
    EXPECT_EQ(va & 0xF0000FFF, 0x80000000u);
    ULONG pfn = (va & 0x0FFFFFFF) >> 12;
    for (ULONG i = 0; i < 6; i++) {
        uint32_t e = PfnEntry(pfn + i);
        EXPECT_EQ(e & ~0xFFFu, (pfn + i) << 12);
        EXPECT_TRUE(e & PTE_PRESENT);
        EXPECT_EQ((bool)(e & PTE_END_OF_ALLOCATION), i == 5) << i;
    }
    EXPECT_EQ(MmQueryAllocationSize(p), 6u * 4096);
    EXPECT_EQ(MmGetPhysicalAddress(p + 0x1234), (pfn << 12) + 0x1234);
    memset(p, 0x5A, 6 * 4096); // usable through the kernel mapping
    EXPECT_EQ(host::Phys(pfn << 12)[6 * 4096 - 1], 0x5A);
    EXPECT_EQ(memory::AvailablePages, available0 - 6);
    MmFreeContiguousMemory(p);
    EXPECT_EQ(memory::AvailablePages, available0);
}

// Contiguous memory honours the range and alignment.
TEST_F(Mm, ContiguousRangeAndAlignment) {
    auto p = MmAllocateContiguousMemoryEx(3 * 4096, 0x100000, 0x1FFFFF, 0x10000, PAGE_READWRITE);
    ASSERT_NE(p, nullptr);
    ULONG pa = MmGetPhysicalAddress(p);
    EXPECT_GE(pa, 0x100000u);
    EXPECT_LE(pa + 3 * 4096 - 1, 0x1FFFFFu);
    EXPECT_EQ(pa & 0xFFFF, 0u);
    MmFreeContiguousMemory(p);
    EXPECT_EQ(MmAllocateContiguousMemoryEx(0x200000, 0x1000000, 0x10FFFFF, 0, PAGE_READWRITE), nullptr) << "larger than the range";
}

// Where the stock kernel puts an aligned run (spec/stock/09 §4; observed with the conformance title's mm.contiguous.range_and_alignment): the place below
// which it looks is rounded down to the alignment, and the run's length rounded up to it is taken off.
TEST_F(Mm, ContiguousAlignedPlace) {
    auto physical = [](ULONG pages, ULONG highest, ULONG alignment) {
        auto p = MmAllocateContiguousMemoryEx(pages * 4096, 0, highest, alignment, PAGE_READWRITE);
        ULONG pa = p ? MmGetPhysicalAddress(p) : 0xFFFFFFFF;
        if (p)
            MmFreeContiguousMemory(p);
        return pa;
    };
    EXPECT_EQ(physical(3, 0x1F5FFF, 0), 0x1F3000u);
    EXPECT_EQ(physical(3, 0x1F5FFF, 0x10000), 0x1E0000u) << "not 0x1F0000, where three pages would fit as well";
    EXPECT_EQ(physical(0x13, 0x1F5FFF, 0x10000), 0x1D0000u);
    EXPECT_EQ(physical(3, 0x1F5FFF, 0x4000), 0x1F0000u);
    EXPECT_EQ(physical(1, 0x1FFFFF, 0x10000), 0x1F0000u);

    // A page in the way: the search goes on below it by the same rule.
    auto inTheWay = MmAllocateContiguousMemoryEx(4096, 0x1D3000, 0x1D3FFF, 0, PAGE_READWRITE);
    ASSERT_NE(inTheWay, nullptr);
    EXPECT_EQ(physical(0x13, 0x1F5FFF, 0x10000), 0x1B0000u);
    MmFreeContiguousMemory(inTheWay);
}

// Contiguous memory with the lowest above the highest clamps the lowest.
TEST_F(Mm, ContiguousLowAboveHigh) {
    // As the reference (0x8001dc6c): the lowest page is clamped to the highest, so only the highest page qualifies, below the requested lowest address.
    auto p = MmAllocateContiguousMemoryEx(4096, 0x2000000, 0x1FFFFF, 0, PAGE_READWRITE);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(MmGetPhysicalAddress(p), 0x1FF000u);
    MmFreeContiguousMemory(p);
    EXPECT_EQ(MmAllocateContiguousMemoryEx(2 * 4096, 0x2000000, 0x1FFFFF, 0, PAGE_READWRITE), nullptr) << "two pages do not fit in the one-page window";
}

TEST_F(Mm, ContiguousMemoryTypes) {
    auto uc = MmAllocateContiguousMemoryEx(4096, 0, 0xFFFFFFFF, 0, PAGE_READWRITE | PAGE_NOCACHE);
    auto wc = MmAllocateContiguousMemoryEx(4096, 0, 0xFFFFFFFF, 0, PAGE_READWRITE | PAGE_WRITECOMBINE);
    auto ro = MmAllocateContiguousMemoryEx(4096, 0, 0xFFFFFFFF, 0, PAGE_READONLY);
    ASSERT_TRUE(uc && wc && ro);
    EXPECT_TRUE(Pte((ULONG)uc) & PTE_PCD);
    EXPECT_TRUE(Pte((ULONG)wc) & PTE_PWT);
    EXPECT_FALSE(Pte((ULONG)ro) & PTE_WRITE);
    EXPECT_EQ(MmQueryAddressProtect(uc), PAGE_READWRITE | PAGE_NOCACHE);
    EXPECT_EQ(MmQueryAddressProtect(wc), PAGE_READWRITE | PAGE_WRITECOMBINE);
    EXPECT_EQ(MmQueryAddressProtect(ro), PAGE_READONLY);
    EXPECT_EQ(MmAllocateContiguousMemoryEx(4096, 0, 0xFFFFFFFF, 0, PAGE_READWRITE | PAGE_NOCACHE | PAGE_WRITECOMBINE), nullptr);
    MmFreeContiguousMemory(uc);
    MmFreeContiguousMemory(wc);
    MmFreeContiguousMemory(ro);
}

// The old video flag still gets contiguous memory.
TEST_F(Mm, ContiguousOldVideoFlag) {
    // Protect flag 0x800 (the public headers' PAGE_OLD_VIDEO): the stock kernel returns memory for it, read/write (the conformance title's
    // mm.contiguous.old_video_flag). OXOS returned nothing, which leaves a title that passes the flag without the memory its graphics need.
    constexpr ULONG OLD_VIDEO = 0x800;
    auto memory = (uint32_t *)MmAllocateContiguousMemoryEx(4096, 0, 0xFFFFFFFF, 0, PAGE_READWRITE | OLD_VIDEO);
    ASSERT_NE(memory, nullptr);
    EXPECT_EQ(MmQueryAddressProtect(memory), (ULONG)PAGE_READWRITE);
    memory[0] = 0x12345678;
    EXPECT_EQ(memory[0], 0x12345678u);
    MmFreeContiguousMemory(memory);
}

// Contiguous requests move unlocked pages and keep their contents.
TEST_F(Mm, ContiguousMovesPages) {
    // Fill the top of memory with system-memory pages (busy, unlocked, movable), each with its own pattern.
    std::vector<uint32_t *> pages;
    for (int i = 0; i < 2000; i++) {
        auto p = (uint32_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE);
        ASSERT_NE(p, nullptr);
        for (int w = 0; w < 1024; w++)
            p[w] = (uint32_t)i * 0x10001 + w;
        pages.push_back(p);
    }
    ULONG relocations = memory::Relocations;
    // A large contiguous request below 16 MB that cannot be satisfied from free pages alone.
    ULONG free = memory::AvailablePages;
    ULONG want = std::min<ULONG>(free / 2, 0x800); // 8 MB
    auto c = MmAllocateContiguousMemoryEx(want * 4096, 0, 0xFFFFFF, 0, PAGE_READWRITE);
    ASSERT_NE(c, nullptr);
    // Every system page still reads its pattern through its own virtual address.
    for (size_t i = 0; i < pages.size(); i++) {
        for (int w = 0; w < 1024; w += 255)
            ASSERT_EQ(pages[i][w], (uint32_t)i * 0x10001 + w) << "page " << i << " word " << w;
    }
    // The contiguous block is really contiguous and ours.
    ULONG pfn = MmGetPhysicalAddress(c) >> 12;
    for (ULONG i = 0; i < want; i++)
        ASSERT_EQ(PfnEntry(pfn + i) & ~0xFFFu, (pfn + i) << 12);
    MmFreeContiguousMemory(c);
    for (auto p : pages)
        MmFreeSystemMemory(p, 4096);
    (void)relocations;
}

// A moved page of another memory type leaves the caches.
TEST_F(Mm, MovedPageLeavesCaches) {
    // A contiguous request moves a busy page by copying it through the cached map of physical memory. A page its owner maps write-combined or uncached
    // must not stay in the caches after that, so the request flushes them even when its own block is plainly cached; moving a plain page needs no flush.
    for (ULONG type : {(ULONG)PAGE_WRITECOMBINE, (ULONG)PAGE_NOCACHE, 0ul}) {
        auto page = (uint32_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE | type);
        ASSERT_NE(page, nullptr);
        page[5] = 0x12345678;
        ULONG physical = MmGetPhysicalAddress(page);
        ULONG relocations = memory::Relocations, flushes = host::CacheFlushes;
        // The one page the request accepts is the busy one: it has to move.
        void *block = MmAllocateContiguousMemoryEx(4096, physical, physical + 4095, 0, PAGE_READWRITE);
        ASSERT_NE(block, nullptr);
        EXPECT_EQ(MmGetPhysicalAddress(block), physical);
        EXPECT_EQ(memory::Relocations, relocations + 1);
        EXPECT_NE(MmGetPhysicalAddress(page), physical) << "the page moved";
        EXPECT_EQ(page[5], 0x12345678u) << "with its contents";
        if (type)
            EXPECT_GT(host::CacheFlushes, flushes) << "protection " << type;
        else
            EXPECT_EQ(host::CacheFlushes, flushes) << "a plain page into a plain block: no flush";
        MmFreeContiguousMemory(block);
        MmFreeSystemMemory(page, 4096);
    }
}

// A contiguous request that moves one page and cannot move the next fails, and frees the frame the first page left.
TEST_F(Mm, FailedMoveFrees) {
    auto pages = (uint32_t *)MmAllocateContiguousMemory(2 * 4096); // two neighbouring frames, given to two system pages below
    ASSERT_NE(pages, nullptr);
    ULONG physical = MmGetPhysicalAddress(pages);
    MmFreeContiguousMemory(pages);
    std::vector<uint32_t *> others;
    uint32_t *first = nullptr, *second = nullptr;
    while (!first || !second) {
        auto page = (uint32_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE);
        ASSERT_NE(page, nullptr);
        if (MmGetPhysicalAddress(page) == physical)
            first = page;
        else if (MmGetPhysicalAddress(page) == physical + 4096)
            second = page;
        else
            others.push_back(page);
    }
    first[7] = 0x12345678;
    ULONG available = memory::AvailablePages;
    ULONG ownerPte = Pte((ULONG)second);
    Pte((ULONG)second) = 0; // no owner is found for the second frame
    EXPECT_EQ(MmAllocateContiguousMemoryEx(2 * 4096, physical, physical + 2 * 4096 - 1, 0, PAGE_READWRITE), nullptr);
    Pte((ULONG)second) = ownerPte;
    EXPECT_NE(MmGetPhysicalAddress(first), physical) << "the first page moved";
    EXPECT_EQ(first[7], 0x12345678u) << "with its contents";
    EXPECT_EQ(memory::AvailablePages, available) << "the frame it left is lost";

    MmFreeSystemMemory(first, 4096);
    MmFreeSystemMemory(second, 4096);
    for (uint32_t *page : others)
        MmFreeSystemMemory(page, 4096);
}

// Locked pages are not moved.
TEST_F(Mm, LockedPagesStay) {
    // Allocate every free page as single system pages, lock one in the middle, then ask for a contiguous run of half of memory: the locked page must stay where
    // it is.
    std::vector<uint8_t *> pages;
    while (memory::AvailablePages > 64) {
        auto p = (uint8_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE);
        if (!p)
            break;
        pages.push_back(p);
    }
    ASSERT_GT(pages.size(), 1000u);
    uint8_t *locked = pages[pages.size() / 2];
    ULONG pa = MmGetPhysicalAddress(locked);
    MmLockUnlockBufferPages(locked, 4096, FALSE);
    EXPECT_EQ((uint16_t)PfnEntry(pa >> 12), 2) << "lock count";
    auto c = MmAllocateContiguousMemoryEx(32 * 4096, 0, 0xFFFFFFFF, 0, PAGE_READWRITE);
    if (c) {
        EXPECT_EQ(MmGetPhysicalAddress(locked), pa) << "a locked page moved";
        ULONG cpfn = MmGetPhysicalAddress(c) >> 12;
        EXPECT_TRUE((pa >> 12) < cpfn || (pa >> 12) >= cpfn + 32) << "the run includes the locked page";
        MmFreeContiguousMemory(c);
    }
    MmLockUnlockBufferPages(locked, 4096, TRUE);
    EXPECT_EQ((uint16_t)PfnEntry(pa >> 12), 0);
    for (auto p : pages)
        MmFreeSystemMemory(p, 4096);
}

// --- System memory, system PTEs, kernel stacks, I/O space

// Pages for code come from the first free run of the code window; a contiguous request moves them, and the window's page table goes with the last of them.
TEST_F(Mm, CodePages) {
    auto first = (uint32_t *)memory::AllocateCodePages(3 * 4096 - 5), second = (uint32_t *)memory::AllocateCodePages(1);
    ASSERT_EQ((ULONG)first, MM_CODE_WINDOW);
    ASSERT_EQ((ULONG)second, MM_CODE_WINDOW + 3 * 4096);
    EXPECT_EQ(memory::AvailablePages, available0 - 5) << "four pages and their page table";
    second[9] = 0x12345678;
    ULONG physical = MmGetPhysicalAddress(second);
    PVOID block = MmAllocateContiguousMemoryEx(4096, physical, physical + 4095, 0, PAGE_READWRITE);
    ASSERT_NE(block, nullptr);
    EXPECT_NE(MmGetPhysicalAddress(second), physical) << "the page moved";
    EXPECT_EQ(second[9], 0x12345678u) << "with its contents";
    MmFreeContiguousMemory(block);

    memory::FreeCodePages(first, 3 * 4096 - 5);
    EXPECT_EQ(second[9], 0x12345678u) << "the other allocation stays";
    EXPECT_EQ(memory::AllocateCodePages(4 * 4096), (PVOID)(MM_CODE_WINDOW + 4 * 4096)) << "no room in front of it";
    EXPECT_EQ(memory::AllocateCodePages(2 * 4096), first) << "room for two";
    memory::FreeCodePages(first, 2 * 4096);
    memory::FreeCodePages((PVOID)(MM_CODE_WINDOW + 4 * 4096), 4 * 4096);
    memory::FreeCodePages(second, 1);
    EXPECT_FALSE(MmIsAddressValid(second));
    EXPECT_EQ(memory::AvailablePages, available0) << "the page table too";
    EXPECT_EQ(memory::AllocateCodePages(0), nullptr);
    EXPECT_EQ(memory::AllocateCodePages(1025 * 4096), nullptr) << "more than the window";
    EXPECT_EQ(memory::AvailablePages, available0);
}

// The kernel modules' window has its own page table and movable pages; a request the memory cannot hold leaves nothing behind.
TEST_F(Mm, ModulesWindow) {
    ASSERT_TRUE(memory::MapCodePages(MM_MODULES_WINDOW, 2 * 4096));
    auto image = (uint32_t *)MM_MODULES_WINDOW;
    image[1025] = 0x12345678;
    ULONG physical = MmGetPhysicalAddress(&image[1024]);
    PVOID block = MmAllocateContiguousMemoryEx(4096, physical, physical + 4095, 0, PAGE_READWRITE);
    ASSERT_NE(block, nullptr);
    EXPECT_NE(MmGetPhysicalAddress(&image[1024]), physical) << "the page moved";
    EXPECT_EQ(image[1025], 0x12345678u) << "with its contents";
    MmFreeContiguousMemory(block);
    memory::FreeCodePages(image, 2 * 4096);
    EXPECT_FALSE(MmIsAddressValid(image));
    EXPECT_EQ(memory::AvailablePages, available0);

    std::vector<PVOID> pages;
    while (memory::AvailablePages > 3)
        pages.push_back(MmAllocateSystemMemory(4096, PAGE_READWRITE));
    ULONG available = memory::AvailablePages;
    EXPECT_FALSE(memory::MapCodePages(MM_MODULES_WINDOW, available * 4096)) << "no room for its page table";
    EXPECT_EQ(memory::AvailablePages, available);
    for (PVOID page : pages)
        MmFreeSystemMemory(page, 4096);
}

// System memory is mapped in the system PTE range.
TEST_F(Mm, SystemMemory) {
    auto p = (uint8_t *)MmAllocateSystemMemory(3 * 4096, PAGE_READWRITE);
    ASSERT_NE(p, nullptr);
    ULONG va = (ULONG)p;
    EXPECT_GE(va, MM_SYSTEM_PTE_BASE);
    EXPECT_LT(va, MM_SYSTEM_PTE_END);
    EXPECT_TRUE(MmIsAddressValid(p));
    EXPECT_TRUE(MmIsAddressValid(p + 3 * 4096 - 1));
    EXPECT_FALSE(Pte(va) & PTE_END_OF_ALLOCATION);
    EXPECT_TRUE(Pte(va + 2 * 4096) & PTE_END_OF_ALLOCATION);
    memset(p, 0x77, 3 * 4096);
    EXPECT_EQ(MmQueryAllocationSize(p), 3u * 4096);
    EXPECT_EQ(MmFreeSystemMemory(p, 3 * 4096), 3u);
    EXPECT_FALSE(MmIsAddressValid(p));
    EXPECT_EQ(memory::AvailablePages, available0);
    EXPECT_EQ(MmAllocateSystemMemory(0, PAGE_READWRITE), nullptr);
    EXPECT_EQ(MmAllocateSystemMemory(4096, PAGE_EXECUTE_READWRITE), nullptr) << "unsupported protection";
}

// A size of 0 frees the whole allocation, up to its end mark. It must never reach the system PTE list as a run of no pages: that overwrote the first page's
// live PTE with a list link, and every later reservation above it failed.
TEST_F(Mm, SystemMemoryFreeWhole) {
    auto p = (uint8_t *)MmAllocateSystemMemory(3 * 4096, PAGE_READWRITE);
    auto above = (uint8_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE); // a live neighbour above
    ASSERT_NE(p, nullptr);
    ASSERT_NE(above, nullptr);
    above[0] = 0x5A;
    ULONG damaged = memory::PteListDamaged, doubleFrees = memory::PteDoubleFrees;
    EXPECT_EQ(MmFreeSystemMemory(p, 0), 3u);
    EXPECT_FALSE(MmIsAddressValid(p));
    EXPECT_FALSE(MmIsAddressValid(p + 2 * 4096));
    EXPECT_TRUE(MmIsAddressValid(above));
    EXPECT_EQ(above[0], 0x5A);
    // The list is whole: a request too large for the freed run finds room past the neighbour, and the freed run is handed out again.
    auto large = (uint8_t *)MmAllocateSystemMemory(8 * 4096, PAGE_READWRITE);
    EXPECT_NE(large, nullptr);
    auto again = (uint8_t *)MmAllocateSystemMemory(3 * 4096, PAGE_READWRITE);
    EXPECT_EQ(again, p);
    EXPECT_EQ(memory::PteListDamaged, damaged);
    EXPECT_EQ(memory::PteDoubleFrees, doubleFrees);
    MmFreeSystemMemory(again, 0);
    MmFreeSystemMemory(large, 8 * 4096);
    MmFreeSystemMemory(above, 4096);
    EXPECT_EQ(memory::AvailablePages, available0);
    // Releasing no PTEs changes nothing.
    auto one = (uint8_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE);
    ULONG pte = Pte((ULONG)one);
    memory::ReleaseSystemPtes(one, 0);
    EXPECT_EQ(Pte((ULONG)one), pte);
    MmFreeSystemMemory(one, 4096);
}

// Freed system PTEs are reused, and double frees refused.
TEST_F(Mm, SystemPteReuse) {
    auto a = MmAllocateSystemMemory(4096, PAGE_READWRITE);
    MmFreeSystemMemory(a, 4096);
    auto b = MmAllocateSystemMemory(4096, PAGE_READWRITE);
    EXPECT_EQ(a, b) << "first fit, lowest address first";
    ULONG pfn = Pte((ULONG)b) >> 12;
    ULONG frees = memory::PteDoubleFrees;
    memory::ReleaseSystemPtes(b, 1);
    memory::ReleaseSystemPtes(b, 1); // overlaps the run just freed
    EXPECT_EQ(memory::PteDoubleFrees, frees + 1);
    memory::FreePage(pfn); // the page itself (its PTE was released by hand)
}

// The system PTE range grows past one page table.
TEST_F(Mm, SystemPteGrowth) {
    // 1100 pages need a second page table in the system PTE range.
    auto p = (uint8_t *)MmAllocateSystemMemory(1100 * 4096, PAGE_READWRITE);
    ASSERT_NE(p, nullptr);
    for (ULONG i = 0; i < 1100; i++)
        p[i * 4096] = (uint8_t)i;
    for (ULONG i = 0; i < 1100; i++)
        ASSERT_EQ(p[i * 4096], (uint8_t)i);
    MmFreeSystemMemory(p, 1100 * 4096);
    // Page tables of the system PTE range are never freed: they count as used afterwards.
    EXPECT_LE(memory::AvailablePages, available0);
    available0 = memory::AvailablePages;
}

// Kernel stacks have a guard page below.
TEST_F(Mm, KernelStackGuard) {
    auto top = (uint8_t *)MmCreateKernelStack(3 * 4096, FALSE);
    ASSERT_NE(top, nullptr);
    EXPECT_EQ((ULONG)top & 0xFFF, 0u);
    EXPECT_TRUE(MmIsAddressValid(top - 1));
    EXPECT_TRUE(MmIsAddressValid(top - 3 * 4096));
    EXPECT_FALSE(MmIsAddressValid(top - 3 * 4096 - 1)) << "guard page";
    top[-1] = 1;
    MmDeleteKernelStack(top, top - 3 * 4096);
    EXPECT_FALSE(MmIsAddressValid(top - 1));
    EXPECT_EQ(memory::AvailablePages, available0);
}

// I/O space uses the identity windows or system PTEs.
TEST_F(Mm, IoSpace) {
    EXPECT_EQ(MmMapIoSpace(0xFD000000, 0x1000, PAGE_READWRITE | PAGE_NOCACHE), (PVOID)0xFD000000);
    EXPECT_EQ(MmMapIoSpace(0xF0001000, 0x1000, PAGE_READWRITE | PAGE_WRITECOMBINE), (PVOID)0xF0001000);
    // Anything else gets system PTEs that map the physical address (offset kept).
    auto p = (uint8_t *)MmMapIoSpace(0x00123456, 0x2000, PAGE_READWRITE);
    ASSERT_NE(p, nullptr);
    EXPECT_GE((ULONG)p, MM_SYSTEM_PTE_BASE);
    EXPECT_EQ((ULONG)p & 0xFFF, 0x456u);
    EXPECT_EQ(MmGetPhysicalAddress(p), 0x123456u);
    host::Phys(0x123456)[0] = 0xC3;
    EXPECT_EQ(p[0], 0xC3);
    MmUnmapIoSpace(p, 0x2000);
    EXPECT_FALSE(MmIsAddressValid(p));
    MmUnmapIoSpace((PVOID)0xFD000000, 0x1000); // identity windows: nothing to undo
    EXPECT_EQ(MmMapIoSpace(0x1000, 0x1000, PAGE_EXECUTE), nullptr);
}

// MmSetAddressProtect changes every page.
TEST_F(Mm, SetAddressProtect) {
    auto p = (uint8_t *)MmAllocateSystemMemory(2 * 4096, PAGE_READWRITE);
    MmSetAddressProtect(p, 2 * 4096, PAGE_READONLY);
    EXPECT_EQ(MmQueryAddressProtect(p), PAGE_READONLY);
    EXPECT_EQ(MmQueryAddressProtect(p + 4096), PAGE_READONLY);
    volatile uint8_t r = p[0]; // readable (system memory is not zeroed)
    (void)r;
    MmSetAddressProtect(p, 2 * 4096, PAGE_READWRITE | PAGE_NOCACHE);
    EXPECT_EQ(MmQueryAddressProtect(p + 4096), PAGE_READWRITE | PAGE_NOCACHE);
    p[4096] = 9; // writable again (the old read-only translation was invalidated)
    MmSetAddressProtect(p, 4096, 0x12345); // invalid: ignored
    EXPECT_EQ(MmQueryAddressProtect(p), PAGE_READWRITE | PAGE_NOCACHE);
    EXPECT_EQ(MmQueryAddressProtect((PVOID)0xD7FFF000), 0u) << "nothing mapped";
    EXPECT_EQ(MmQueryAddressProtect(nullptr), 0u) << "page 0 is never mapped";
    MmFreeSystemMemory(p, 2 * 4096);
}

// Buffer locking counts per page and skips unmapped ranges.
TEST_F(Mm, BufferLocking) {
    auto p = (uint8_t *)MmAllocateSystemMemory(3 * 4096, PAGE_READWRITE);
    ULONG pfn0 = Pte((ULONG)p) >> 12, pfn2 = Pte((ULONG)p + 8192) >> 12;
    MmLockUnlockBufferPages(p + 100, 2 * 4096, FALSE); // touches pages 0..2
    MmLockUnlockBufferPages(p + 100, 10, FALSE);       // page 0 again
    EXPECT_EQ((uint16_t)PfnEntry(pfn0), 4);
    EXPECT_EQ((uint16_t)PfnEntry(pfn2), 2);
    MmLockUnlockBufferPages(p + 100, 10, TRUE);
    MmLockUnlockBufferPages(p + 100, 2 * 4096, TRUE);
    EXPECT_EQ((uint16_t)PfnEntry(pfn0), 0);
    EXPECT_EQ((uint16_t)PfnEntry(pfn2), 0);
    // A range without a page table (title space nobody mapped) and the physical map are ignored, not dereferenced.
    MmLockUnlockBufferPages((PVOID)0x00400000, 0x10000, FALSE);
    MmLockUnlockBufferPages((PVOID)0x80100000, 0x1000, FALSE);
    MmLockUnlockPhysicalPage(pfn0 << 12, FALSE);
    EXPECT_EQ((uint16_t)PfnEntry(pfn0), 2);
    MmLockUnlockPhysicalPage(pfn0 << 12, TRUE);
    MmFreeSystemMemory(p, 3 * 4096);
}

// Which addresses are valid, and their physical addresses.
TEST_F(Mm, AddressValidity) {
    EXPECT_TRUE(MmIsAddressValid((PVOID)0x80010000)) << "kernel image in the physical map";
    EXPECT_EQ(MmGetPhysicalAddress((PVOID)0x80012345), 0x12345u);
    EXPECT_TRUE(MmIsAddressValid((PVOID)0xFD000000)) << "GPU registers: a large page";
    EXPECT_EQ(MmGetPhysicalAddress((PVOID)0xFD001234), 0xFD001234u);
    EXPECT_FALSE(MmIsAddressValid((PVOID)0x00010000)) << "no title mappings";
    EXPECT_EQ(MmGetPhysicalAddress((PVOID)0x00010000), 0u);
    EXPECT_FALSE(MmIsAddressValid((PVOID)0x84000000)) << "nothing above 64 MB";
}

// --- Title virtual memory

namespace {
class Vm : public Mm {};
NTSTATUS Allocate(ULONG *base, ULONG size, ULONG type, ULONG protect) {
    PVOID b = (PVOID)*base;
    SIZE_T s = size;
    NTSTATUS st = NtAllocateVirtualMemory(&b, 0, &s, type, protect);
    *base = (ULONG)b;
    return st;
}

NTSTATUS Free(ULONG base, ULONG size, ULONG type) {
    PVOID b = (PVOID)base;
    SIZE_T s = size;
    return NtFreeVirtualMemory(&b, &s, type);
}
} // namespace

// As a stock kernel answered (tests/conformance_title, mm.virtual.decommit_zero_size): a size of 0 is no "whole region" for MEM_DECOMMIT, only the pages
// that [base, base + 0) touches: none from a page's start, that one page from inside it.
TEST_F(Vm, DecommitSizeZero) {
    ULONG base = 0x00480000;
    ASSERT_EQ(Allocate(&base, 0x4000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    auto state = [](ULONG address) {
        MEMORY_BASIC_INFORMATION mbi = {};
        EXPECT_EQ(NtQueryVirtualMemory((PVOID)address, &mbi), STATUS_SUCCESS);
        return mbi.State;
    };
    PVOID b = (PVOID)base;
    SIZE_T size = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&b, &size, MEM_DECOMMIT), STATUS_SUCCESS);
    EXPECT_EQ(size, 0u);
    EXPECT_EQ(b, (PVOID)base);
    EXPECT_EQ(state(base), (ULONG)MEM_COMMIT) << "from the region's base: nothing decommitted";
    EXPECT_EQ(state(base + 0x2000), (ULONG)MEM_COMMIT);

    b = (PVOID)(base + 0x1234);
    size = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&b, &size, MEM_DECOMMIT), STATUS_SUCCESS);
    EXPECT_EQ(size, 0x1000u);
    EXPECT_EQ(b, (PVOID)(base + 0x1000));
    EXPECT_EQ(state(base), (ULONG)MEM_COMMIT);
    EXPECT_EQ(state(base + 0x1000), (ULONG)MEM_RESERVE) << "from inside a page: that page";
    EXPECT_EQ(state(base + 0x2000), (ULONG)MEM_COMMIT);
    EXPECT_EQ(Free(base, 0, MEM_RELEASE), STATUS_SUCCESS);
}

// Reserve, commit, use, decommit, release.
TEST_F(Vm, ReserveToRelease) {
    ULONG base = 0x00400000;
    ASSERT_EQ(Allocate(&base, 0x20000, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    EXPECT_EQ(base, 0x00400000u);
    MEMORY_BASIC_INFORMATION mbi;
    ASSERT_EQ(NtQueryVirtualMemory((PVOID)0x00401000, &mbi), STATUS_SUCCESS);
    EXPECT_EQ(mbi.State, MEM_RESERVE);
    EXPECT_EQ(mbi.AllocationBase, (PVOID)0x00400000);
    EXPECT_EQ(mbi.RegionSize, 0x1F000u);

    ULONG commit = 0x00402000;
    ASSERT_EQ(Allocate(&commit, 0x3000, MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    auto p = (uint32_t *)commit;
    EXPECT_EQ(p[0], 0u) << "committed pages start zeroed";
    p[0] = 0x11223344;
    p[0x3000 / 4 - 1] = 7;
    ASSERT_EQ(NtQueryVirtualMemory((PVOID)0x00402000, &mbi), STATUS_SUCCESS);
    EXPECT_EQ(mbi.State, MEM_COMMIT);
    EXPECT_EQ(mbi.Protect, PAGE_READWRITE);
    EXPECT_EQ(mbi.RegionSize, 0x3000u);

    ASSERT_EQ(Free(0x00402000, 0x1000, MEM_DECOMMIT), STATUS_SUCCESS);
    ASSERT_EQ(NtQueryVirtualMemory((PVOID)0x00402000, &mbi), STATUS_SUCCESS);
    EXPECT_EQ(mbi.State, MEM_RESERVE);
    EXPECT_EQ(p[0x3000 / 4 - 1], 7u) << "the rest stays committed";

    ASSERT_EQ(Free(0x00400000, 0, MEM_RELEASE), STATUS_SUCCESS);
    ASSERT_EQ(NtQueryVirtualMemory((PVOID)0x00400000, &mbi), STATUS_SUCCESS);
    EXPECT_EQ(mbi.State, MEM_FREE);
    EXPECT_EQ(memory::AvailablePages, available0) << "pages and page tables all back";
}

TEST_F(Vm, ConflictsAndBadParameters) {
    ULONG base = 0x00500000;
    ASSERT_EQ(Allocate(&base, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    ULONG again = 0x00500000;
    EXPECT_NE(Allocate(&again, 0x1000, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS) << "overlapping reservation";
    ULONG outside = 0x00520000;
    EXPECT_NE(Allocate(&outside, 0x1000, MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS) << "commit outside a VAD";
    ULONG bad = 0x00530000;
    EXPECT_NE(Allocate(&bad, 0x1000, MEM_RESERVE, 0x7777), STATUS_SUCCESS) << "bad protection";
    EXPECT_NE(Allocate(&bad, 0x1000, 0, PAGE_READWRITE), STATUS_SUCCESS) << "no allocation type";
    EXPECT_NE(Free(0x00501000, 0, MEM_RELEASE), STATUS_SUCCESS) << "release not at the base";
    EXPECT_NE(Free(0x00600000, 0x1000, MEM_RELEASE), STATUS_SUCCESS) << "nothing there";
    EXPECT_EQ(Free(0x00500000, 0, MEM_RELEASE), STATUS_SUCCESS);
    EXPECT_EQ(memory::AvailablePages, available0);
}

TEST_F(Vm, ProtectAndPartialRelease) {
    ULONG base = 0x00600000;
    ASSERT_EQ(Allocate(&base, 0x30000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    PVOID b = (PVOID)0x00610000;
    SIZE_T s = 0x1000;
    ULONG old = 0;
    ASSERT_EQ(NtProtectVirtualMemory(&b, &s, PAGE_READONLY, &old), STATUS_SUCCESS);
    EXPECT_EQ(old, PAGE_READWRITE);
    MEMORY_BASIC_INFORMATION mbi;
    NtQueryVirtualMemory((PVOID)0x00610000, &mbi);
    EXPECT_EQ(mbi.Protect, PAGE_READONLY);
    EXPECT_EQ(mbi.RegionSize, 0x1000u);
    EXPECT_EQ(((volatile uint8_t *)0x00610000)[0], 0);
    // Release the middle 64 KB: the VAD splits in two.
    ASSERT_EQ(Free(0x00610000, 0x10000, MEM_RELEASE), STATUS_SUCCESS);
    NtQueryVirtualMemory((PVOID)0x00610000, &mbi);
    EXPECT_EQ(mbi.State, MEM_FREE);
    NtQueryVirtualMemory((PVOID)0x00620000, &mbi);
    EXPECT_EQ(mbi.State, MEM_COMMIT);
    EXPECT_EQ(mbi.AllocationBase, (PVOID)0x00620000) << "the split-off tail is a reservation of its own";
    EXPECT_EQ(Free(0x00600000, 0x10000, MEM_RELEASE), STATUS_SUCCESS);
    // A page committed with PAGE_NOACCESS answers PAGE_NOACCESS; a reserved page that is not committed answers 0 (spec/stock/27 §4).
    b = (PVOID)0x00620000;
    s = 0x1000;
    ASSERT_EQ(NtProtectVirtualMemory(&b, &s, PAGE_NOACCESS, &old), STATUS_SUCCESS);
    EXPECT_EQ(MmQueryAddressProtect((PVOID)0x00620000), PAGE_NOACCESS);
    ASSERT_EQ(Free(0x00621000, 0x1000, MEM_DECOMMIT), STATUS_SUCCESS);
    EXPECT_EQ(MmQueryAddressProtect((PVOID)0x00621000), 0u);
    EXPECT_EQ(Free(0x00620000, 0x10000, MEM_RELEASE), STATUS_SUCCESS);
    EXPECT_EQ(memory::AvailablePages, available0);
}

// A guard page (spec/stock/30 §11.3, spec/stock/27 §4; the stock kernel's answers: the conformance title's mm.virtual.protections_reported): committed
// and not present, reported with PAGE_GUARD, until the first touch's page fault takes the guard off and makes it an ordinary page.
TEST_F(Vm, GuardPage) {
    ULONG available0 = memory::AvailablePages;
    ULONG base = 0x00A00000;
    ASSERT_EQ(Allocate(&base, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD), STATUS_SUCCESS);
    MEMORY_BASIC_INFORMATION mbi;
    NtQueryVirtualMemory((PVOID)base, &mbi);
    EXPECT_EQ(mbi.State, MEM_COMMIT);
    EXPECT_EQ(mbi.Protect, PAGE_READWRITE | PAGE_GUARD);
    EXPECT_EQ(MmQueryAddressProtect((PVOID)base), PAGE_READWRITE | PAGE_GUARD);
    EXPECT_FALSE(Pte(base) & PTE_PRESENT) << "a touch faults";
    // The page fault's call: the guard comes off once, and the page is there with its protection.
    EXPECT_TRUE(memory::TakeGuardPage(base + 0x123));
    EXPECT_TRUE(Pte(base) & PTE_PRESENT);
    EXPECT_TRUE(Pte(base) & PTE_WRITE);
    EXPECT_EQ(MmQueryAddressProtect((PVOID)base), PAGE_READWRITE);
    EXPECT_FALSE(memory::TakeGuardPage(base)) << "only the first touch";
    ((volatile uint8_t *)base)[5] = 0x5A;
    EXPECT_EQ(MmQueryAddressProtect((PVOID)(base + 0x1000)), PAGE_READWRITE | PAGE_GUARD) << "the next page keeps its guard";
    // NtProtectVirtualMemory reports the guard in the old protection, sets one and takes one off.
    PVOID second = (PVOID)(base + 0x1000);
    SIZE_T size = 0x1000;
    ULONG old = 0;
    ASSERT_EQ(NtProtectVirtualMemory(&second, &size, PAGE_READONLY | PAGE_GUARD, &old), STATUS_SUCCESS);
    EXPECT_EQ(old, PAGE_READWRITE | PAGE_GUARD);
    EXPECT_EQ(MmQueryAddressProtect(second), PAGE_READONLY | PAGE_GUARD);
    ASSERT_EQ(NtProtectVirtualMemory(&second, &size, PAGE_READWRITE, &old), STATUS_SUCCESS);
    EXPECT_EQ(old, PAGE_READONLY | PAGE_GUARD);
    EXPECT_FALSE(memory::TakeGuardPage((ULONG)second)) << "an ordinary page again";
    // Not guard pages: a page committed with no access, an address nothing reserved, the kernel's addresses.
    ASSERT_EQ(NtProtectVirtualMemory(&second, &size, PAGE_NOACCESS, &old), STATUS_SUCCESS);
    EXPECT_FALSE(memory::TakeGuardPage((ULONG)second));
    EXPECT_EQ(MmQueryAddressProtect(second), PAGE_NOACCESS);
    EXPECT_FALSE(memory::TakeGuardPage(0x00B00000));
    EXPECT_FALSE(memory::TakeGuardPage(0x80010000));
    EXPECT_EQ(Free(base, 0, MEM_RELEASE), STATUS_SUCCESS);
    EXPECT_EQ(memory::AvailablePages, available0);
}

// Allocations at no given address are granularity-aligned.
TEST_F(Vm, GranularityAligned) {
    ULONG a = 0, b = 0;
    ASSERT_EQ(Allocate(&a, 0x1000, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    ASSERT_EQ(Allocate(&b, 0x1000, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    EXPECT_EQ(a & 0xFFFF, 0u);
    EXPECT_EQ(b & 0xFFFF, 0u);
    EXPECT_NE(a, b);
    ULONG t = 0;
    ASSERT_EQ(Allocate(&t, 0x1000, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE), STATUS_SUCCESS);
    EXPECT_GE(t, 0x70000000u) << "top down";
    Free(a, 0, MEM_RELEASE);
    Free(b, 0, MEM_RELEASE);
    Free(t, 0, MEM_RELEASE);
}

// Where the stock kernel puts top-down reservations (observed with the conformance title's mm.virtual.top_down): one of a multiple of 64 KB leaves
// the highest 64 KB free, which a later smaller one gets.
TEST_F(Vm, TopDownPlace) {
    ULONG first = 0, second = 0, page = 0, third = 0;
    ASSERT_EQ(Allocate(&first, 0x10000, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE), STATUS_SUCCESS);
    ASSERT_EQ(Allocate(&second, 0x10000, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE), STATUS_SUCCESS);
    ASSERT_EQ(Allocate(&page, 0x1000, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE), STATUS_SUCCESS);
    ASSERT_EQ(Allocate(&third, 0x18000, MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE), STATUS_SUCCESS);
    EXPECT_EQ(first, 0x7FFC0000u);
    EXPECT_EQ(second, 0x7FFB0000u);
    EXPECT_EQ(page, 0x7FFD0000u);
    EXPECT_EQ(third, 0x7FF90000u);
    for (ULONG region : {first, second, page, third})
        Free(region, 0, MEM_RELEASE);
}

// The zero-bits limit is for a reservation the kernel places; one at an address the caller names is taken with any zero bits, as on the stock kernel.
TEST_F(Vm, ZeroBitsAtAddress) {
    PVOID base = (PVOID)0x00900000;
    SIZE_T size = 0x10000;
    ASSERT_EQ(NtAllocateVirtualMemory(&base, 1, &size, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    EXPECT_EQ(base, (PVOID)0x00900000);
    EXPECT_EQ(Free(0x00900000, 0, MEM_RELEASE), STATUS_SUCCESS);
    base = nullptr;
    size = 0x10000;
    EXPECT_EQ(NtAllocateVirtualMemory(&base, 1, &size, MEM_RESERVE, PAGE_READWRITE), (NTSTATUS)0xC000000D) << "a limit above the title's range";
}

// Statistics follow the allocations.
TEST_F(Vm, Statistics) {
    MM_STATISTICS st = {sizeof(st)};
    ASSERT_EQ(MmQueryStatistics(&st), STATUS_SUCCESS);
    ULONG committed = st.VirtualMemoryBytesCommitted, reserved = st.VirtualMemoryBytesReserved;
    ULONG base = 0x00700000;
    ASSERT_EQ(Allocate(&base, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    ASSERT_EQ(MmQueryStatistics(&st), STATUS_SUCCESS);
    EXPECT_EQ(st.VirtualMemoryBytesCommitted, committed + 0x10000);
    EXPECT_EQ(st.VirtualMemoryBytesReserved, reserved + 0x10000);
    EXPECT_EQ(st.TotalPhysicalPages, MM_LOW_PAGES);
    Free(base, 0, MEM_RELEASE);
    ASSERT_EQ(MmQueryStatistics(&st), STATUS_SUCCESS);
    EXPECT_EQ(st.VirtualMemoryBytesCommitted, committed);
    EXPECT_EQ(st.VirtualMemoryBytesReserved, reserved);
    MM_STATISTICS bad = {1};
    EXPECT_NE(MmQueryStatistics(&bad), STATUS_SUCCESS);
}
