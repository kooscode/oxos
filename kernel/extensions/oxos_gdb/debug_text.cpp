// The debug text kept for a PC to read without stopping the console (debug_text.h, spec/oxos_internal/52 §4.6).
#include "debug_text.h"
#include "ring_access.h"

namespace debug_text {

using ring_access::DisableInterrupts;
using ring_access::RestoreInterrupts;

namespace {

constexpr ULONG RING_SIZE = 16384;         // bytes kept: at 100-200 ms between a PC's questions, far more than a title prints in that time
constexpr char QUERY[] = "OXOS-LOG?";      // the question, then a space and the position the PC wants text from
constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;

PCHAR Ring;   // RING_SIZE bytes: byte N of the text is at Ring[N % RING_SIZE]
ULONG *Next;  // Start's: the position of the next byte written, since the cold boot
ULONG First;  // the position of the oldest byte still in the ring

} // namespace

bool Start(ULONG &NextPosition) {
    Next = &NextPosition;
    First = NextPosition;
    Ring = (PCHAR)MmAllocateSystemMemory(RING_SIZE, PAGE_READWRITE);
    return Ring != nullptr;
}

void Keep(const char *Text, ULONG Length) {
    if (!Ring)
        return;
    if (Length > RING_SIZE) { // only the end fits
        Text += Length - RING_SIZE;
        Length = RING_SIZE;
    }
    ULONG flags = DisableInterrupts();
    ULONG next = *Next, at = next % RING_SIZE, first = RING_SIZE - at < Length ? RING_SIZE - at : Length;
    memcpy(Ring + at, Text, first);
    memcpy(Ring, Text + first, Length - first);
    *Next = next + Length;
    if (*Next - First > RING_SIZE)
        First = *Next - RING_SIZE;
    RestoreInterrupts(flags);
}

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (!Ring || Length < QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0)
        return 0;
    ULONG flags = DisableInterrupts();
    ULONG next = *Next, first = First, from;
    if (!ring_access::ParsePosition(Query + QUERY_LENGTH, Length - QUERY_LENGTH, from))
        from = next; // the position only
    // Older than the ring: from its oldest byte, the rest counted as dropped. Past the end (the console booted again since the PC asked): from the oldest.
    ULONG dropped = 0;
    if (from - first > next - first) {
        if ((LONG)(from - first) < 0)
            dropped = first - from;
        from = first;
    }
    char header[64];
    int headerLength = snprintf(header, sizeof(header), "OXOS-LOG from=%lu next=%lu dropped=%lu\n", from, next, dropped);
    if (headerLength <= 0 || (uint32_t)headerLength >= Size) {
        RestoreInterrupts(flags);
        return 0;
    }
    ULONG count = next - from;
    if (count > Size - (uint32_t)headerLength)
        count = Size - (uint32_t)headerLength;
    // The header's next= is where this answer's text ends: written again once the count is known.
    headerLength = snprintf(header, sizeof(header), "OXOS-LOG from=%lu next=%lu dropped=%lu\n", from, from + count, dropped);
    memcpy(Out, header, (uint32_t)headerLength);
    for (ULONG i = 0; i < count; i++)
        Out[headerLength + i] = (uint8_t)Ring[(from + i) % RING_SIZE];
    RestoreInterrupts(flags);
    return (uint32_t)headerLength + count;
}

void Stop() {
    ULONG flags = DisableInterrupts();
    PCHAR ring = Ring;
    Ring = nullptr;
    RestoreInterrupts(flags);
    if (ring)
        MmFreeSystemMemory(ring, RING_SIZE);
}

} // namespace debug_text
