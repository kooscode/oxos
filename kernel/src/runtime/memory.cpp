// The C library's memory functions (c_library.h; the compiler also calls memset and memcpy itself), and the Xbox kernel's Rtl* memory exports for titles.
#include <runtime/runtime.h>

namespace xk::runtime {

extern "C" void *XK_C(memset)(void *dst, int c, size_t n) {
    auto d = (UCHAR *)dst;
    ULONG fill = (ULONG)(UCHAR)c * 0x01010101u;
    size_t dwords = n >> 2;
    size_t tail = n & 3;
    __asm__ volatile("rep stosl\n\tmov %3, %1\n\trep stosb" : "+D"(d), "+c"(dwords) : "a"(fill), "r"(tail) : "memory");
    return dst;
}

extern "C" void *XK_C(memcpy)(void *dst, const void *src, size_t n) {
    void *d = dst;
    size_t dwords = n >> 2;
    size_t tail = n & 3;
    __asm__ volatile("rep movsl\n\tmov %3, %2\n\trep movsb" : "+D"(d), "+S"(src), "+c"(dwords) : "r"(tail) : "memory");
    return dst;
}

extern "C" void *XK_C(memmove)(void *dst, const void *src, size_t n) {
    if (dst <= src || (const UCHAR *)dst >= (const UCHAR *)src + n)
        return XK_C(memcpy)(dst, src, n);
    // Overlapping with dst above src: copy backwards, by dwords when the overlap is at least 4 bytes.
    if (n >= 4 && (size_t)((const UCHAR *)dst - (const UCHAR *)src) >= 4) {
        auto d = (UCHAR *)dst + n - 4;
        auto s = (const UCHAR *)src + n - 4;
        size_t dwords = n >> 2;
        size_t tail = n & 3;
        __asm__ volatile("std\n\trep movsl\n\tadd $3, %0\n\tadd $3, %1\n\tmov %3, %2\n\trep movsb\n\tcld"
                         : "+D"(d), "+S"(s), "+c"(dwords)
                         : "r"(tail)
                         : "memory");
        return dst;
    }
    UCHAR *d = (UCHAR *)dst + n - 1;
    const UCHAR *s = (const UCHAR *)src + n - 1;
    __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(d), "+S"(s), "+c"(n)::"memory");
    return dst;
}

extern "C" int XK_C(memcmp)(const void *a, const void *b, size_t n) {
    auto x = (const UCHAR *)a;
    auto y = (const UCHAR *)b;
    if ((((size_t)x | (size_t)y) & 3) == 0) {
        while (n >= 4) {
            ULONG wx, wy;
            __builtin_memcpy(&wx, x, 4);
            __builtin_memcpy(&wy, y, 4);
            if (wx != wy)
                break;
            x += 4;
            y += 4;
            n -= 4;
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (x[i] != y[i])
            return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

extern "C" void *XK_C(memchr)(const void *Memory, int Value, size_t Count) {
    auto p = (const UCHAR *)Memory;
    UCHAR c = (UCHAR)Value;
    ULONG mask = (ULONG)c * 0x01010101u;
    if (Count >= 4) {
        while (Count && ((size_t)p & 3)) {
            if (*p == c)
                return (void *)p;
            p++;
            Count--;
        }
        while (Count >= 4) {
            ULONG word;
            __builtin_memcpy(&word, p, 4);
            ULONG v = word ^ mask;
            if ((v - 0x01010101u) & ~v & 0x80808080u)
                break;
            p += 4;
            Count -= 4;
        }
    }
    for (size_t i = 0; i < Count; i++) {
        if (p[i] == c)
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
