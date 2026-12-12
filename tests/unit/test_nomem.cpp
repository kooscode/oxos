// Out of memory: every allocating entry point fails cleanly (a status or nullptr, nothing leaked, nothing half built), and works again once memory is back.
#include "kernel_test.h"
#include <objects/objects.h>

#include <vector>

using namespace xk; // the kernel's subsystems as storage::, memory::, ...

namespace {
constexpr NTSTATUS NO_RESOURCES = (NTSTATUS)0xC000009A, NO_MEMORY = (NTSTATUS)0xC0000017;

// Takes every free physical page (leaving `leave`), then with `drainPool` every small pool block that could still be handed out (the free lists and the current
// page: no new pool page can be had any more); gives everything back when it goes out of scope. Pages first, so that the pool cannot start a new page; pool
// pages that become entirely free go back to the memory manager when the blocks are freed.
struct Exhaust {
    std::vector<ULONG> pages;
    std::vector<void *> blocks;
    explicit Exhaust(ULONG leave = 0, bool drainPool = true) {
        while (memory::AvailablePages > leave)
            pages.push_back(memory::AllocatePage(MmSystemMemoryUsage, nullptr, false));
        if (drainPool) {
            for (ULONG units = 127; units >= 1; units--) {
                while (void *p = ExAllocatePool(units * 32 - 8))
                    blocks.push_back(p);
            }
        }
    }
    ~Exhaust() {
        for (ULONG p : pages)
            memory::FreePage(p);
        for (void *b : blocks)
            ExFreePool(b);
    }
};
} // namespace

TEST(NoMemory, PagesAndPool) {
    ULONG before = memory::AvailablePages;
    {
        Exhaust all;
        EXPECT_EQ(memory::AllocatePage(MmSystemMemoryUsage, nullptr), 0u);
        EXPECT_EQ(MmAllocateSystemMemory(4096, PAGE_READWRITE), nullptr);
        EXPECT_EQ(MmCreateKernelStack(0x3000, FALSE), nullptr);
        EXPECT_EQ(MmAllocateContiguousMemory(4096), nullptr);
        EXPECT_EQ(ExAllocatePool(5000), nullptr);
        EXPECT_EQ(ExAllocatePool(24), nullptr);
        EXPECT_EQ(MmMapIoSpace(0x200000, 0x1000, PAGE_READWRITE) != nullptr, true) << "I/O mappings need no pages while the system PTE range has room";
    }
    EXPECT_EQ(memory::AvailablePages, before);
    EXPECT_EQ(CheckPfnDatabase(), "");
}

// Mapped pages are undone when a page table takes the last page.
TEST(NoMemory, MapUndo) {
    // Exactly N free pages and a request for N mapped pages whose PTEs need a new page table: the table takes one page, the last data page cannot be had, and
    // everything taken so far is given back.
    std::vector<void *> fill;
    // Fill the committed system PTE range so that the next reservation commits a new page table.
    for (;;) {
        void *p = memory::ReserveSystemPtes(1);
        if ((ULONG)p >= 0xD0000000 + (ULONG)0x400000 * 2) { // two page tables' worth used: reached fresh ground
            memory::ReleaseSystemPtes(p, 1);
            break;
        }
        fill.push_back(p);
    }
    ULONG pages = 8;
    ULONG before;
    {
        Exhaust most(pages, false);
        before = memory::AvailablePages;
        void *p = MmAllocateSystemMemory(pages * 4096 + 0x400000, PAGE_READWRITE); // beyond the committed range
        EXPECT_EQ(p, nullptr);
        EXPECT_LE(memory::AvailablePages, before);
    }
    for (void *p : fill)
        memory::ReleaseSystemPtes(p, 1);
    EXPECT_EQ(CheckPfnDatabase(), "");
}

namespace xk::diagnostics {
extern void (*HostBootMarkHook)(const char *label); // host/stubs.cpp: called with each start-up mark's label
}

namespace {
// Plays another thread that takes memory between a commit's page count and its first page: at the mark the commit leaves before its first page table, after
// the count was found to fit, it takes free pages until `leave` are left. Gives them back, and ends the play, when it goes out of scope.
struct TakePagesAfterTheCount {
    static inline TakePagesAfterTheCount *Now; // the one at work (the hook has no argument for it)
    std::vector<ULONG> pages; // what it took, by page frame number
    ULONG leave; // free pages to leave to the commit
    explicit TakePagesAfterTheCount(ULONG leave) : leave(leave) {
        Now = this;
        diagnostics::HostBootMarkHook = AtMark;
    }
    ~TakePagesAfterTheCount() {
        diagnostics::HostBootMarkHook = nullptr;
        for (ULONG p : pages)
            memory::FreePage(p);
    }
    static void AtMark(const char *label) {
        if (strcmp(label, "mark: mm: commit, page table") != 0 || !Now->pages.empty())
            return;
        while (memory::AvailablePages > Now->leave)
            Now->pages.push_back(memory::AllocatePage(MmSystemMemoryUsage, nullptr, false));
    }
};

ULONG BytesReserved() {
    MM_STATISTICS statistics = {sizeof(MM_STATISTICS)};
    EXPECT_EQ(MmQueryStatistics(&statistics), STATUS_SUCCESS);
    return statistics.VirtualMemoryBytesReserved;
}

ULONG PageState(ULONG address) {
    MEMORY_BASIC_INFORMATION info = {};
    EXPECT_EQ(NtQueryVirtualMemory((PVOID)address, &info), STATUS_SUCCESS);
    return info.State;
}
} // namespace

// A reserve-and-commit that runs out part way leaves nothing.
TEST(NoMemory, ReserveAndCommit) {
    // The count says the 16 pages can be had; then another thread takes all but 5, so the commit gets its page table and 4 pages and fails at the fifth.
    // Nothing of it may stay: no reservation, and no page mapped where there is none (a later reservation there would take such pages over, not zeroed).
    PVOID base = (PVOID)0x01400000;
    SIZE_T size = 16 * 4096;
    ULONG before = memory::AvailablePages;
    {
        TakePagesAfterTheCount other(5);
        EXPECT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), NO_MEMORY);
        EXPECT_FALSE(other.pages.empty()) << "the other thread came in after the count";
    }
    EXPECT_EQ(memory::AvailablePages, before) << "the pages the failed commit took are back";
    EXPECT_FALSE(*memory::PdeAddress(0x01400000) & PTE_PRESENT) << "and its page table";
    EXPECT_EQ(PageState(0x01400000), (ULONG)MEM_FREE);
    EXPECT_EQ(CheckPfnDatabase(), "");
}

// A commit that runs out part way keeps what was committed before, and nothing else.
TEST(NoMemory, CommitPartWay) {
    // A reservation of 16 pages with pages 2 and 3 committed and written. A commit of all 16 runs out after 4 new pages: it gives those back, and pages 2 and
    // 3 stay as they were.
    PVOID base = (PVOID)0x01800000;
    SIZE_T size = 16 * 4096;
    ASSERT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    PVOID two = (PVOID)0x01802000;
    SIZE_T twoPages = 2 * 4096;
    ASSERT_EQ(NtAllocateVirtualMemory(&two, 0, &twoPages, MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    ULONG pte2 = *memory::PteAddress(0x01802000), pte3 = *memory::PteAddress(0x01803000);
    ULONG before = memory::AvailablePages;
    {
        TakePagesAfterTheCount other(4);
        EXPECT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_COMMIT, PAGE_READWRITE), NO_MEMORY);
        EXPECT_FALSE(other.pages.empty());
    }
    EXPECT_EQ(memory::AvailablePages, before) << "the pages the failed commit took are back";
    for (ULONG page = 0; page < 16; page++) {
        ULONG address = 0x01800000 + page * 4096;
        EXPECT_EQ(PageState(address), page == 2 || page == 3 ? (ULONG)MEM_COMMIT : (ULONG)MEM_RESERVE) << "page " << page;
    }
    EXPECT_EQ(*memory::PteAddress(0x01802000), pte2) << "the same page, with no mark left on it";
    EXPECT_EQ(*memory::PteAddress(0x01803000), pte3);
    SIZE_T all = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&base, &all, MEM_RELEASE), STATUS_SUCCESS);
    EXPECT_EQ(CheckPfnDatabase(), "");
}

// A commit leaves no mark on its pages.
TEST(NoMemory, CommitLeavesNoMark) {
    // The mark a commit puts on the pages it adds is gone when it returns: the entries hold the page and its protection only.
    PVOID base = (PVOID)0x01C00000;
    SIZE_T size = 4 * 4096;
    ASSERT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    for (ULONG page = 0; page < 4; page++)
        EXPECT_EQ(*memory::PteAddress(0x01C00000 + page * 4096) & 0xF00, 0u) << "page " << page;
    SIZE_T all = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&base, &all, MEM_RELEASE), STATUS_SUCCESS);
}

// A release of the middle that cannot split the reservation keeps it whole.
TEST(NoMemory, ReleaseMiddleNoSplit) {
    // Releasing pages 4 to 7 of a 16-page reservation leaves two reservations, and the second needs a pool block. With none to be had (and no committed page
    // in the range whose release could give the pool one) the call fails: the reservation is still whole, and still counted whole.
    PVOID base = (PVOID)0x02000000;
    SIZE_T size = 16 * 4096;
    ASSERT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    ULONG reserved = BytesReserved();
    {
        Exhaust all;
        PVOID middle = (PVOID)0x02004000;
        SIZE_T four = 4 * 4096;
        EXPECT_EQ(NtFreeVirtualMemory(&middle, &four, MEM_RELEASE), NO_RESOURCES);
    }
    EXPECT_EQ(BytesReserved(), reserved);
    for (ULONG page = 0; page < 16; page++)
        EXPECT_EQ(PageState(0x02000000 + page * 4096), (ULONG)MEM_RESERVE) << "page " << page;
    SIZE_T all = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&base, &all, MEM_RELEASE), STATUS_SUCCESS);
    EXPECT_EQ(BytesReserved(), reserved - 16 * 4096);
}

// A release of a committed middle works with no memory left.
TEST(NoMemory, ReleaseCommittedMiddle) {
    // The same release with the four pages committed: giving them back comes first, so the pool finds a page for the second reservation's block and the
    // release works with no other memory left.
    PVOID base = (PVOID)0x02400000;
    SIZE_T size = 16 * 4096;
    ASSERT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE), STATUS_SUCCESS);
    ULONG reserved = BytesReserved();
    {
        Exhaust all;
        PVOID middle = (PVOID)0x02404000;
        SIZE_T four = 4 * 4096;
        EXPECT_EQ(NtFreeVirtualMemory(&middle, &four, MEM_RELEASE), STATUS_SUCCESS);
    }
    EXPECT_EQ(BytesReserved(), reserved - 4 * 4096);
    EXPECT_EQ(PageState(0x02403000), (ULONG)MEM_COMMIT);
    EXPECT_EQ(PageState(0x02404000), (ULONG)MEM_FREE);
    EXPECT_EQ(PageState(0x02408000), (ULONG)MEM_COMMIT);
    SIZE_T all = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&base, &all, MEM_RELEASE), STATUS_SUCCESS);
    PVOID tail = (PVOID)0x02408000;
    all = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&tail, &all, MEM_RELEASE), STATUS_SUCCESS);
    EXPECT_EQ(CheckPfnDatabase(), "");
}

TEST(NoMemory, ObjectsHandlesAndThreads) {
    ULONG handles = ObpObjectHandleTable.HandleCount, blocks = memory::PoolBlocks;
    {
        Exhaust all;
        HANDLE h = (HANDLE)1;
        EXPECT_EQ(NtCreateEvent(&h, nullptr, NotificationEvent, FALSE), NO_RESOURCES);
        EXPECT_EQ(h, nullptr);
        EXPECT_EQ(NtCreateTimer(&h, nullptr, NotificationTimer), NO_RESOURCES);
        EXPECT_EQ(PsCreateSystemThread(&h, nullptr, nullptr, nullptr, FALSE), NO_RESOURCES);
        KFLOATING_SAVE_ save = {};
        EXPECT_EQ(KeSaveFloatingPointState(&save), NO_RESOURCES);
        PVOID base = (PVOID)0x00C00000;
        SIZE_T size = 0x10000;
        EXPECT_NE(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS) << "no pool for the VAD";
    }
    EXPECT_EQ(ObpObjectHandleTable.HandleCount, handles);
    EXPECT_EQ(memory::PoolBlocks, blocks) << "nothing leaked from the failed creations";
    HANDLE h;
    EXPECT_EQ(NtCreateEvent(&h, nullptr, NotificationEvent, FALSE), STATUS_SUCCESS) << "works again";
    NtClose(h);
}

TEST(NoMemory, HandleTableCannotGrow) {
    HANDLE ev;
    ASSERT_EQ(NtCreateEvent(&ev, nullptr, NotificationEvent, FALSE), STATUS_SUCCESS);
    // Use up the free handle slots, then take the memory a new sub-table would need.
    std::vector<HANDLE> dups;
    while (ObpObjectHandleTable.FirstFreeTableEntry != -1) {
        HANDLE d;
        ASSERT_EQ(NtDuplicateObject(ev, &d, 0), STATUS_SUCCESS);
        dups.push_back(d);
    }
    {
        Exhaust all;
        HANDLE d = (HANDLE)1;
        EXPECT_NE(NtDuplicateObject(ev, &d, 0), STATUS_SUCCESS);
        EXPECT_EQ(d, nullptr);
    }
    for (HANDLE d : dups)
        NtClose(d);
    NtClose(ev);
}

TEST(NoMemory, StringsAndNames) {
    ANSI_STRING a;
    RtlInitAnsiString(&a, "a name long enough to need its own buffer");
    UNICODE_STRING u;
    {
        Exhaust all;
        EXPECT_NE(RtlAnsiStringToUnicodeString(&u, &a, TRUE), STATUS_SUCCESS);
        OBJECT_STRING name;
        RtlInitAnsiString(&name, "\\NoMemoryEvent");
        OBJECT_ATTRIBUTES at = {nullptr, &name, OBJ_CASE_INSENSITIVE};
        HANDLE h = (HANDLE)1;
        EXPECT_EQ(NtCreateEvent(&h, &at, NotificationEvent, FALSE), NO_RESOURCES);
    }
    OBJECT_STRING name;
    RtlInitAnsiString(&name, "\\NoMemoryEvent");
    PVOID o;
    EXPECT_NE(ObReferenceObjectByName(&name, OBJ_CASE_INSENSITIVE, nullptr, nullptr, &o), STATUS_SUCCESS) << "a failed creation leaves no name behind";
}
