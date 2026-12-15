// Shared by the ring buffers the host reads over the discovery port (debug_text.cpp, cpu_sampler.cpp): interrupt masking around ring updates and reads
// (the clock interrupt and the network DPC access them too), and parsing of the query's read position.
#pragma once
#include <oxos_sdk.h>

namespace ring_access {

// Disables interrupts; returns the previous EFLAGS for RestoreInterrupts.
inline ULONG DisableInterrupts() {
    ULONG flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags)::"memory");
    return flags;
}

// Restores the interrupt flag saved by DisableInterrupts.
inline void RestoreInterrupts(ULONG Flags) {
    __asm__ volatile("pushl %0; popfl" ::"r"(Flags) : "memory", "cc");
}

// Parses the read position after the query's space ("OXOS-LOG? 1234": Text is " 1234", Length bytes); false if absent.
inline bool ParsePosition(const uint8_t *Text, uint32_t Length, ULONG &Position) {
    if (!Length || Text[0] != ' ')
        return false;
    ULONG value = 0, digits = 0;
    for (uint32_t i = 1; i < Length && Text[i] >= '0' && Text[i] <= '9' && digits < 10; i++, digits++)
        value = value * 10 + (ULONG)(Text[i] - '0');
    Position = value;
    return digits != 0;
}

} // namespace ring_access
