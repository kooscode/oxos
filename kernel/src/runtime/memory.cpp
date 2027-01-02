// The C library's memory functions (c_library.h; the compiler also calls memset and memcpy itself), and the Xbox kernel's Rtl* memory exports for titles.
#include <runtime/runtime.h>

namespace xk::runtime {

// --- Fills and copies: by dwords, then the last 0-3 bytes. The processor's fast string mode, up to ten times as fast, needs addresses that are multiples of 8,
// so a long fill or copy first goes byte by byte to one.

constexpr ULONG FAST_ALIGNMENT = 8;
constexpr size_t ALIGN_FILL_FROM = 256, ALIGN_COPY_FROM = 64; // bytes: a shorter one loses more on the extra step than it gains

// Each moves its pointers past what it wrote.
static inline void FillBytes(PUCHAR &To, ULONG Pattern, size_t Count) {
    __asm__ volatile("rep stosb" : "+D"(To), "+c"(Count) : "a"(Pattern) : "memory");
}

static inline void FillDwords(PUCHAR &To, ULONG Pattern, size_t Count) {
    __asm__ volatile("rep stosl" : "+D"(To), "+c"(Count) : "a"(Pattern) : "memory");
}

static inline void CopyBytes(PUCHAR &To, const UCHAR *&From, size_t Count) {
    __asm__ volatile("rep movsb" : "+D"(To), "+S"(From), "+c"(Count) : : "memory");
}

static inline void CopyDwords(PUCHAR &To, const UCHAR *&From, size_t Count) {
    __asm__ volatile("rep movsl" : "+D"(To), "+S"(From), "+c"(Count) : : "memory");
}

extern "C" void *XK_C(memset)(void *dst, int c, size_t n) {
    auto to = (PUCHAR)dst;
    ULONG pattern = (UCHAR)c * 0x01010101u;
    if (n >= ALIGN_FILL_FROM && (ULONG)to % FAST_ALIGNMENT) {
        size_t head = -(ULONG)to % FAST_ALIGNMENT;
        FillBytes(to, pattern, head);
        n -= head;
    }
    FillDwords(to, pattern, n / 4);
    if (n % 4)
        FillBytes(to, pattern, n % 4);
    return dst;
}

extern "C" [[gnu::noinline]] void *XK_C(memcpy)(void *dst, const void *src, size_t n) { // not a second time inside memmove
    auto to = (PUCHAR)dst;
    auto from = (const UCHAR *)src;
    if (n >= ALIGN_COPY_FROM && ((ULONG)to - (ULONG)from) % FAST_ALIGNMENT == 0 && (ULONG)to % FAST_ALIGNMENT) { // one step aligns both
        size_t head = -(ULONG)to % FAST_ALIGNMENT;
        CopyBytes(to, from, head);
        n -= head;
    }
    CopyDwords(to, from, n / 4);
    if (n % 4)
        CopyBytes(to, from, n % 4);
    return dst;
}

extern "C" void *XK_C(memmove)(void *dst, const void *src, size_t n) {
    if (dst <= src || (const UCHAR *)dst >= (const UCHAR *)src + n)
        return XK_C(memcpy)(dst, src, n);
    // Overlapping with dst above src: backwards, the last dword first. Each dword is read before it is written and those still to come lie below it, so any
    // distance will do.
    auto to = (PUCHAR)dst + n - 4;
    auto from = (const UCHAR *)src + n - 4;
    size_t count = n / 4;
    __asm__ volatile("std\n\trep movsl\n\tcld" : "+D"(to), "+S"(from), "+c"(count) : : "memory");
    count = n % 4;
    if (count) {
        to += 3;
        from += 3;
        __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(to), "+S"(from), "+c"(count) : : "memory");
    }
    return dst;
}

// --- Compares and searches

extern "C" int XK_C(memcmp)(const void *a, const void *b, size_t n) {
    auto x = (const UCHAR *)a;
    auto y = (const UCHAR *)b;
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

extern "C" void *XK_C(memchr)(const void *Memory, int Value, size_t Count) {
    auto p = (const UCHAR *)Memory;
    for (size_t i = 0; i < Count; i++) {
        if (p[i] == (UCHAR)Value)
            return (void *)(p + i);
    }
    return nullptr;
}

// --- The Xbox kernel's, for titles

XBAPI void NTAPI RtlZeroMemory(PVOID Destination, SIZE_T Length) {
    XK_C(memset)(Destination, 0, Length);
}

XBAPI void NTAPI RtlFillMemory(PVOID Destination, ULONG Length, UCHAR Fill) {
    XK_C(memset)(Destination, Fill, Length);
}

XBAPI void NTAPI RtlMoveMemory(PVOID Destination, const VOID *Source, SIZE_T Length) {
    XK_C(memmove)(Destination, Source, Length);
}

} // namespace xk::runtime
