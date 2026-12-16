// Non-stop memory reads and one-word writes over the discovery port (memory_read.h, spec/oxos_internal/52 §4.10).
#include "memory_read.h"
#include "ring_access.h"
#include <gdb_stub/gdb_stub.h>

namespace memory_read {

using ring_access::DisableInterrupts;
using ring_access::ParseHex;
using ring_access::ParseNumber;
using ring_access::RestoreInterrupts;
using ring_access::TakeWord;

namespace {

constexpr ULONG MAX_READ = 1400;              // bytes per answer: the longest header plus them fit one 1464-byte datagram
constexpr ULONG PAGE = 4096;
constexpr ULONG TITLE_SPACE_END = 0x80000000; // end of the title's address space: OXOS-MEMW writes only below it
constexpr uint32_t TEXT_MAX = 96;             // the longest argument text accepted
constexpr char MEM_QUERY[] = "OXOS-MEM?";     // read: then " ADDRESS LENGTH"
constexpr char MEMW_QUERY[] = "OXOS-MEMW";    // write: then " ADDRESS VALUE"
constexpr ULONG MEM_QUERY_LENGTH = sizeof(MEM_QUERY) - 1, MEMW_QUERY_LENGTH = sizeof(MEMW_QUERY) - 1;

// The page tables as the kernel maps them (kernel/src/memory/memory.h PdeAddress, PteAddressOf): the page directory at 0xC0300000 and the page tables at
// 0xC0000000 + address >> 10, which is how the writable test reads them.
constexpr ULONG PAGE_DIRECTORY = 0xC0300000, PAGE_TABLES = 0xC0000000;
constexpr ULONG PTE_PRESENT = 0x01, PTE_WRITE = 0x02, PTE_LARGE = 0x80;

// How many of Count bytes from Address are readable: the test gdb's 'm' uses (oxos::gdb_stub::IsAccessible: the page table, the I/O registers and the GPU's
// view of the RAM refused), checked once per page; the count stops at the first page that fails.
ULONG AccessibleLength(ULONG Address, ULONG Count) {
    ULONG done = 0;
    while (done < Count) {
        ULONG at = Address + done;
        if (!oxos::gdb_stub::IsAccessible(at))
            break;
        ULONG chunk = (at | (PAGE - 1)) + 1 - at; // up to the end of this page
        if (chunk > Count - done)
            chunk = Count - done;
        done += chunk;
    }
    return done;
}

// Copies Count bytes (already checked accessible by AccessibleLength) from Address, a page at a time. The network DPC runs at dispatch level, so no title
// thread runs while it copies: a page it found present cannot go away under it.
void CopyAccessible(ULONG Address, uint8_t *Out, ULONG Count) {
    for (ULONG done = 0; done < Count;) {
        ULONG at = Address + done;
        ULONG chunk = (at | (PAGE - 1)) + 1 - at;
        if (chunk > Count - done)
            chunk = Count - done;
        memcpy(Out + done, (const void *)at, chunk);
        done += chunk;
    }
}

// Whether the processor may write the page at Address: present and writable at both page-table levels (a large page in the directory itself). A write to
// anything else would fault or, with CR0.WP off, change a read-only page.
bool IsWritablePage(ULONG Address) {
    ULONG pde = *(const volatile ULONG *)(PAGE_DIRECTORY + (Address >> 22) * 4);
    if ((pde & (PTE_PRESENT | PTE_WRITE)) != (PTE_PRESENT | PTE_WRITE))
        return false;
    if (pde & PTE_LARGE)
        return true;
    ULONG pte = *(const volatile ULONG *)(PAGE_TABLES + (Address >> 12) * 4);
    return (pte & (PTE_PRESENT | PTE_WRITE)) == (PTE_PRESENT | PTE_WRITE);
}

// Copies the query's argument text into Text (NUL-terminated); false when it is longer than Text holds.
bool CopyArguments(const uint8_t *Arguments, uint32_t Length, char *Text, ULONG Size) {
    if (Length >= Size)
        return false;
    memcpy(Text, Arguments, Length);
    Text[Length] = 0;
    return true;
}

// A hex word: optional 0x, at most 8 digits, the whole token. False when it is not one.
bool ParseHexWord(const char *&Text, ULONG &Value, char *Word, ULONG Size) {
    if (!TakeWord(Text, Word, Size))
        return false;
    const char *p = Word;
    return ParseHex(p, Value) && *p == 0;
}

uint32_t Error(uint8_t *Out, uint32_t Size, const char *Text) {
    int n = snprintf((char *)Out, Size, "%s", Text);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

constexpr char MEM_USAGE[] = "OXOS-MEM error usage: OXOS-MEM? ADDRESS LENGTH";
constexpr char MEM_LENGTH[] = "OXOS-MEM error length 1-1400";
constexpr char MEMW_USAGE[] = "OXOS-MEMW error usage: OXOS-MEMW ADDRESS VALUE";
constexpr char MEMW_ADDRESS[] = "OXOS-MEMW error not an aligned writable word below 0x80000000";

// "OXOS-MEM? ADDRESS LENGTH"
uint32_t AnswerMem(const uint8_t *Arguments, uint32_t Length, uint8_t *Out, uint32_t Size) {
    char text[TEXT_MAX], word[16], junk[4];
    if (!CopyArguments(Arguments, Length, text, sizeof(text))) {
        return Error(Out, Size, MEM_USAGE);
    }
    const char *at = text;
    ULONG address = 0, count = 0;
    if (!ParseHexWord(at, address, word, sizeof(word)) || !TakeWord(at, word, sizeof(word)))
        return Error(Out, Size, MEM_USAGE);
    if (!ParseNumber(word, count) || count < 1 || count > MAX_READ)
        return Error(Out, Size, MEM_LENGTH);
    if (TakeWord(at, junk, sizeof(junk)))
        return Error(Out, Size, MEM_USAGE);
    ULONG done = AccessibleLength(address, count);
    ULONG low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    char header[64];
    int headerLength = snprintf(header, sizeof(header), "OXOS-MEM at=%08lx len=%lu tsc=%08lx%08lx\n", address, done, high, low);
    if (headerLength <= 0 || (uint32_t)headerLength >= Size)
        return 0;
    if (done > Size - (uint32_t)headerLength) { // defensive: a smaller reply buffer than the datagram
        done = Size - (uint32_t)headerLength;
        headerLength = snprintf(header, sizeof(header), "OXOS-MEM at=%08lx len=%lu tsc=%08lx%08lx\n", address, done, high, low);
    }
    memcpy(Out, header, (uint32_t)headerLength);
    CopyAccessible(address, Out + headerLength, done);
    return (uint32_t)headerLength + done;
}

// "OXOS-MEMW ADDRESS VALUE": one aligned word below 0x80000000, on a present, writable page, with interrupts off.
uint32_t AnswerMemw(const uint8_t *Arguments, uint32_t Length, uint8_t *Out, uint32_t Size) {
    char text[TEXT_MAX], word[16], junk[4];
    if (!CopyArguments(Arguments, Length, text, sizeof(text)))
        return Error(Out, Size, MEMW_USAGE);
    const char *at = text;
    ULONG address = 0, value = 0;
    if (!ParseHexWord(at, address, word, sizeof(word)) || !ParseHexWord(at, value, word, sizeof(word)) || TakeWord(at, junk, sizeof(junk)))
        return Error(Out, Size, MEMW_USAGE);
    if ((address & 3) || address >= TITLE_SPACE_END || !oxos::gdb_stub::IsAccessible(address) || !IsWritablePage(address))
        return Error(Out, Size, MEMW_ADDRESS);
    ULONG flags = DisableInterrupts();
    volatile ULONG *wordAt = (volatile ULONG *)address;
    ULONG old = *wordAt;
    *wordAt = value;
    ULONG now = *wordAt;
    RestoreInterrupts(flags);
    int n = snprintf((char *)Out, Size, "OXOS-MEMW at=%08lx old=%08lx new=%08lx", address, old, now);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

} // namespace

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (Length >= MEM_QUERY_LENGTH && !memcmp(Query, MEM_QUERY, MEM_QUERY_LENGTH) &&
        (Length == MEM_QUERY_LENGTH || Query[MEM_QUERY_LENGTH] == ' '))
        return AnswerMem(Query + MEM_QUERY_LENGTH, Length - MEM_QUERY_LENGTH, Out, Size);
    if (Length >= MEMW_QUERY_LENGTH && !memcmp(Query, MEMW_QUERY, MEMW_QUERY_LENGTH) &&
        (Length == MEMW_QUERY_LENGTH || Query[MEMW_QUERY_LENGTH] == ' '))
        return AnswerMemw(Query + MEMW_QUERY_LENGTH, Length - MEMW_QUERY_LENGTH, Out, Size);
    return 0;
}

} // namespace memory_read
