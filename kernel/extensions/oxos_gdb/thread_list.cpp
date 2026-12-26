// Thread list over the discovery port (thread_list.h, spec/oxos_internal/52 §4.12). The SDK keeps KTHREAD opaque; the fields come from the stock layout
// in kernel/src/core/core.h, which titles' libraries depend on: KernelTime 0x18, StackBase 0x1C, StackLimit 0x20, ContextSwitches 0x4C, WaitReason 0x57;
// an ETHREAD's StartAddress lies at 0x130 (past KTHREAD's 0x110). The idle thread, first in ListThreads, is a bare KTHREAD and gets no start= token.
#include "thread_list.h"
#include "ring_access.h"

namespace thread_list {

namespace {

constexpr ULONG MAX_THREADS = 64;
constexpr ULONG KTHREAD_KERNEL_TIME = 0x18, KTHREAD_STACK_BASE = 0x1C, KTHREAD_STACK_LIMIT = 0x20, KTHREAD_CONTEXT_SWITCHES = 0x4C,
                KTHREAD_WAIT_REASON = 0x57, ETHREAD_START_ADDRESS = 0x130;
constexpr ULONG HEADER_RESERVE = 112; // longest header: six 10-digit numbers and a 16-digit TSC fit
constexpr UCHAR THREAD_WAITING = 5;   // KTHREAD_STATE Waiting (kernel/src/core/core.h)
constexpr char QUERY[] = "OXOS-THREADS?";
constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;

const OXOS_DEBUG_PORT *Port; // the kernel's debug port

// Total context switches since boot: KPCR.PrcbData (0x28) is KPRCB, its KeContextSwitches at +0x20 (kernel/src/core/core.h; FS holds the KPCR).
ULONG TotalContextSwitches() {
    ULONG switches;
    __asm__ volatile("movl %%fs:0x48, %0" : "=r"(switches));
    return switches;
}

} // namespace

void Start(const OXOS_DEBUG_PORT &KernelPort) {
    Port = &KernelPort;
}

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (Length < QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0 || (Length > QUERY_LENGTH && Query[QUERY_LENGTH] != ' '))
        return 0;
    ULONG from = 0;
    if (Length > QUERY_LENGTH && !ring_access::ParsePosition(Query + QUERY_LENGTH, Length - QUERY_LENGTH, from)) {
        const char error[] = "OXOS-THREADS error usage: OXOS-THREADS? [FROM]";
        int n = snprintf((char *)Out, Size, "%s", error);
        return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
    }
    if (!Port)
        return 0;
    PVOID threads[MAX_THREADS];
    ULONG total = Port->ListThreads(threads, MAX_THREADS);
    ULONG tscLow, tscHigh;
    __asm__ volatile("rdtsc" : "=a"(tscLow), "=d"(tscHigh));
    ULONG switches = TotalContextSwitches();
    // The header goes in after the lines are counted: the lines start at HEADER_RESERVE and are moved down behind the real header.
    if (Size <= HEADER_RESERVE)
        return 0;
    ULONG used = 0, count = 0;
    for (ULONG index = from; index < total; index++) {
        PVOID thread = threads[index];
        ULONG state = 0;
        LONG priority = 0;
        bool described = Port->DescribeThread(thread, &state, &priority) != 0;
        auto base = (const volatile UCHAR *)thread;
        ULONG kernelTime = *(const volatile ULONG *)(base + KTHREAD_KERNEL_TIME);
        ULONG stackBase = *(const volatile ULONG *)(base + KTHREAD_STACK_BASE);
        ULONG stackLimit = *(const volatile ULONG *)(base + KTHREAD_STACK_LIMIT);
        ULONG contextSwitches = *(const volatile ULONG *)(base + KTHREAD_CONTEXT_SWITCHES);
        UCHAR waitReason = *(const volatile UCHAR *)(base + KTHREAD_WAIT_REASON);
        char line[160];
        int n = snprintf(line, sizeof(line), "t=%08lx", (ULONG)thread);
        if (described && n > 0)
            n += snprintf(line + n, sizeof(line) - n, " state=%lu pri=%ld", state, (long)priority);
        if (n > 0)
            n += snprintf(line + n, sizeof(line) - n, " sw=%lu ktime=%lu wait=%lu", contextSwitches, kernelTime, state == THREAD_WAITING ? waitReason : 0);
        if (n > 0 && index != 0) { // index 0 is the idle thread: a bare KTHREAD, no ETHREAD start address
            ULONG startAddress = (ULONG)thread + ETHREAD_START_ADDRESS;
            if (Port->IsAddressValid((PVOID)startAddress))
                n += snprintf(line + n, sizeof(line) - n, " start=%08lx", *(const volatile ULONG *)startAddress);
        }
        if (n > 0)
            n += snprintf(line + n, sizeof(line) - n, " stack=%08lx-%08lx\n", stackBase, stackLimit);
        if (n <= 0 || (uint32_t)n >= sizeof(line) || HEADER_RESERVE + used + (uint32_t)n > Size)
            break;
        memcpy(Out + HEADER_RESERVE + used, line, (uint32_t)n);
        used += (uint32_t)n;
        count++;
    }
    char header[HEADER_RESERVE];
    int headerLength = snprintf(header, sizeof(header), "OXOS-THREADS from=%lu next=%lu count=%lu tsc=%08lx%08lx switches=%lu\n", from, from + count,
                                count, tscHigh, tscLow, switches);
    if (headerLength <= 0 || (uint32_t)headerLength > HEADER_RESERVE)
        return 0;
    memmove(Out + headerLength, Out + HEADER_RESERVE, used);
    memcpy(Out, header, (uint32_t)headerLength);
    return (uint32_t)headerLength + used;
}

} // namespace thread_list
