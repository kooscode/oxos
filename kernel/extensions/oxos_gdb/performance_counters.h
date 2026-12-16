// Pentium III performance counters backend (performance_counters.h, spec/oxos_internal/52 §4.11): the processor's two general-purpose performance
// counters (MSR 0xC1, 0xC2; select registers 0x186, 0x187), programmed by OXOS for XODK's profiler and read by the sampler on every tick.
#pragma once
#include <oxos_sdk.h>

namespace performance_counters {

constexpr ULONG REVISION = 1; // the wire contract revision OXOS-FEATURES reports as pmc=

// Persistent across launches (the extension's state page): the select values as programmed (OXOS's mask applied), so counting survives a quick reboot.
// Both zero: counting off.
struct SETTINGS {
    ULONG Select0; // MSR 0x186 (event select 0; its enable bit enables both counters)
    ULONG Select1; // MSR 0x187 (event select 1)
};

// Extension start: probes whether this machine has the counters (a select register that keeps its value and a counter that advances); programs the saved
// select values again if it has. Clears Saved when it has not.
void Start(SETTINGS &Saved);
// Extension end: clears the select registers (the state page keeps the select values for the next launch).
void Stop();
// The machine has working counters.
bool IsSupported();
// Counting is programmed (a non-zero select value is in force).
bool IsOn();
// Low 32 bits of both counters (rdpmc; only when supported), with interrupts off by the caller.
void ReadLow(ULONG &Counter0, ULONG &Counter1);
// Discovery port queries "OXOS-PMC set S0 S1", "OXOS-PMC off", "OXOS-PMC info". Writes the reply into Out (Size bytes) and returns its length; 0 for
// any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);

} // namespace performance_counters
