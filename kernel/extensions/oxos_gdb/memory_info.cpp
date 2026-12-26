// The console's memory outside the title (memory_info.h, spec/oxos_internal/52 §4.15).
#include "memory_info.h"
#include "cpu_sampler.h"
#include "debug_text.h"
#include "ring_access.h"
#include "thread_switches.h"

// The kernel's memory bookkeeping (kernel export 102, the stock layout: tests/memory_test_title): the fourth pointer is the kernel's count of pages in use by
// kind (kernel/src/memory/memory.h MMPFN_USAGE: 0 unknown, 1 stack, 2 title page table, 3 system page table, 4 pool, 5 virtual memory, 6 system memory,
// 7 image, 8 file cache, 9 contiguous, 10 debugger).
struct KERNEL_MEMORY_GLOBALS {
    PVOID RetailPfnRegion, SystemPteRange, AvailablePages;
    PULONG AllocatedPagesByUsage;
    PVOID AddressSpaceLock, VadRoot, VadHint, VadFreeHint;
};
extern "C" __declspec(dllimport) KERNEL_MEMORY_GLOBALS MmGlobalData;

namespace memory_info {

using ring_access::DisableInterrupts;
using ring_access::RestoreInterrupts;

namespace {

constexpr ULONG PAGE = 4096;
constexpr char QUERY[] = "OXOS-MEMORY?";
constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;

enum USAGE { UsageUnknown, UsageStack, UsageTitlePageTable, UsageSystemPageTable, UsagePool, UsageVirtualMemory, UsageSystemMemory, UsageImage, UsageFileCache,
             UsageContiguous, UsageDebugger, UsageCount };

uint32_t AnswerMemory(uint8_t *Out, uint32_t Size) {
    MM_STATISTICS stats = {};
    stats.Length = sizeof(stats);
    ULONG total = 0, free = 0;
    if (NT_SUCCESS(MmQueryStatistics(&stats))) {
        total = stats.TotalPhysicalPages;
        free = stats.AvailablePages;
    }
    ULONG flags = DisableInterrupts();
    ULONG usage[UsageCount];
    const volatile ULONG *usagePointer = MmGlobalData.AllocatedPagesByUsage;
    for (ULONG i = 0; i < UsageCount; i++)
        usage[i] = usagePointer ? usagePointer[i] : 0;
    RestoreInterrupts(flags);
    // Loaded extensions: each image in the code window and its one state page.
    ULONG extensionImages = 0, extensions = 0;
    for (ULONG i = 0; i < oxos_extension_count(); i++) {
        OXOS_EXTENSION_INFO info = {};
        info.Size = sizeof(info);
        if (oxos_extension_info(i, &info) && (info.State & OXOS_EXTENSION_LOADED)) {
            ULONG pages = (info.ImageSize + PAGE - 1) / PAGE;
            extensionImages += pages;
            extensions += pages + 1;
        }
    }
    ULONG rings = debug_text::RingPages() + cpu_sampler::RingPages() + thread_switches::RingPages();
    // Kernel-resident pages: stacks, system page tables, pool, file cache, debugger, unknown, and the system memory that is neither extension images nor
    // the extension rings above. Contiguous pages (the title's GPU memory, the saved display and the kernel's own few) are counted by the title's GPU
    // statistics: reported apart (contiguous=, saved_display=).
    ULONG system = usage[UsageSystemMemory];
    ULONG systemRest = system > extensionImages + rings ? system - extensionImages - rings : 0;
    ULONG kernel = usage[UsageStack] + usage[UsageSystemPageTable] + usage[UsagePool] + usage[UsageFileCache] + usage[UsageUnknown] + usage[UsageDebugger] +
                   systemRest;
    ULONG used = 0;
    for (ULONG i = 0; i < UsageCount; i++)
        used += usage[i];
    ULONG unlisted = total > free + used ? total - free - used : 0; // e.g. free upper 64 MB a 64 MB-limited title cannot get (128 MB console)
    PVOID saved = AvGetSavedDataAddress();
    ULONG savedDisplay = saved ? MmQueryAllocationSize(saved) / PAGE : 0;
    int n = snprintf((char *)Out, Size,
                     "OXOS-MEMORY total=%lu free=%lu kernel=%lu extensions=%lu extension_rings=%lu cache=%lu pool=%lu stacks=%lu image=%lu virtual=%lu "
                     "contiguous=%lu system=%lu title_pagetables=%lu unlisted=%lu saved_display=%lu",
                     total, free, kernel, extensions, rings, usage[UsageFileCache], usage[UsagePool], usage[UsageStack], usage[UsageImage],
                     usage[UsageVirtualMemory], usage[UsageContiguous], system, usage[UsageTitlePageTable], unlisted, savedDisplay);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

} // namespace

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (Length != QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0)
        return 0;
    return AnswerMemory(Out, Size);
}

} // namespace memory_info
