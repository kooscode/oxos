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

// Query words: the command parsers (cpu_sampler, memory_read). TakeWord copies the next space-delimited token into Word (at most Size - 1 characters) and
// advances Text past it; false at the end of Text. ParseNumber parses Word as a decimal number; ParseHex parses a hex number at Text (optional 0x, at most 8
// digits) and advances Text past it; false if there are no digits.
inline bool TakeWord(const char *&Text, char *Word, ULONG Size) {
    while (*Text == ' ')
        Text++;
    ULONG n = 0;
    for (; *Text && *Text != ' '; Text++) {
        if (n + 1 < Size)
            Word[n++] = *Text;
    }
    Word[n] = 0;
    return n != 0;
}

inline bool ParseNumber(const char *Word, ULONG &Value) {
    ULONG value = 0, digits = 0;
    for (; *Word >= '0' && *Word <= '9' && digits < 9; Word++, digits++)
        value = value * 10 + (ULONG)(*Word - '0');
    Value = value;
    return digits && !*Word;
}

inline bool ParseHex(const char *&Text, ULONG &Value) {
    if (Text[0] == '0' && (Text[1] == 'x' || Text[1] == 'X'))
        Text += 2;
    ULONG value = 0, digits = 0;
    for (; digits < 8; Text++, digits++) {
        char c = (char)(*Text | 0x20);
        ULONG digit = c >= '0' && c <= '9' ? (ULONG)(c - '0') : c >= 'a' && c <= 'f' ? (ULONG)(c - 'a' + 10) : 16;
        if (digit == 16)
            break;
        value = value << 4 | digit;
    }
    Value = value;
    return digits != 0;
}

// Copies a query's argument text into Text (NUL-terminated); false when it is longer than Text holds.
inline bool CopyArguments(const uint8_t *Arguments, uint32_t Length, char *Text, ULONG Size) {
    if (Length >= Size)
        return false;
    memcpy(Text, Arguments, Length);
    Text[Length] = 0;
    return true;
}

// Takes a hex word (optional 0x, at most 8 digits, the whole token) from Text; false when there is none or it is not one.
inline bool ParseHexWord(const char *&Text, ULONG &Value, char *Word, ULONG Size) {
    if (!TakeWord(Text, Word, Size))
        return false;
    const char *p = Word;
    return ParseHex(p, Value) && *p == 0;
}

} // namespace ring_access
