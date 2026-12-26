// Pentium III performance counters backend (performance_counters.h, spec/oxos_internal/52 §4.11).
#include "performance_counters.h"
#include "ring_access.h"

namespace performance_counters {

using ring_access::CopyArguments;
using ring_access::DisableInterrupts;
using ring_access::ParseHexWord;
using ring_access::RestoreInterrupts;
using ring_access::TakeWord;

namespace {

constexpr ULONG MSR_EVENT_SELECT0 = 0x186, MSR_EVENT_SELECT1 = 0x187; // IA32_PERFEVTSEL0/1
constexpr ULONG MSR_COUNTER0 = 0xC1, MSR_COUNTER1 = 0xC2;             // IA32_PERFCTR0/1, 40 bits wide
constexpr ULONG SELECT_PIN_CONTROL = 1UL << 19;                       // always forced off: no performance-monitor pins
constexpr ULONG SELECT_INTERRUPT = 1UL << 20;                         // always forced off: no counter-overflow interrupt (the local APIC is off)
constexpr ULONG SELECT_ENABLE = 1UL << 22;                            // in select 0 it enables both counters
constexpr ULONG EVENT_CLOCK_UNHALTED = 0x79;                          // processor cycles not halted
constexpr ULONG PROBE_SELECT = SELECT_ENABLE | 0x00030000 | EVENT_CLOCK_UNHALTED; // count in user mode and ring 0
constexpr char USAGE[] = "OXOS-PMC error usage: OXOS-PMC set S0 S1 | off | info";

SETTINGS *Settings;   // in the state page, from Start; null before
bool Supported;       // the probe found working counters on this machine

void WriteMsr(ULONG Msr, ULONG Low, ULONG High) {
    __asm__ volatile("wrmsr" ::"c"(Msr), "a"(Low), "d"(High));
}

void ReadMsr(ULONG Msr, ULONG &Low, ULONG &High) {
    __asm__ volatile("rdmsr" : "=a"(Low), "=d"(High) : "c"(Msr));
}

ULONG ReadTscLow() {
    ULONG low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return low;
}

// Enables counting (select 0's bit 22), zeroes both counters, then writes the two select values (select 1 first, then select 0 which enables them).
void Program(ULONG Select0, ULONG Select1) {
    WriteMsr(MSR_EVENT_SELECT0, 0, 0);
    WriteMsr(MSR_COUNTER0, 0, 0);
    WriteMsr(MSR_COUNTER1, 0, 0);
    WriteMsr(MSR_EVENT_SELECT1, Select1, 0);
    WriteMsr(MSR_EVENT_SELECT0, Select0, 0);
}

// Applies OXOS's mask: bits 19 and 20 off in both selects; select 0's enable bit on when either counter is set.
void MaskSelects(ULONG &Select0, ULONG &Select1) {
    constexpr ULONG FORCED_OFF = SELECT_PIN_CONTROL | SELECT_INTERRUPT;
    Select0 &= ~FORCED_OFF;
    Select1 &= ~FORCED_OFF;
    if (Select0 | Select1)
        Select0 |= SELECT_ENABLE;
}

// The machine has the counters: select 0 takes and returns a known value, and after programming "cycles not halted" the counter advances. Read with rdmsr
// (never rdpmc: a machine without the counters may fault there; with the registers it does not have, the readback fails first).
bool Probe() {
    WriteMsr(MSR_EVENT_SELECT0, PROBE_SELECT, 0);
    ULONG low = 0, high = 0;
    ReadMsr(MSR_EVENT_SELECT0, low, high);
    WriteMsr(MSR_EVENT_SELECT0, 0, 0);
    if (low != PROBE_SELECT || high != 0)
        return false;
    WriteMsr(MSR_COUNTER0, 0, 0);
    WriteMsr(MSR_EVENT_SELECT0, PROBE_SELECT, 0);
    ULONG start = ReadTscLow();
    while (ReadTscLow() - start < 10000) {
    }
    ReadMsr(MSR_COUNTER0, low, high);
    WriteMsr(MSR_EVENT_SELECT0, 0, 0);
    WriteMsr(MSR_COUNTER0, 0, 0);
    return (high & 0xFF) != 0 || low != 0;
}

void ReadCounters(ULONG &Counter0Low, ULONG &Counter0High, ULONG &Counter1Low, ULONG &Counter1High, ULONG &TscLow, ULONG &TscHigh) {
    ULONG flags = DisableInterrupts();
    __asm__ volatile("rdpmc" : "=a"(Counter0Low), "=d"(Counter0High) : "c"(0));
    __asm__ volatile("rdpmc" : "=a"(Counter1Low), "=d"(Counter1High) : "c"(1));
    __asm__ volatile("rdtsc" : "=a"(TscLow), "=d"(TscHigh));
    RestoreInterrupts(flags);
}

uint32_t Error(uint8_t *Out, uint32_t Size, const char *Text) {
    int n = snprintf((char *)Out, Size, "%s", Text);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

uint32_t AnswerOn(uint8_t *Out, uint32_t Size, ULONG Select0, ULONG Select1, ULONG Counter0Low, ULONG Counter0High, ULONG Counter1Low,
                  ULONG Counter1High, ULONG TscLow, ULONG TscHigh) {
    int n = snprintf((char *)Out, Size, "OXOS-PMC on sel0=%08lx sel1=%08lx c0=%08lx%08lx c1=%08lx%08lx tsc=%08lx%08lx", Select0, Select1,
                     Counter0High, Counter0Low, Counter1High, Counter1Low, TscHigh, TscLow);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

} // namespace

void Start(SETTINGS &Saved) {
    Settings = &Saved;
    Supported = Probe();
    if (!Supported) {
        Saved.Select0 = Saved.Select1 = 0;
        return;
    }
    ULONG select0 = Saved.Select0, select1 = Saved.Select1;
    MaskSelects(select0, select1);
    if (!(select0 | select1)) {
        Saved.Select0 = Saved.Select1 = 0;
        return;
    }
    ULONG flags = DisableInterrupts();
    Program(select0, select1);
    RestoreInterrupts(flags);
    Saved.Select0 = select0;
    Saved.Select1 = select1;
}

void Stop() {
    if (!Supported)
        return;
    ULONG flags = DisableInterrupts();
    WriteMsr(MSR_EVENT_SELECT0, 0, 0);
    WriteMsr(MSR_EVENT_SELECT1, 0, 0);
    RestoreInterrupts(flags);
}

bool IsSupported() {
    return Supported;
}

bool IsOn() {
    return Supported && Settings && (Settings->Select0 | Settings->Select1) != 0;
}

void ReadLow(ULONG &Counter0, ULONG &Counter1) {
    ULONG high;
    __asm__ volatile("rdpmc" : "=a"(Counter0), "=d"(high) : "c"(0));
    __asm__ volatile("rdpmc" : "=a"(Counter1), "=d"(high) : "c"(1));
}

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    constexpr char QUERY[] = "OXOS-PMC";
    constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;
    if (Length < QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0 || (Length > QUERY_LENGTH && Query[QUERY_LENGTH] != ' '))
        return 0;
    if (!Supported)
        return Error(Out, Size, "OXOS-PMC unsupported");
    char text[48], word[16], junk[4];
    if (!CopyArguments(Query + QUERY_LENGTH, Length - QUERY_LENGTH, text, sizeof(text)))
        return Error(Out, Size, USAGE);
    const char *at = text;
    if (!TakeWord(at, word, sizeof(word)))
        return Error(Out, Size, USAGE);
    if (!strcasecmp(word, "off")) {
        if (TakeWord(at, junk, sizeof(junk)))
            return Error(Out, Size, USAGE);
        ULONG flags = DisableInterrupts();
        Program(0, 0);
        Settings->Select0 = Settings->Select1 = 0;
        RestoreInterrupts(flags);
        return Error(Out, Size, "OXOS-PMC off");
    }
    if (!strcasecmp(word, "set")) {
        ULONG select0 = 0, select1 = 0;
        if (!ParseHexWord(at, select0, word, sizeof(word)) || !ParseHexWord(at, select1, word, sizeof(word)) || TakeWord(at, junk, sizeof(junk)))
            return Error(Out, Size, USAGE);
        MaskSelects(select0, select1);
        ULONG flags = DisableInterrupts();
        Program(select0, select1);
        Settings->Select0 = select0;
        Settings->Select1 = select1;
        RestoreInterrupts(flags);
        if (!(select0 | select1))
            return Error(Out, Size, "OXOS-PMC off");
        ULONG c0Low, c0High, c1Low, c1High, tscLow, tscHigh;
        ReadCounters(c0Low, c0High, c1Low, c1High, tscLow, tscHigh);
        return AnswerOn(Out, Size, select0, select1, c0Low, c0High, c1Low, c1High, tscLow, tscHigh);
    }
    if (!strcasecmp(word, "info")) {
        if (TakeWord(at, junk, sizeof(junk)))
            return Error(Out, Size, USAGE);
        if (!IsOn())
            return Error(Out, Size, "OXOS-PMC off");
        ULONG c0Low, c0High, c1Low, c1High, tscLow, tscHigh;
        ReadCounters(c0Low, c0High, c1Low, c1High, tscLow, tscHigh);
        return AnswerOn(Out, Size, Settings->Select0, Settings->Select1, c0Low, c0High, c1Low, c1High, tscLow, tscHigh);
    }
    return Error(Out, Size, USAGE);
}

} // namespace performance_counters
