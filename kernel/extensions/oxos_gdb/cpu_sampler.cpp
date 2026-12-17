// Sampling profiler backend (cpu_sampler.h, spec/oxos_internal/52 §4.8).
#include "cpu_sampler.h"
#include "performance_counters.h"
#include "ring_access.h"
#include <screen_capture/screen_capture.h>

namespace cpu_sampler {

using ring_access::DisableInterrupts;
using ring_access::ParseHex;
using ring_access::ParseNumber;
using ring_access::RestoreInterrupts;
using ring_access::TakeWord;

namespace {

constexpr ULONG RING_BYTES = 256 * 1024;      // ring buffer: 64 pages taken from title memory while sampling is enabled (user, 2026-12-14)
constexpr ULONG MAX_STACK_WORDS = 128;        // maximum dense stack words per sample
constexpr ULONG DEFAULT_STACK_WORDS = 32;     // when `start` gives none
constexpr ULONG CLOCK_HZ = 1000;              // clock interrupt rate: the maximum sampling rate
constexpr ULONG RETRY_MS = 1000;              // retry interval after a failed ring allocation
constexpr ULONG KEEP_AFTER_STOP_MS = 5000;    // after `stop`, how long the ring is kept for the host to drain it
constexpr ULONG TITLE_SPACE_END = 0x80000000; // end of the title's address space
constexpr ULONG KERNEL_BASE = 0x80010000;     // kernel image base (PE headers)
constexpr ULONG SAVED_EBP = 7;                // the interrupted ebp: words below the interrupted eip in the IRQ frame (spec/oxos_internal/51 §2.2)
constexpr ULONG PAGE = 4096;
constexpr ULONG MAX_SCAN_ENTRIES = 200;       // maximum stack scan entries per sample (`scan=N`)
constexpr ULONG DEFAULT_SCAN_KB = 16;         // stack scan depth from esp without `depth=`: bounds the time spent in the clock interrupt
constexpr ULONG MIN_SCAN_KB = 16, MAX_SCAN_KB = 64; // `depth=` range (user, 2026-12-15)
constexpr ULONG MAX_RECORD = 1360;            // maximum record size: one record and the reply header fit one datagram
constexpr char SAMPLES_QUERY[] = "OXOS-SAMPLES?"; // readout query, then a space and the first sequence number wanted
constexpr char COMMAND_QUERY[] = "OXOS-SAMPLE";   // control query, then a space and the command (none: info)
constexpr ULONG SAMPLES_QUERY_LENGTH = sizeof(SAMPLES_QUERY) - 1, COMMAND_QUERY_LENGTH = sizeof(COMMAND_QUERY) - 1;

// Sample context (SAMPLE::Where).
constexpr UCHAR WHERE_TITLE = 0;  // eip below 0x80000000: title code
constexpr UCHAR WHERE_KERNEL = 1; // eip in the kernel image
constexpr UCHAR WHERE_IDLE = 2;   // the idle thread is current
constexpr UCHAR WHERE_OTHER = 3;  // elsewhere: an extension, the kernel modules

// Record header as stored in the ring and sent to the host (little-endian); the dense stack words follow, the first from Esp.
struct SAMPLE {
    ULONG TimeLow, TimeHigh; // TSC (rdtsc)
    ULONG Eip;               // interrupted eip
    ULONG Esp;               // interrupted esp: address of the first stack word
    ULONG Ebp;               // interrupted ebp
    ULONG Thread;            // current thread (KTHREAD address)
    UCHAR Where;             // WHERE_...
    UCHAR Irql;              // IRQL of the interrupted code
    UCHAR Words;             // stack words copied: fewer than requested where present pages end; the rest are zero
    UCHAR Flags;             // SCAN_* flags
};
static_assert(sizeof(SAMPLE) == 28, "record header layout: spec/oxos_internal/52 §4.8");

// SAMPLE::Flags.
constexpr UCHAR SCAN_CUT = 0x01;       // scan truncated: depth limit or a non-present page
constexpr UCHAR SCAN_OFF_STACK = 0x02; // esp not on the current thread's stack (a DPC stack): not scanned
constexpr UCHAR COUNTERS_PRESENT = 0x04; // the record carries Counter0 and Counter1 after the header
constexpr UCHAR FIRST_SAMPLE = 0x08;     // first sample since `start`: its counter deltas are 0
constexpr UCHAR GPU_FIELDS = 0x10;       // the record carries GpuGet and GpuPut after the header (and the counters, with `pmc`)
constexpr UCHAR GPU_BUSY = 0x20;         // PGRAPH was busy at the tick (`get != put` or status != 0)

// Stack scan trailer after the dense words: the entry count, then the entries.
struct SCAN_HEAD {
    USHORT Kept;    // entries that follow, at most `scan=N`
    USHORT LeftOut; // matches beyond N, not kept
};
struct __attribute__((packed)) SCAN_ENTRY {
    USHORT Offset; // offset from esp in words
    ULONG Value;   // the code or stack address stored there
};
static_assert(sizeof(SCAN_HEAD) == 4 && sizeof(SCAN_ENTRY) == 6, "stack scan layout: spec/oxos_internal/52 §4.8");

SETTINGS *Settings;              // in the state page, from Start; null before Start
const OXOS_DEBUG_PORT *Port;     // the kernel's debug port
PUCHAR Ring;                     // RING_BYTES: sample N at Ring + N % Capacity * RecordSize; null while not allocated
ULONG FixedSize;                 // fixed record size: SAMPLE, the dense words and, with the scan, SCAN_HEAD
ULONG RecordSize;                // ring slot size: FixedSize plus room for N scan entries
ULONG Capacity;                  // ring capacity in records
ULONG First;                     // sequence number of the oldest record in the ring
ULONG Countdown;                 // ticks until the next sample
PVOID IdleThread;                // the idle thread (WHERE_IDLE)
ULONG KernelLength;              // kernel image size from KERNEL_BASE (SizeOfImage)
ULONG OwnStart, OwnLength;       // this extension's image, excluded from sampling (0: not yet located)
ULONG Taken;                     // since `start`: samples kept
ULONG IdleCounted;               // ... idle-thread ticks discarded (`title`)
ULONG OwnCounted;                // ... ticks in the debugger's own code, discarded
ULONG Missed;                    // ... samples due while no ring was allocated
ULONG AverageCycles;             // overhead per kept sample in CPU cycles, moving average over ~16 samples
bool OutOfMemory;                // ring allocation failed: retried every RETRY_MS
ULONG TriedAt;                   // KeTickCount of the last allocation attempt
ULONG StoppedAt;                 // KeTickCount of `stop`
bool AllRead;                    // stopped and the host has read the last record: the ring can be freed
ULONG PrevCounter0, PrevCounter1; // the counters at the previous sampling tick (`pmc`)
bool FirstCounter;                // the next sampling tick is the first since `start`: its deltas are 0
unsigned long long GpuTicks;      // sampling ticks since `start` (`gpu`): every tick, kept sample or not
unsigned long long GpuBusy;       // ... those where the GPU was not idle
unsigned long long GpuBacklog;    // ... sum of put - get for ticks where put >= get
unsigned long long GpuWrapped;    // ... ticks where put < get (the ring wrapped)

// --- Images

// SizeOfImage of the PE image at Base; 0 if no valid PE headers are there.
ULONG ReadImageLength(ULONG Base) {
    if (!Port->IsAddressValid((PVOID)Base) || *(const USHORT *)Base != 0x5A4D) // "MZ"
        return 0;
    ULONG headers = Base + *(const ULONG *)(Base + 0x3C);
    if (!Port->IsAddressValid((PVOID)headers) || *(const ULONG *)headers != 0x00004550) // "PE\0\0"
        return 0;
    return *(const ULONG *)(headers + 0x50); // optional header: SizeOfImage
}

// Locates this extension's image in the kernel's extension list (once listed as loaded).
void FindOwnImage() {
    for (ULONG i = 0; i < oxos_extension_count(); i++) {
        OXOS_EXTENSION_INFO info = {sizeof(info)};
        if (oxos_extension_info(i, &info) && (ULONG)&Tick - (ULONG)info.Base < info.ImageSize) {
            OwnStart = (ULONG)info.Base;
            OwnLength = info.ImageSize;
            return;
        }
    }
}

// --- The ring

// Allocates the ring (passive level); sets OutOfMemory on failure.
void TakeRing() {
    TriedAt = KeTickCount;
    auto ring = (PUCHAR)MmAllocateSystemMemory(RING_BYTES, PAGE_READWRITE);
    if (!ring) {
        if (!OutOfMemory)
            oxos_log("Sampling profiler: ring buffer allocation (256 KB) failed; retrying every second.");
        OutOfMemory = true;
        return;
    }
    OutOfMemory = false;
    ULONG flags = DisableInterrupts();
    Ring = ring;
    First = Settings->Next;
    RestoreInterrupts(flags);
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

// Copies up to Words stack words from Esp into Out, stopping where present pages end (at most two pages: 128 words are 512 bytes), and zero-fills the
// rest. Returns the number copied.
ULONG CopyStackWords(ULONG Esp, PULONG Out, ULONG Words) {
    ULONG readable = 0;
    if (Port->IsAddressValid((PVOID)Esp)) {
        ULONG pageEnd = (Esp | (PAGE - 1)) + 1;
        readable = (pageEnd - Esp) / 4;
        if (readable < Words && Port->IsAddressValid((PVOID)pageEnd))
            readable += PAGE / 4;
    }
    ULONG count = readable < Words ? readable : Words;
    memcpy(Out, (const void *)Esp, count * 4);
    memset(Out + count, 0, (Words - count) * 4);
    return count;
}

// Record sizes from the settings: the fixed part and the ring slot.
void SetSizes() {
    FixedSize = sizeof(SAMPLE) + (Settings->WithCounters ? 8 : 0) + (Settings->WithGpu ? 8 : 0) + 4 * Settings->StackWords +
                (Settings->ScanEntries ? sizeof(SCAN_HEAD) : 0);
    RecordSize = FixedSize + sizeof(SCAN_ENTRY) * Settings->ScanEntries;
    Capacity = RING_BYTES / RecordSize;
}

// Wire length of the record at Record: the fixed part plus its kept scan entries.
ULONG UsedLength(const UCHAR *Record) {
    if (!Settings->ScanEntries)
        return FixedSize;
    return FixedSize + sizeof(SCAN_ENTRY) * reinterpret_cast<const SCAN_HEAD *>(Record + FixedSize - sizeof(SCAN_HEAD))->Kept;
}

// Fills a scan entry: the slot's offset from esp in words, and the value stored there.
inline void SetEntry(SCAN_ENTRY &Entry, ULONG Slot, ULONG Esp, ULONG Value) {
    Entry.Offset = (USHORT)((Slot - Esp) / 4);
    Entry.Value = Value;
}

// Stack scan (`scan=N`): reads from the end of the dense words to the current thread's stack top (FS:4, as titles read it: below the FX save area),
// capped at the scan depth from esp, and keeps {offset from esp in words, value} entries, at most N (user, 2026-12-15, from a 3D title's captures):
// - return-address candidates: values in the title's .text (`code=`) or in the kernel image, the latter only before the first title-code match (live
//   kernel frames lie between esp and the title's frames; kernel addresses deeper in a title stack are stale);
// - saved-EBP candidates: an upward stack pointer (above its slot, below the stack top) in the word just below a return-address candidate, where a
//   function that pushes ebp first saves it (CFA-8). Other stack pointers are pointers to locals and are not kept.
// Return addresses take priority: they fill the slots from the front and saved EBPs from the back; with every slot taken, a return address evicts the
// latest saved EBP. At the end the saved-EBP run is reversed and moved behind the return-address run, so both are in ascending offset order. Matches not
// kept are counted.
void ScanStack(SAMPLE *Sample) {
    auto head = reinterpret_cast<SCAN_HEAD *>(reinterpret_cast<PUCHAR>(Sample) + FixedSize - sizeof(SCAN_HEAD));
    auto entries = reinterpret_cast<SCAN_ENTRY *>(head + 1);
    ULONG esp = Sample->Esp, top, limit, code = 0, stack = 0, leftOut = 0;
    bool titleSeen = false;            // a title-code match was found: kernel addresses from here on are stale
    ULONG savedEbpAt = 0, savedEbp = 0; // the previous word, when it is an upward stack pointer (0: it is not)
    __asm__ volatile("movl %%fs:4, %0" : "=r"(top));
    __asm__ volatile("movl %%fs:8, %0" : "=r"(limit));
    if (esp < limit || esp >= top || (esp & 3)) {
        Sample->Flags |= SCAN_OFF_STACK;
    } else {
        // Copied to locals: stores through `entries` may alias the settings and globals, which would force a reload per word.
        ULONG end = top, codeStart = Settings->CodeStart, codeLength = Settings->CodeEnd - codeStart, kernelLength = KernelLength;
        ULONG most = Settings->ScanEntries, depth = Settings->ScanBytes ? Settings->ScanBytes : DEFAULT_SCAN_KB * 1024;
        if (top - esp > depth) {
            end = esp + depth;
            Sample->Flags |= SCAN_CUT;
        }
        // One page at a time: presence checked once per page.
        for (ULONG at = esp + 4 * Settings->StackWords; at < end;) {
            if (!Port->IsAddressValid((PVOID)at)) {
                Sample->Flags |= SCAN_CUT;
                break;
            }
            ULONG pageEnd = (at | (PAGE - 1)) + 1, stop = pageEnd < end ? pageEnd : end;
            for (; at < stop; at += 4) {
                ULONG value = *(const ULONG *)at;
                bool returnCandidate = value - codeStart < codeLength;
                if (returnCandidate)
                    titleSeen = true;
                else
                    returnCandidate = !titleSeen && value - KERNEL_BASE < kernelLength;
                if (!returnCandidate) {
                    savedEbpAt = value > at && value < top ? at : 0;
                    savedEbp = value;
                    continue;
                }
                ULONG pairedAt = savedEbpAt == at - 4 ? savedEbpAt : 0;
                savedEbpAt = 0;
                if (code + stack == most && stack) {
                    stack--; // the latest saved EBP makes room for the return address
                    leftOut++;
                }
                if (code + stack == most) {
                    leftOut += pairedAt ? 2 : 1;
                    continue;
                }
                SetEntry(entries[code++], at, esp, value);
                if (!pairedAt)
                    continue;
                if (code + stack == most) {
                    leftOut++;
                    continue;
                }
                SetEntry(entries[most - ++stack], pairedAt, esp, savedEbp);
            }
        }
        // The stack run, entries[most - stack .. most - 1], is in descending offset order: reverse it, then close the gap behind the code run.
        for (ULONG i = most - stack, j = most - 1; stack && i < j; i++, j--) {
            SCAN_ENTRY swapped = entries[i];
            entries[i] = entries[j];
            entries[j] = swapped;
        }
        if (stack && code + stack < most)
            memmove(&entries[code], &entries[most - stack], stack * sizeof(SCAN_ENTRY));
    }
    head->Kept = (USHORT)(code + stack);
    head->LeftOut = (USHORT)leftOut; // at most MAX_SCAN_KB * 1024 / 4
}

// --- Commands

// Status line: state (on; starting: ring not yet allocated; no_memory; off), rate, dense words, mode, fixed record size, ring occupancy, next sequence
// number, counters since `start`, TSC rate, overhead per sample in cycles; then the scan settings.
void Describe(char *Out, uint32_t Size) {
    ULONG flags = DisableInterrupts();
    ULONG interval = Settings->Interval, next = Settings->Next, used = Ring ? next - First : 0, capacity = Ring ? Capacity : 0;
    const char *state = !interval ? "off" : Ring ? "on" : OutOfMemory ? "no_memory" : "starting";
    int n = snprintf(Out, Size, "OXOS-SAMPLE %s hz=%lu words=%lu mode=%s size=%lu ring=%lu/%lu next=%lu taken=%lu idle=%lu skipped=%lu missed=%lu "
                     "tsc_khz=%lu cycles=%lu", state, interval ? CLOCK_HZ / interval : 0, Settings->StackWords, Settings->WithIdle ? "all" : "title",
                     FixedSize, used, capacity, next, Taken, IdleCounted, OwnCounted, Missed, TSC_KHZ, AverageCycles);
    if (Settings->ScanEntries && n > 0 && (uint32_t)n < Size) {
        int m = snprintf(Out + n, Size - (uint32_t)n, " scan=%lu code=%08lx-%08lx depth=%lu", Settings->ScanEntries, Settings->CodeStart,
                         Settings->CodeEnd, (Settings->ScanBytes ? Settings->ScanBytes : DEFAULT_SCAN_KB * 1024) / 1024);
        if (m > 0)
            n += m;
    }
    if (Settings->WithCounters && n > 0 && (uint32_t)n < Size)
        snprintf(Out + n, Size - (uint32_t)n, " pmc=on");
    if (Settings->WithGpu && n > 0 && (uint32_t)n < Size)
        snprintf(Out + n, Size - (uint32_t)n, " gpu=on gpu_ticks=%llu gpu_busy=%llu gpu_backlog=%llu gpu_wrapped=%llu", GpuTicks, GpuBusy, GpuBacklog,
                 GpuWrapped);
    RestoreInterrupts(flags);
}

// `start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]]`: enables sampling from the next tick and clears the ring (sequence numbers continue).
// On a bad argument writes the error line into Out and returns false.
bool StartSampling(const char *Arguments, char *Out, uint32_t Size) {
    char word[40];
    ULONG hz = 0, words = DEFAULT_STACK_WORDS, scan = 0, codeStart = 0, codeEnd = 0, depthKb = 0;
    BOOLEAN withIdle = FALSE;
    bool withCounters = false;
    bool withGpu = false;
    if (!TakeWord(Arguments, word, sizeof(word)) || !ParseNumber(word, hz) || hz < 1 || hz > CLOCK_HZ) {
        snprintf(Out, Size, "OXOS-SAMPLE error hz 1-1000");
        return false;
    }
    bool usage = false, code = false;
    for (bool first = true; !usage && TakeWord(Arguments, word, sizeof(word)); first = false) {
        if (first && word[0] >= '0' && word[0] <= '9') {
            if (!ParseNumber(word, words) || words > MAX_STACK_WORDS) {
                snprintf(Out, Size, "OXOS-SAMPLE error words 0-128");
                return false;
            }
        } else if (!strcasecmp(word, "all") || !strcasecmp(word, "title")) {
            withIdle = !strcasecmp(word, "all");
        } else if (!strncasecmp(word, "scan=", 5)) {
            if (!ParseNumber(word + 5, scan) || scan < 1 || scan > MAX_SCAN_ENTRIES) {
                snprintf(Out, Size, "OXOS-SAMPLE error scan 1-200");
                return false;
            }
        } else if (!strncasecmp(word, "depth=", 6)) {
            if (!ParseNumber(word + 6, depthKb) || depthKb < MIN_SCAN_KB || depthKb > MAX_SCAN_KB) {
                snprintf(Out, Size, "OXOS-SAMPLE error depth 16-64");
                return false;
            }
        } else if (!strncasecmp(word, "code=", 5)) {
            const char *range = word + 5;
            code = ParseHex(range, codeStart) && *range++ == '-' && ParseHex(range, codeEnd) && !*range && codeStart < codeEnd;
            usage = !code;
        } else if (!strcasecmp(word, "pmc")) {
            withCounters = true;
        } else if (!strcasecmp(word, "gpu")) {
            withGpu = true;
        } else {
            usage = true;
        }
    }
    if (usage || (scan != 0) != code || (depthKb && !scan)) {
        snprintf(Out, Size, "OXOS-SAMPLE error usage: start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]] [pmc] [gpu], stop, info");
        return false;
    }
    if (withCounters && !performance_counters::IsOn()) {
        snprintf(Out, Size, "OXOS-SAMPLE error pmc is off");
        return false;
    }
    if (withGpu && scan) { // the 8 GPU bytes may push a scan over the record limit: lower N to what fits (CN2)
        ULONG base = sizeof(SAMPLE) + (withCounters ? 8u : 0u) + 8u + 4u * words + sizeof(SCAN_HEAD);
        ULONG maxScan = (MAX_RECORD - base) / sizeof(SCAN_ENTRY);
        if (scan > maxScan)
            scan = maxScan;
    }
    if (sizeof(SAMPLE) + (withCounters ? 8 : 0) + (withGpu ? 8 : 0) + 4 * words + (scan ? sizeof(SCAN_HEAD) : 0) + sizeof(SCAN_ENTRY) * scan >
        MAX_RECORD) {
        snprintf(Out, Size, "OXOS-SAMPLE error record size over 1360 bytes (%u + 4 x WORDS + 6 x N)",
                 32u + (withCounters ? 8u : 0u) + (withGpu ? 8u : 0u));
        return false;
    }
    ULONG interval = (CLOCK_HZ + hz / 2) / hz;
    ULONG flags = DisableInterrupts();
    Settings->StackWords = words;
    Settings->WithIdle = withIdle;
    Settings->ScanEntries = scan;
    Settings->CodeStart = codeStart;
    Settings->CodeEnd = codeEnd;
    Settings->ScanBytes = (depthKb ? depthKb : DEFAULT_SCAN_KB) * 1024;
    Settings->WithCounters = withCounters ? TRUE : FALSE;
    Settings->WithGpu = withGpu ? TRUE : FALSE;
    FirstCounter = true;
    GpuTicks = GpuBusy = GpuBacklog = GpuWrapped = 0;
    SetSizes();
    First = Settings->Next;
    Countdown = 1;
    Taken = IdleCounted = OwnCounted = Missed = AverageCycles = 0;
    AllRead = false;
    Settings->Interval = interval ? interval : 1;
    RestoreInterrupts(flags);
    return true;
}

// Writes the reply header with LF: "OXOS-SAMPLES from=F next=X dropped=D size=S", plus " scan=N" with the scan. Returns its length; 0 if it does not fit.
uint32_t WriteHeader(char *Header, uint32_t Size, ULONG From, ULONG Next, ULONG Dropped) {
    int n = snprintf(Header, Size, "OXOS-SAMPLES from=%lu next=%lu dropped=%lu size=%lu", From, Next, Dropped, FixedSize);
    if (n <= 0 || (uint32_t)n >= Size)
        return 0;
    if (Settings->ScanEntries) {
        int m = snprintf(Header + n, Size - n, " scan=%lu", Settings->ScanEntries);
        if (m <= 0 || (uint32_t)(n + m) >= Size)
            return 0;
        n += m;
    }
    if (Settings->WithCounters) {
        int m = snprintf(Header + n, Size - n, " pmc=1");
        if (m <= 0 || (uint32_t)(n + m) >= Size)
            return 0;
        n += m;
    }
    if (Settings->WithGpu) {
        int m = snprintf(Header + n, Size - n, " gpu=1");
        if (m <= 0 || (uint32_t)(n + m) >= Size)
            return 0;
        n += m;
    }
    int m = snprintf(Header + n, Size - n, "\n");
    if (m <= 0 || (uint32_t)(n + m) >= Size)
        return 0;
    return (uint32_t)(n + m);
}

// Reply to `OXOS-SAMPLES? N` (Text: " N"; empty: position only) into Out (Size bytes): the header, then records F to X - 1, as many as fit, each
// carrying only its kept scan entries.
uint32_t AnswerSamples(const uint8_t *Text, uint32_t Length, uint8_t *Out, uint32_t Size) {
    ULONG flags = DisableInterrupts();
    ULONG next = Settings->Next, first = Ring ? First : next, from;
    if (!ring_access::ParsePosition(Text, Length, from))
        from = next;
    // Before the oldest record: start there and report the gap as dropped. Past the newest (the console rebooted since the last read): start at the oldest.
    ULONG dropped = 0;
    if (from - first > next - first) {
        if ((LONG)(from - first) < 0)
            dropped = first - from;
        from = first;
    }
    char header[112];
    uint32_t headerLength = WriteHeader(header, sizeof(header), from, next, dropped);
    if (!headerLength || headerLength >= Size) {
        RestoreInterrupts(flags);
        return 0;
    }
    ULONG count = 0, room = Size - headerLength, used = 0;
    for (; from + count != next; count++) {
        ULONG length = UsedLength(Ring + (from + count) % Capacity * RecordSize);
        if (used + length > room)
            break;
        used += length;
    }
    // Rewrite the header with next= at the end of this reply's records (never longer than the first version).
    headerLength = WriteHeader(header, sizeof(header), from, from + count, dropped);
    memcpy(Out, header, headerLength);
    PUCHAR out = Out + headerLength;
    for (ULONG i = 0; i < count; i++) {
        const UCHAR *record = Ring + (from + i) % Capacity * RecordSize;
        ULONG length = UsedLength(record);
        memcpy(out, record, length);
        out += length;
    }
    if (!Settings->Interval && from + count == next)
        AllRead = true;
    RestoreInterrupts(flags);
    return (uint32_t)(out - Out);
}

} // namespace

// --- The extension's calls

void Start(SETTINGS &SavedSettings, const OXOS_DEBUG_PORT &KernelPort) {
    Settings = &SavedSettings;
    Port = &KernelPort;
    SetSizes();
    Countdown = 1;
    FirstCounter = true;
    PVOID idle[1];
    IdleThread = Port->ListThreads(idle, 1) ? idle[0] : nullptr;
    KernelLength = ReadImageLength(KERNEL_BASE);
    FindOwnImage();
    if (Settings->Interval)
        TakeRing();
}

void RunLoop() {
    if (!OwnLength)
        FindOwnImage();
    ULONG now = KeTickCount;
    if (Settings->Interval && !Ring && (!OutOfMemory || now - TriedAt >= RETRY_MS))
        TakeRing();
    else if (!Settings->Interval && Ring && (AllRead || now - StoppedAt >= KEEP_AFTER_STOP_MS))
        GiveRingBack();
}

void Tick(PULONG InterruptedFrame) {
    if (!Settings || !Settings->Interval || --Countdown)
        return;
    Countdown = Settings->Interval;
    ULONG delta0 = 0, delta1 = 0;
    bool firstSample = false;
    if (Settings->WithCounters) {
        ULONG counter0, counter1;
        performance_counters::ReadLow(counter0, counter1);
        if (FirstCounter) {
            FirstCounter = false;
            firstSample = true;
        } else {
            delta0 = counter0 - PrevCounter0;
            delta1 = counter1 - PrevCounter1;
        }
        PrevCounter0 = counter0;
        PrevCounter1 = counter1;
    }
    ULONG gpuGet = 0, gpuPut = 0;
    bool gpuBusy = false;
    if (Settings->WithGpu) {
        oxos::screen_capture::GPU_STATE state;
        oxos::screen_capture::ReadGpuState(state);
        gpuGet = state.Get;
        gpuPut = state.Put;
        gpuBusy = !state.Idle;
        GpuTicks++;
        if (gpuBusy)
            GpuBusy++;
        if (state.Put >= state.Get)
            GpuBacklog += (unsigned long long)(state.Put - state.Get);
        else
            GpuWrapped++;
    }
    ULONG eip = InterruptedFrame[0];
    if (eip - OwnStart < OwnLength) {
        OwnCounted++;
        return;
    }
    PVOID thread = Port->CurrentThread();
    UCHAR where = thread == IdleThread                ? WHERE_IDLE
                  : eip < TITLE_SPACE_END             ? WHERE_TITLE
                  : eip - KERNEL_BASE < KernelLength ? WHERE_KERNEL
                                                      : WHERE_OTHER;
    if (where == WHERE_IDLE && !Settings->WithIdle) {
        IdleCounted++;
        return;
    }
    if (!Ring) {
        Missed++;
        return;
    }
    ULONG number = Settings->Next;
    auto sample = reinterpret_cast<SAMPLE *>(Ring + number % Capacity * RecordSize);
    __asm__ volatile("rdtsc" : "=a"(sample->TimeLow), "=d"(sample->TimeHigh));
    sample->Eip = eip;
    sample->Esp = (ULONG)(InterruptedFrame + 3); // eip, cs, eflags were pushed on the interrupted stack (no privilege change: all code runs in ring 0)
    sample->Ebp = InterruptedFrame[-(LONG)SAVED_EBP];
    sample->Thread = (ULONG)thread;
    sample->Where = where;
    sample->Irql = KeGetCurrentIrql(); // not yet raised by the clock interrupt
    sample->Flags = 0;
    PUCHAR body = reinterpret_cast<PUCHAR>(sample) + sizeof(SAMPLE);
    if (Settings->WithCounters) {
        reinterpret_cast<ULONG *>(body)[0] = delta0;
        reinterpret_cast<ULONG *>(body)[1] = delta1;
        body += 8;
        sample->Flags = COUNTERS_PRESENT | (firstSample ? FIRST_SAMPLE : 0);
    }
    if (Settings->WithGpu) {
        reinterpret_cast<ULONG *>(body)[0] = gpuGet;
        reinterpret_cast<ULONG *>(body)[1] = gpuPut;
        body += 8;
        sample->Flags |= GPU_FIELDS | (gpuBusy ? GPU_BUSY : 0);
    }
    sample->Words = (UCHAR)CopyStackWords(sample->Esp, reinterpret_cast<PULONG>(body), Settings->StackWords);
    if (Settings->ScanEntries)
        ScanStack(sample);
    Settings->Next = number + 1;
    if (number + 1 - First > Capacity)
        First = number + 1 - Capacity;
    Taken++;
    ULONG now;
    __asm__ volatile("rdtsc" : "=a"(now) : : "edx");
    AverageCycles = AverageCycles - AverageCycles / 16 + (now - sample->TimeLow) / 16;
}

void Command(const char *Arguments, char *Out, uint32_t Size) {
    char word[8];
    TakeWord(Arguments, word, sizeof(word));
    if (!strcasecmp(word, "start")) {
        if (!StartSampling(Arguments, Out, Size))
            return;
    } else if (!strcasecmp(word, "stop")) {
        ULONG flags = DisableInterrupts();
        Settings->Interval = 0;
        StoppedAt = KeTickCount;
        RestoreInterrupts(flags);
    } else if (word[0] && strcasecmp(word, "info") != 0) {
        snprintf(Out, Size, "OXOS-SAMPLE error usage: start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]] [pmc] [gpu], stop, info");
        return;
    }
    Describe(Out, Size);
}

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (!Settings)
        return 0;
    if (Length >= SAMPLES_QUERY_LENGTH && !memcmp(Query, SAMPLES_QUERY, SAMPLES_QUERY_LENGTH))
        return AnswerSamples(Query + SAMPLES_QUERY_LENGTH, Length - SAMPLES_QUERY_LENGTH, Out, Size);
    if (Length < COMMAND_QUERY_LENGTH || memcmp(Query, COMMAND_QUERY, COMMAND_QUERY_LENGTH) != 0 ||
        (Length > COMMAND_QUERY_LENGTH && Query[COMMAND_QUERY_LENGTH] != ' '))
        return 0;
    char arguments[128];
    uint32_t n = Length - COMMAND_QUERY_LENGTH < sizeof(arguments) - 1 ? Length - COMMAND_QUERY_LENGTH : sizeof(arguments) - 1;
    memcpy(arguments, Query + COMMAND_QUERY_LENGTH, n);
    arguments[n] = 0;
    Command(arguments, (char *)Out, Size);
    return (uint32_t)strlen((const char *)Out);
}

ULONG RingPages() {
    return Ring ? RING_BYTES / PAGE : 0;
}

void Stop() {
    GiveRingBack();
}

} // namespace cpu_sampler
