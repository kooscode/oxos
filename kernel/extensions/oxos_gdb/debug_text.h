// The debug text kept for a PC to read without stopping the console (spec/oxos_internal/52 §4.6, §4.14): every line titles, extensions and the kernel
// print (DbgPrint, OutputDebugString, oxos_log) goes into a ring as it comes, numbered by the position of its first byte since the console's cold boot; a PC
// asks "OXOS-LOG? N" on the discovery port and gets the text from byte N on, as much as fits in one datagram (XODK's `xodk log`). A second ring keeps the
// time-stamp counter and text position of the last 256 pieces kept, read with "OXOS-LOGTIMES? N".
#pragma once
#include <oxos_sdk.h>

namespace debug_text {

// The rings for this launch, their numbering going on from NextPosition and NextMark (kept in the state page: a PC's position stays valid across
// launches). False without memory.
bool Start(ULONG &NextPosition, ULONG &NextMark);
// Length bytes of Text into the ring (any IRQL, interrupts off while it copies); the oldest go once it is full. One mark (the text's position before the
// write and the TSC) goes into the mark ring.
void Keep(const char *Text, ULONG Length);
// A query on the discovery port: "OXOS-LOG? N" (or "OXOS-LOG?" for the position only) answered in Out (Size bytes): the line
// "OXOS-LOG from=F next=X dropped=D", then the text from F to X; "OXOS-LOGTIMES? N" (or without N): "OXOS-LOGTIMES from=F next=X dropped=D size=12", LF,
// then 12-byte marks {Position, TimeLow, TimeHigh} from mark F to X. 0 when Query is not one.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);
// Pages its rings hold while allocated (extension_rings in OXOS-MEMORY?, §4.15).
ULONG RingPages();
// The rings freed, the numbering kept in Start's references.
void Stop();

} // namespace debug_text
