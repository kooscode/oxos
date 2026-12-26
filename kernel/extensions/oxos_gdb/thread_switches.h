// Thread-switch records (thread_switches.h, spec/oxos_internal/52 §4.13): the kernel's scheduler calls a hook just before every context switch, and the hook
// copies the switch (time, the two threads, the old thread's state, wait reason and priority, the new thread's priority, and with `pmc` both performance
// counters' low words) into a 64 KB ring the host reads over the discovery port while the title runs.
#pragma once
#include <oxos_sdk.h>

namespace thread_switches {

constexpr ULONG REVISION = 1; // the wire contract revision OXOS-FEATURES reports as switch=

// Persistent across launches (the extension's state page): whether recording is on, whether each record carries the performance counters, and the sequence
// number of the next record since cold boot. All zero: disabled.
struct SETTINGS {
    BOOLEAN Enabled;
    BOOLEAN WithCounters;
    ULONG Next;
};

// Extension start, before the debugger attaches: remembers the port, checks that the kernel's debug port has the thread-switch hook (its size covers
// the new member), allocates the ring and installs the hook if recording was left on (before the title claims memory).
void Start(SETTINGS &Settings, const OXOS_DEBUG_PORT &Port);
// Run loop, passive level: allocates the ring after a `start`, installs or clears the hook, frees the ring after a `stop` once the host has read it.
void RunLoop();
// The kernel's thread-switch hook (installed only between `start` and `stop`): records one switch per call.
// `OXOS-SWITCH start [pmc] | stop | info`: writes one reply line without LF into Out (Size bytes including the NUL).
void Command(const char *Arguments, char *Out, uint32_t Size);
// Discovery port queries: "OXOS-SWITCHES? N" (records from sequence number N) or "OXOS-SWITCH ARGUMENTS". Writes the reply into Out (Size bytes) and
// returns its length; 0 for any other query.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);
// Pages the record ring holds while allocated (extension_rings in OXOS-MEMORY?, spec/oxos_internal/52 §4.15).
ULONG RingPages();
// Extension end, after the debugger detaches: clears the hook and frees the ring; the settings and the sequence number persist.
void Stop();
// The running kernel's debug port has the thread-switch hook (OXOS-FEATURES switch=).
bool IsSupported();

} // namespace thread_switches
