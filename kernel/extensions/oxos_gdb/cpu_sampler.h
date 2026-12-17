// Sampling profiler backend (spec/oxos_internal/52 §4.8). Every Nth clock tick records the interrupted context (eip, esp, ebp, thread, IRQL), the top
// of the stack and, with the stack scan, the code and stack addresses above it into a ring buffer the host reads over the discovery port while the title
// runs; the target is never stopped (XODK's `xodk profile`). Controlled with `monitor sample ...` or `OXOS-SAMPLE ...`, read with `OXOS-SAMPLES? N`.
#pragma once
#include <oxos_sdk.h>

namespace cpu_sampler {

constexpr ULONG TSC_KHZ = 733333; // TSC rate: the 733 MHz core clock (reported as tsc_khz in OXOS-SAMPLE and OXOS-FEATURES)

// Persistent across launches (the extension's state page): the sampling configuration, so the next title is sampled from its first tick, and the
// sequence number, so host read positions stay valid. All zero: disabled.
struct SETTINGS {
    ULONG Interval;   // clock ticks (ms) between samples, 1 to 1000; 0: disabled
    ULONG StackWords; // dense stack words per sample, 0 to 128
    BOOLEAN WithIdle; // `all`: idle-thread samples are kept (`title`: counted only)
    ULONG Next;       // sequence number of the next sample since cold boot
    ULONG ScanEntries;        // `scan=N`: maximum stack scan entries per sample, 1 to 200; 0: scan disabled
    ULONG CodeStart, CodeEnd; // `code=START-END`: the title's .text range; return addresses in it are kept by the scan
    ULONG ScanBytes;          // `depth=KB`: how far the scan reads from esp, 16 to 64 KB in bytes; 0: the default, 16 KB
    BOOLEAN WithCounters;     // `pmc`: each sample carries the two performance counters' deltas (performance_counters.h)
    BOOLEAN WithGpu;          // `gpu`: each sample carries the GPU's FIFO get and put pointers and the tick's GPU counters (spec 52 §4.17)
};

// Extension start, before the debugger attaches: allocates the ring if sampling is enabled (before the title claims memory). Port: the kernel's debug
// port.
void Start(SETTINGS &Settings, const OXOS_DEBUG_PORT &Port);
// Run loop, passive level: allocates the ring after a `start` while the title runs; frees it after a `stop` once the host has read it.
void RunLoop();
// Every clock tick with interrupts disabled (the debug port's PollBreakIn and its InterruptedFrame): records a sample when one is due.
void Tick(PULONG InterruptedFrame);
// `monitor sample ARGUMENTS` (target stopped) and `OXOS-SAMPLE ARGUMENTS`: start HZ [WORDS] [title|all] [scan=N code=START-END [depth=KB]], stop,
// info. Writes one reply line without LF into Out (Size bytes including the NUL).
void Command(const char *Arguments, char *Out, uint32_t Size);
// Discovery port query (network DPC): "OXOS-SAMPLES? N" (records from sequence number N) or "OXOS-SAMPLE ARGUMENTS". Writes the reply into Out
// (Size bytes) and returns its length; 0 for any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);
// Pages the sample ring holds while allocated (extension_rings in OXOS-MEMORY?, spec/oxos_internal/52 §4.15).
ULONG RingPages();
// Extension end, after the debugger detaches: frees the ring; the settings and the sequence number persist.
void Stop();

} // namespace cpu_sampler
