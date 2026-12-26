// Thread-switch records (thread_switches.h, spec/oxos_internal/52 §4.13).
#include "thread_switches.h"
#include "performance_counters.h"
#include "ring_access.h"

namespace thread_switches {

using ring_access::CopyArguments;
using ring_access::DisableInterrupts;
using ring_access::ParsePosition;
using ring_access::RestoreInterrupts;
using ring_access::TakeWord;

namespace {

constexpr ULONG RING_BYTES = 64 * 1024;       // 16 pages taken from title memory while recording is enabled
constexpr ULONG RECORD_BASE = 20;             // the fixed record: spec/oxos_internal/52 §4.13
constexpr ULONG RECORD_COUNTERS = 8;          // Counter0 and Counter1's low words with `pmc`
constexpr ULONG RETRY_MS = 1000;              // retry interval after a failed ring allocation
constexpr ULONG KEEP_AFTER_STOP_MS = 5000;    // after `stop`, how long the ring is kept for the host to drain it
constexpr ULONG KTHREAD_STATE = 0x2C, KTHREAD_PRIORITY = 0x32, KTHREAD_WAIT_REASON = 0x57; // kernel/src/core/core.h (the stock KTHREAD layout)
constexpr UCHAR THREAD_WAITING = 5;           // KTHREAD_STATE Waiting (kernel/src/core/core.h)
constexpr char SWITCHES_QUERY[] = "OXOS-SWITCHES?"; // readout query, then a space and the first sequence number wanted
constexpr char COMMAND_QUERY[] = "OXOS-SWITCH";     // control query, then a space and the command (none: info)
constexpr ULONG SWITCHES_QUERY_LENGTH = sizeof(SWITCHES_QUERY) - 1, COMMAND_QUERY_LENGTH = sizeof(COMMAND_QUERY) - 1;
constexpr char USAGE[] = "OXOS-SWITCH error usage: OXOS-SWITCH start [pmc], stop, info";

// One switch as stored in the ring (little-endian): the time-stamp counter, the threads, the old thread's state, wait reason and priority, and the new
// thread's priority. With `pmc`, two ULONGs (the counters' low words) follow.
struct SWITCH_RECORD {
    ULONG TimeLow, TimeHigh;     // TSC (rdtsc)
    ULONG OldThread, NewThread;  // KTHREAD addresses
    UCHAR OldState;              // 1 ready, 4 ended, 5 waiting
    UCHAR WaitReason;            // the old thread's wait reason when waiting, else 0
    signed char OldPriority;
    signed char NewPriority;
};
static_assert(sizeof(SWITCH_RECORD) == RECORD_BASE, "switch record layout: spec/oxos_internal/52 §4.13");

SETTINGS *Settings;              // in the state page, from Start; null before
const OXOS_DEBUG_PORT *Port;     // the kernel's debug port
bool Supported;                  // the port's size covers SetThreadSwitchHook
bool HookInstalled;              // our hook is in the kernel (between start and stop)
PUCHAR Ring;                     // RING_BYTES: record N at Ring + N % Capacity * FixedSize; null while not allocated
ULONG FixedSize;                 // record size: 20, or 28 with `pmc`
ULONG Capacity;                  // ring capacity in records
ULONG First;                     // sequence number of the oldest record in the ring
ULONG Taken;                     // since `start`: records kept
ULONG AverageCycles;             // overhead per record in CPU cycles, moving average over ~16 records
bool OutOfMemory;                // ring allocation failed: retried every RETRY_MS
ULONG TriedAt;                   // KeTickCount of the last allocation attempt
ULONG StoppedAt;                 // KeTickCount of `stop`
bool AllRead;                    // stopped and the host has read the last record: the ring can be freed

void RecordSwitch(PVOID OldThread, PVOID NewThread);

// Record sizes from the settings: the fixed part and the ring capacity.
void SetSizes() {
    FixedSize = RECORD_BASE + (Settings->WithCounters ? RECORD_COUNTERS : 0);
    Capacity = RING_BYTES / FixedSize;
}

void InstallHook() {
    if (Supported && !HookInstalled && Port->SetThreadSwitchHook) {
        Port->SetThreadSwitchHook(RecordSwitch);
        HookInstalled = true;
    }
}

void ClearHook() {
    if (Supported && HookInstalled && Port->SetThreadSwitchHook) {
        Port->SetThreadSwitchHook(nullptr);
        HookInstalled = false;
    }
}

// Allocates the ring (passive level), and installs the hook; sets OutOfMemory on failure.
void TakeRing() {
    TriedAt = KeTickCount;
    auto ring = (PUCHAR)MmAllocateSystemMemory(RING_BYTES, PAGE_READWRITE);
    if (!ring) {
        OutOfMemory = true;
        return;
    }
    OutOfMemory = false;
    ULONG flags = DisableInterrupts();
    Ring = ring;
    First = Settings->Next;
    RestoreInterrupts(flags);
    InstallHook();
}

// Frees the ring (passive level).
void GiveRingBack() {
    ULONG flags = DisableInterrupts();
    PUCHAR ring = Ring;
    Ring = nullptr;
    RestoreInterrupts(flags);
    if (ring)
        MmFreeSystemMemory(ring, RING_BYTES);
}

// The kernel's thread-switch hook: called just before every context switch, with the old thread's state already set. Reads the fields from the stock
// KTHREAD layout (the SDK keeps the type opaque) and stores one record with interrupts off (the clock interrupt and the reading DPC touch the ring too).
void RecordSwitch(PVOID OldThread, PVOID NewThread) {
    if (!Settings || !Settings->Enabled || !Ring)
        return;
    auto oldBase = (const volatile UCHAR *)OldThread;
    UCHAR oldState = oldBase[KTHREAD_STATE];
    UCHAR waitReason = oldState == THREAD_WAITING ? oldBase[KTHREAD_WAIT_REASON] : 0;
    signed char oldPriority = (signed char)oldBase[KTHREAD_PRIORITY];
    signed char newPriority = (signed char)((const volatile UCHAR *)NewThread)[KTHREAD_PRIORITY];
    ULONG flags = DisableInterrupts();
    ULONG number = Settings->Next;
    PUCHAR record = Ring + number % Capacity * FixedSize;
    ULONG low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    auto head = reinterpret_cast<SWITCH_RECORD *>(record);
    head->TimeLow = low;
    head->TimeHigh = high;
    head->OldThread = (ULONG)OldThread;
    head->NewThread = (ULONG)NewThread;
    head->OldState = oldState;
    head->WaitReason = waitReason;
    head->OldPriority = oldPriority;
    head->NewPriority = newPriority;
    if (Settings->WithCounters) {
        ULONG counter0, counter1;
        performance_counters::ReadLow(counter0, counter1);
        reinterpret_cast<ULONG *>(record + RECORD_BASE)[0] = counter0;
        reinterpret_cast<ULONG *>(record + RECORD_BASE)[1] = counter1;
    }
    Settings->Next = number + 1;
    if (number + 1 - First > Capacity)
        First = number + 1 - Capacity;
    Taken++;
    ULONG now;
    __asm__ volatile("rdtsc" : "=a"(now) : : "edx");
    AverageCycles = AverageCycles - AverageCycles / 16 + (now - low) / 16;
    RestoreInterrupts(flags);
}

// Status line: state (on; starting: ring or hook not in place yet; no_memory; off; unsupported: the kernel has no hook), record size, ring occupancy,
// next sequence number, records taken since `start`, overhead per record in cycles; ` pmc=on` when records carry the counters.
void Describe(char *Out, uint32_t Size) {
    ULONG flags = DisableInterrupts();
    ULONG next = Settings->Next, used = Ring ? next - First : 0, capacity = Ring ? Capacity : 0;
    const char *state = !Supported                                              ? "unsupported"
                        : !Settings->Enabled                                   ? "off"
                        : OutOfMemory                                          ? "no_memory"
                        : Ring && HookInstalled                                ? "on"
                                                                               : "starting";
    int n = snprintf(Out, Size, "OXOS-SWITCH %s size=%lu ring=%lu/%lu next=%lu taken=%lu cycles=%lu", state, FixedSize, used, capacity, next, Taken,
                     AverageCycles);
    if (Settings->WithCounters && n > 0 && (uint32_t)n < Size)
        snprintf(Out + n, Size - (uint32_t)n, " pmc=on");
    RestoreInterrupts(flags);
}

uint32_t Error(char *Out, uint32_t Size, const char *Text) {
    int n = snprintf(Out, Size, "%s", Text);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

// Reply to "OXOS-SWITCHES? N" (Text: " N"; empty: position only) into Out (Size bytes): the header, then records F to X - 1, as many as fit.
uint32_t AnswerSwitches(const uint8_t *Text, uint32_t Length, uint8_t *Out, uint32_t Size) {
    ULONG flags = DisableInterrupts();
    ULONG next = Settings->Next, first = Ring ? First : next, from;
    if (!ParsePosition(Text, Length, from))
        from = next;
    // Before the oldest record: start there and report the gap as dropped. Past the newest (the console rebooted since the last read): start at the oldest.
    ULONG dropped = 0;
    if (from - first > next - first) {
        if ((LONG)(from - first) < 0)
            dropped = first - from;
        from = first;
    }
    char header[112];
    auto writeHeader = [&](ULONG headerFirst, ULONG headerNext) -> int {
        return snprintf(header, sizeof(header), "OXOS-SWITCHES from=%lu next=%lu dropped=%lu size=%lu\n", headerFirst, headerNext, dropped, FixedSize);
    };
    int headerLength = writeHeader(from, next);
    if (headerLength <= 0 || (uint32_t)headerLength >= Size) {
        RestoreInterrupts(flags);
        return 0;
    }
    ULONG room = Size - (uint32_t)headerLength, count = 0;
    if (Ring) {
        count = next - from;
        if (count > room / FixedSize)
            count = room / FixedSize;
    }
    // Rewrite the header with next= at the end of this reply's records (never longer than the first version).
    headerLength = writeHeader(from, from + count);
    memcpy(Out, header, (uint32_t)headerLength);
    for (ULONG i = 0; i < count; i++)
        memcpy(Out + headerLength + i * FixedSize, Ring + (from + i) % Capacity * FixedSize, FixedSize);
    if (!Settings->Enabled && from + count == next)
        AllRead = true;
    RestoreInterrupts(flags);
    return (uint32_t)headerLength + count * FixedSize;
}

} // namespace

void Start(SETTINGS &SavedSettings, const OXOS_DEBUG_PORT &KernelPort) {
    Settings = &SavedSettings;
    Port = &KernelPort;
    Supported = Port->Size >= sizeof(OXOS_DEBUG_PORT);
    SetSizes();
    if (Supported && Settings->Enabled)
        TakeRing();
}

void RunLoop() {
    if (!Supported)
        return;
    ULONG now = KeTickCount;
    if (Settings->Enabled) {
        if (!Ring) {
            if (!OutOfMemory || now - TriedAt >= RETRY_MS)
                TakeRing();
        } else if (!HookInstalled) {
            InstallHook();
        }
    } else {
        if (HookInstalled)
            ClearHook();
        if (Ring && (AllRead || now - StoppedAt >= KEEP_AFTER_STOP_MS))
            GiveRingBack();
    }
}

void Command(const char *Arguments, char *Out, uint32_t Size) {
    char word[16], junk[4];
    const char *at = Arguments;
    bool hasWord = TakeWord(at, word, sizeof(word));
    bool start = hasWord && !strcasecmp(word, "start");
    if (hasWord && !start && strcasecmp(word, "stop") != 0 && strcasecmp(word, "info") != 0) {
        Error(Out, Size, USAGE);
        return;
    }
    if (!Supported) { // no hook in this kernel: any command reports it
        Describe(Out, Size);
        return;
    }
    if (start) {
        bool withCounters = false, usage = false;
        if (TakeWord(at, word, sizeof(word))) {
            if (!strcasecmp(word, "pmc"))
                withCounters = true;
            else
                usage = true;
            if (TakeWord(at, junk, sizeof(junk)))
                usage = true;
        }
        if (usage) {
            Error(Out, Size, USAGE);
            return;
        }
        if (withCounters && !performance_counters::IsOn()) {
            Error(Out, Size, "OXOS-SWITCH error pmc is off");
            return;
        }
        ULONG flags = DisableInterrupts();
        Settings->Enabled = TRUE;
        Settings->WithCounters = withCounters ? TRUE : FALSE;
        SetSizes();
        First = Settings->Next;
        Taken = AverageCycles = 0;
        AllRead = false;
        OutOfMemory = false;
        TriedAt = 0;
        StoppedAt = 0;
        RestoreInterrupts(flags);
    } else if (hasWord && !strcasecmp(word, "stop")) {
        if (TakeWord(at, junk, sizeof(junk))) {
            Error(Out, Size, USAGE);
            return;
        }
        ULONG flags = DisableInterrupts();
        Settings->Enabled = FALSE;
        StoppedAt = KeTickCount;
        RestoreInterrupts(flags);
        ClearHook();
    } else {
        if (TakeWord(at, junk, sizeof(junk))) {
            Error(Out, Size, USAGE);
            return;
        }
    }
    Describe(Out, Size);
}

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (!Settings)
        return 0;
    if (Length >= SWITCHES_QUERY_LENGTH && !memcmp(Query, SWITCHES_QUERY, SWITCHES_QUERY_LENGTH))
        return AnswerSwitches(Query + SWITCHES_QUERY_LENGTH, Length - SWITCHES_QUERY_LENGTH, Out, Size);
    if (Length < COMMAND_QUERY_LENGTH || memcmp(Query, COMMAND_QUERY, COMMAND_QUERY_LENGTH) != 0 ||
        (Length > COMMAND_QUERY_LENGTH && Query[COMMAND_QUERY_LENGTH] != ' '))
        return 0;
    char arguments[64];
    if (!CopyArguments(Query + COMMAND_QUERY_LENGTH, Length - COMMAND_QUERY_LENGTH, arguments, sizeof(arguments))) {
        Command("?", (char *)Out, Size);
        return (uint32_t)strlen((const char *)Out);
    }
    Command(arguments, (char *)Out, Size);
    return (uint32_t)strlen((const char *)Out);
}

ULONG RingPages() {
    return Ring ? RING_BYTES / 4096 : 0;
}

void Stop() {
    ClearHook();
    GiveRingBack();
}

bool IsSupported() {
    return Supported;
}

} // namespace thread_switches
