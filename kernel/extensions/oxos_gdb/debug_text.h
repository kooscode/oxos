// The debug text kept for a PC to read without stopping the console (spec/oxos_internal/52 §4.6): every line titles, extensions and the kernel print
// (DbgPrint, OutputDebugString, oxos_log) goes into a ring as it comes, numbered by the position of its first byte since the console's cold boot; a PC asks
// "OXOS-LOG? N" on the discovery port and gets the text from byte N on, as much as fits in one datagram (XODK's `xodk log`).
#pragma once
#include <oxos_sdk.h>

namespace debug_text {

// The ring for this launch, its numbering going on from Next (kept in the state page: a PC's position stays valid across launches). False without memory.
bool Start(ULONG &Next);
// Length bytes of Text into the ring (any IRQL, interrupts off while it copies); the oldest go once it is full.
void Keep(const char *Text, ULONG Length);
// A query on the discovery port: "OXOS-LOG? N" (or "OXOS-LOG?" for the position only) answered in Out (Size bytes): the line
// "OXOS-LOG from=F next=X dropped=D", then the text from F to X. 0 when Query is not one.
uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size);
// The ring freed, the numbering kept in Next (Start's).
void Stop();

} // namespace debug_text
