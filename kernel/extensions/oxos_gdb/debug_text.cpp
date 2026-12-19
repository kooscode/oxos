// The debug text kept for a PC to read without stopping the console (debug_text.h, spec/oxos_internal/52 §4.6, §4.14).
#include "debug_text.h"
#include "ring_access.h"

namespace debug_text {

using ring_access::DisableInterrupts;
using ring_access::RestoreInterrupts;

namespace {

constexpr ULONG RING_SIZE = 16384;         // bytes kept: at 100-200 ms between a PC's questions, far more than a title prints in that time
constexpr ULONG MARKS = 256;               // text pieces whose position and time are kept
constexpr ULONG MARK_SIZE = 12;
constexpr ULONG PAGE = 4096;
constexpr char QUERY[] = "OXOS-LOG?";      // the question, then a space and the position the PC wants text from
constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;
constexpr char TIMES_QUERY[] = "OXOS-LOGTIMES?"; // the question, then a space and the first mark wanted
constexpr ULONG TIMES_QUERY_LENGTH = sizeof(TIMES_QUERY) - 1;

// One piece of kept text: where it starts in the OXOS-LOG? stream and when it came.
struct MARK {
    ULONG Position;
    ULONG TimeLow, TimeHigh;
};
static_assert(sizeof(MARK) == MARK_SIZE, "mark layout: spec/oxos_internal/52 §4.14");

PCHAR Ring;      // RING_SIZE bytes: byte N of the text is at Ring[N % RING_SIZE]
ULONG *Next;     // Start's: the position of the next byte written, since the cold boot
ULONG First;     // the position of the oldest byte still in the ring
KEPT_TEXT *Kept; // Start's: the last launch's end, which Stop fills with this launch's
PCHAR MarkRing;  // MARKS marks: mark N (since the cold boot) is at MarkRing[N % MARKS * MARK_SIZE]
ULONG *MarksNext; // Start's: the sequence number of the next mark
ULONG MarksFirst; // the sequence number of the oldest mark still in the ring

uint32_t AnswerTimes(const uint8_t *Text, uint32_t Length, uint8_t *Out, uint32_t Size) {
    ULONG flags = DisableInterrupts();
    ULONG next = *MarksNext, first = MarksFirst, from;
    if (!ring_access::ParsePosition(Text, Length, from))
        from = next; // the position only
    ULONG dropped = 0;
    if (from - first > next - first) {
        if ((LONG)(from - first) < 0)
            dropped = first - from;
        from = first;
    }
    char header[80];
    int headerLength = snprintf(header, sizeof(header), "OXOS-LOGTIMES from=%lu next=%lu dropped=%lu size=%lu\n", from, next, dropped, MARK_SIZE);
    if (headerLength <= 0 || (uint32_t)headerLength >= Size) {
        RestoreInterrupts(flags);
        return 0;
    }
    ULONG count = next - from;
    if (count > (Size - (uint32_t)headerLength) / MARK_SIZE)
        count = (Size - (uint32_t)headerLength) / MARK_SIZE;
    headerLength = snprintf(header, sizeof(header), "OXOS-LOGTIMES from=%lu next=%lu dropped=%lu size=%lu\n", from, from + count, dropped, MARK_SIZE);
    memcpy(Out, header, (uint32_t)headerLength);
    for (ULONG i = 0; i < count; i++)
        memcpy(Out + headerLength + i * MARK_SIZE, MarkRing + (from + i) % MARKS * MARK_SIZE, MARK_SIZE);
    RestoreInterrupts(flags);
    return (uint32_t)headerLength + count * MARK_SIZE;
}

} // namespace

bool Start(ULONG &NextPosition, ULONG &NextMark, KEPT_TEXT &LastText) {
    Next = &NextPosition;
    First = NextPosition;
    MarksNext = &NextMark;
    MarksFirst = NextMark;
    Kept = &LastText;
    Ring = (PCHAR)MmAllocateSystemMemory(RING_SIZE, PAGE_READWRITE);
    MarkRing = (PCHAR)MmAllocateSystemMemory(MARKS * MARK_SIZE, PAGE_READWRITE);
    if (Ring && MarkRing) {
        // The last launch's end back at its positions (its marks are gone: OXOS-LOGTIMES? starts with this launch's).
        ULONG kept = LastText.Length <= KEPT_TEXT_SIZE ? LastText.Length : 0;
        First = NextPosition - kept;
        for (ULONG i = 0; i < kept; i++)
            Ring[(First + i) % RING_SIZE] = LastText.Text[i];
        return true;
    }
    if (Ring)
        MmFreeSystemMemory(Ring, RING_SIZE);
    if (MarkRing)
        MmFreeSystemMemory(MarkRing, MARKS * MARK_SIZE);
    Ring = MarkRing = nullptr;
    return false;
}

void Keep(const char *Text, ULONG Length) {
    if (!Ring || !MarkRing || !Length)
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
    ULONG markIndex = *MarksNext;
    auto mark = reinterpret_cast<MARK *>(MarkRing + markIndex % MARKS * MARK_SIZE);
    mark->Position = next;
    __asm__ volatile("rdtsc" : "=a"(mark->TimeLow), "=d"(mark->TimeHigh));
    *MarksNext = markIndex + 1;
    if (*MarksNext - MarksFirst > MARKS)
        MarksFirst = *MarksNext - MARKS;
    RestoreInterrupts(flags);
}

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (!Ring || !MarkRing)
        return 0;
    if (Length >= TIMES_QUERY_LENGTH && memcmp(Query, TIMES_QUERY, TIMES_QUERY_LENGTH) == 0)
        return AnswerTimes(Query + TIMES_QUERY_LENGTH, Length - TIMES_QUERY_LENGTH, Out, Size);
    if (Length < QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0)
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

ULONG RingPages() {
    ULONG pages = 0;
    if (Ring)
        pages += (RING_SIZE + PAGE - 1) / PAGE;
    if (MarkRing)
        pages += (MARKS * MARK_SIZE + PAGE - 1) / PAGE;
    return pages;
}

void Stop() {
    ULONG flags = DisableInterrupts();
    PCHAR ring = Ring, marks = MarkRing;
    Ring = MarkRing = nullptr;
    RestoreInterrupts(flags);
    if (ring && marks) { // without the rings nothing was kept this launch: the last launch's end stays
        ULONG kept = *Next - First < KEPT_TEXT_SIZE ? *Next - First : KEPT_TEXT_SIZE;
        for (ULONG i = 0; i < kept; i++)
            Kept->Text[i] = ring[(*Next - kept + i) % RING_SIZE];
        Kept->Length = kept;
    }
    if (ring)
        MmFreeSystemMemory(ring, RING_SIZE);
    if (marks)
        MmFreeSystemMemory(marks, MARKS * MARK_SIZE);
}

} // namespace debug_text
