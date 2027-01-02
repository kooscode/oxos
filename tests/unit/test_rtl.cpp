// Run-time library: memory, strings and conversions, formatting, time, critical sections and read/write locks, interlocked operations, integer conversions.
#include "kernel_test.h"
#include <objects/objects.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

#include <runtime/runtime.h>

// --- Memory

TEST(RtlMemory, FillCompareMove) {
    uint8_t a[64], b[64];
    RtlFillMemory(a, sizeof(a), 0x5A);
    RtlFillMemory(b, sizeof(b), 0x5A);
    EXPECT_EQ(RtlCompareMemory(a, b, 64), 64u);
    b[17] = 0;
    EXPECT_EQ(RtlCompareMemory(a, b, 64), 17u);
    RtlZeroMemory(a, 10);
    EXPECT_EQ(a[9], 0);
    EXPECT_EQ(a[10], 0x5A);
    for (int i = 0; i < 64; i++)
        a[i] = (uint8_t)i;
    RtlMoveMemory(a + 4, a, 32); // overlapping, destination above: backwards copy
    for (int i = 0; i < 32; i++)
        ASSERT_EQ(a[4 + i], i) << i;
    for (int i = 0; i < 64; i++)
        a[i] = (uint8_t)i;
    RtlMoveMemory(a, a + 4, 32); // overlapping, destination below
    for (int i = 0; i < 32; i++)
        ASSERT_EQ(a[i], i + 4) << i;
    ULONG w[8];
    RtlFillMemoryUlong(w, sizeof(w), 0xDEADBEEF);
    EXPECT_EQ(RtlCompareMemoryUlong(w, sizeof(w), 0xDEADBEEF), sizeof(w));
    w[3] = 0;
    EXPECT_EQ(RtlCompareMemoryUlong(w, sizeof(w), 0xDEADBEEF), 12u);
}

// RtlCompareMemory's count of equal bytes: the first difference at every place, at every alignment, and one past the end not looked at.
TEST(RtlMemory, CompareCount) {
    alignas(4) uint8_t a[32], b[32];
    for (size_t first = 0; first < 4; first++) {
        for (size_t second = 0; second < 4; second++) {
            for (size_t length = 0; length <= 20; length++) {
                for (size_t same = 0; same <= length; same++) {
                    memset(a, 0x7F, sizeof(a));
                    memset(b, 0x7F, sizeof(b));
                    b[second + same] = 0xFF;
                    b[second + same + 2] = 0; // a later one does not count
                    ASSERT_EQ(RtlCompareMemory(a + first, b + second, length), same) << first << ", " << second << ", " << length;
                }
            }
        }
    }
}

// --- Strings

// ANSI strings: compare, copy, upper-case, append.
TEST(RtlString, AnsiStrings) {
    ANSI_STRING a, b;
    RtlInitAnsiString(&a, "Hello");
    RtlInitAnsiString(&b, "hello");
    EXPECT_EQ(a.Length, 5);
    EXPECT_EQ(a.MaximumLength, 6);
    EXPECT_FALSE(RtlEqualString(&a, &b, FALSE));
    EXPECT_TRUE(RtlEqualString(&a, &b, TRUE));
    EXPECT_LT(RtlCompareString(&a, &b, FALSE), 0);
    EXPECT_EQ(RtlCompareString(&a, &b, TRUE), 0);
    ANSI_STRING shorter;
    RtlInitAnsiString(&shorter, "Hell");
    EXPECT_GT(RtlCompareString(&a, &shorter, FALSE), 0);
    RtlInitAnsiString(&a, nullptr);
    EXPECT_EQ(a.Length, 0);
    EXPECT_EQ(a.Buffer, nullptr);
    char buf[8];
    ANSI_STRING dst = {0, sizeof(buf), buf}, src;
    RtlInitAnsiString(&src, "abcdefghij");
    RtlCopyString(&dst, &src);
    EXPECT_EQ(dst.Length, 8) << "truncated to the destination";
    EXPECT_EQ(std::string(buf, 8), "abcdefgh");
    RtlInitAnsiString(&src, "mIxEd");
    RtlUpperString(&dst, &src);
    EXPECT_EQ(std::string(dst.Buffer, dst.Length), "MIXED");
    char big[16] = "ab";
    STRING s = {2, sizeof(big), big}, more;
    RtlInitAnsiString(&more, "cdef");
    EXPECT_EQ(RtlAppendStringToString(&s, &more), STATUS_SUCCESS);
    EXPECT_EQ(std::string(s.Buffer, s.Length), "abcdef");
    STRING tiny = {2, 3, big};
    EXPECT_NE(RtlAppendStringToString(&tiny, &more), STATUS_SUCCESS) << "too small";
    EXPECT_EQ(RtlUpperChar('a'), 'A');
    EXPECT_EQ(RtlUpperChar('Z'), 'Z');
    EXPECT_EQ(RtlLowerChar('Q'), 'q');
    EXPECT_EQ(RtlUpperChar('1'), '1');
}

TEST(RtlString, UnicodeConversionsRoundTrip) {
    ANSI_STRING a;
    RtlInitAnsiString(&a, "Xbox 1.0");
    UNICODE_STRING u;
    ASSERT_EQ(RtlAnsiStringToUnicodeString(&u, &a, TRUE), STATUS_SUCCESS);
    EXPECT_EQ(u.Length, 16);
    EXPECT_EQ(u.Buffer[0], L'X');
    UNICODE_STRING up;
    ASSERT_EQ(RtlUpcaseUnicodeString(&up, &u, TRUE), STATUS_SUCCESS);
    EXPECT_EQ(up.Buffer[1], L'B');
    EXPECT_TRUE(RtlEqualUnicodeString(&u, &up, TRUE));
    EXPECT_FALSE(RtlEqualUnicodeString(&u, &up, FALSE));
    EXPECT_NE(RtlCompareUnicodeString(&u, &up, FALSE), 0);
    EXPECT_EQ(RtlCompareUnicodeString(&u, &up, TRUE), 0);
    ANSI_STRING back;
    ASSERT_EQ(RtlUnicodeStringToAnsiString(&back, &up, TRUE), STATUS_SUCCESS);
    EXPECT_EQ(std::string(back.Buffer, back.Length), "XBOX 1.0");
    RtlFreeAnsiString(&back);
    RtlFreeUnicodeString(&up);
    RtlFreeUnicodeString(&u);
    EXPECT_EQ(u.Buffer, nullptr);
    EXPECT_EQ(RtlUpcaseUnicodeChar(L'q'), L'Q');
    EXPECT_EQ(RtlDowncaseUnicodeChar(L'Q'), L'q');
    UNICODE_STRING c;
    const WCHAR name[] = {'a', 'b', 0};
    ASSERT_TRUE(RtlCreateUnicodeString(&c, name));
    EXPECT_EQ(c.Length, 4);
    WCHAR room[8] = {};
    UNICODE_STRING d = {0, sizeof(room), room};
    EXPECT_EQ(RtlAppendUnicodeToString(&d, name), STATUS_SUCCESS);
    EXPECT_EQ(d.Length, 4);
    RtlFreeUnicodeString(&c);
    WCHAR w[4];
    ULONG n = 0;
    EXPECT_EQ(RtlMultiByteToUnicodeN(w, sizeof(w), &n, "abcdef", 6), STATUS_SUCCESS);
    EXPECT_EQ(n, sizeof(w)) << "limited by the output";
    char m[8];
    EXPECT_EQ(RtlUnicodeToMultiByteN(m, sizeof(m), &n, w, sizeof(w)), STATUS_SUCCESS);
    EXPECT_EQ(n, 4u);
    EXPECT_EQ(std::string(m, 4), "abcd");
}

TEST(RtlString, IntegerConversions) {
    ULONG v = 0;
    EXPECT_EQ(RtlCharToInteger("  1234", 10, &v), STATUS_SUCCESS);
    EXPECT_EQ(v, 1234u);
    EXPECT_EQ(RtlCharToInteger("0x1F", 0, &v), STATUS_SUCCESS);
    EXPECT_EQ(v, 0x1Fu);
    EXPECT_EQ(RtlCharToInteger("-5", 10, &v), STATUS_SUCCESS);
    EXPECT_EQ(v, (ULONG)-5);
    EXPECT_EQ(RtlCharToInteger("101", 2, &v), STATUS_SUCCESS);
    EXPECT_EQ(v, 5u);
    EXPECT_NE(RtlCharToInteger("1", 7, &v), STATUS_SUCCESS) << "bad base";
    char out[16];
    EXPECT_EQ(RtlIntegerToChar(255, 16, sizeof(out), out), STATUS_SUCCESS);
    EXPECT_STREQ(out, "FF");
    EXPECT_EQ(RtlIntegerToChar(1000, 10, sizeof(out), out), STATUS_SUCCESS);
    EXPECT_STREQ(out, "1000");
    EXPECT_NE(RtlIntegerToChar(1000, 10, 2, out), STATUS_SUCCESS) << "too small";
}

// --- Formatting: the standard conversions match the C library; truncation follows _snprintf.

// Matches the C library for the standard conversions.
TEST(RtlFormat, StandardConversions) {
    struct Case {
        const char *format;
        unsigned long a;
    } cases[] = {{"%d", 42},        {"%d", (unsigned long)-42}, {"%5d|", 7},     {"%-5d|", 7},     {"%05d", 7},
                 {"%+d", 3},        {"% d", 3},                 {"%u", 4000000000ul}, {"%x", 0xBEEF}, {"%X", 0xBEEF},
                 {"%08lx", 0x1234}, {"%#x", 255},               {"%o", 8},       {"%#o", 8},       {"%.3d", 5},
                 {"%c", 'Q'},       {"%%%d", 1},                {"%10.4x|", 0xA}, {"%lu", 17},     {"%i", 9}};
    for (auto &c : cases) {
        char mine[64], theirs[64];
        int n1 = RtlSnprintf(mine, sizeof(mine), c.format, c.a);
        int n2 = snprintf(theirs, sizeof(theirs), c.format, c.a);
        EXPECT_STREQ(mine, theirs) << c.format;
        EXPECT_EQ(n1, n2) << c.format;
    }
    char mine[64], theirs[64];
    RtlSnprintf(mine, sizeof(mine), "[%s|%-6s|%6s|%.2s|%.*s]", "abc", "ab", "ab", "abcdef", 3, "xyzzy");
    snprintf(theirs, sizeof(theirs), "[%s|%-6s|%6s|%.2s|%.*s]", "abc", "ab", "ab", "abcdef", 3, "xyzzy");
    EXPECT_STREQ(mine, theirs);
    RtlSnprintf(mine, sizeof(mine), "%lld %llx", -5LL, 0x123456789ABCLL);
    snprintf(theirs, sizeof(theirs), "%lld %llx", -5LL, 0x123456789ABCLL);
    EXPECT_STREQ(mine, theirs);
}

// The 8-bit case mappings are Latin-1's, as the stock kernel's are (the conformance title's rtl.case.upper_char_sweep and lower_char_sweep: 57 and 56
// bytes change): the letters a-z and the accented ones 0xE0-0xFE but the division sign 0xF7 go up by 0x20 less; 0xFF, whose capital no byte holds,
// becomes '?'; A-Z and 0xC0-0xDE but the multiplication sign 0xD7 go down.
TEST(RtlStrings, Latin1Case) {
    ULONG up = 0, down = 0;
    for (ULONG c = 0; c < 256; c++) {
        UCHAR upper = (UCHAR)RtlUpperChar((CHAR)c), lower = (UCHAR)RtlLowerChar((CHAR)c);
        bool small = (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7);
        bool capital = (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7);
        EXPECT_EQ(upper, c == 0xFF ? (ULONG)'?' : small ? c - 0x20 : c) << c;
        EXPECT_EQ(lower, capital ? c + 0x20 : c) << c;
        up += upper != c;
        down += lower != c;
    }
    EXPECT_EQ(up, 57u);
    EXPECT_EQ(down, 56u);
}

// The stock kernel's answers to the conformance title's rtl.compare.strings and rtl.string_append_and_copy.
TEST(RtlStrings, Latin1Folding) {
    struct PAIR {
        const char *First, *Second;
        BOOLEAN IgnoreCase;
        LONG Compare;
        BOOLEAN Equal;
    };
    const PAIR pairs[] = {
        {"abc", "ABC", FALSE, 0x20, FALSE}, {"abc", "ABC", TRUE, 0, TRUE},    {"\xE9", "\xC9", FALSE, 0x20, FALSE}, {"\xE9", "\xC9", TRUE, 0, TRUE},
        {"\xE0", "\xC0", TRUE, 0, TRUE},    {"\xF7", "\xD7", TRUE, 0x20, FALSE}, {"\xFF", "?", TRUE, 0, TRUE},         {"\xFF", "Y", TRUE, -26, FALSE},
        {"a", "ab", TRUE, -1, FALSE},       {"", "", TRUE, 0, TRUE},          {"\x80", "\x7F", FALSE, 1, FALSE},    {"abd", "ABC", TRUE, 1, FALSE},
    };
    for (const PAIR &pair : pairs) {
        STRING first, second;
        RtlInitAnsiString(&first, pair.First);
        RtlInitAnsiString(&second, pair.Second);
        EXPECT_EQ(RtlCompareString(&first, &second, pair.IgnoreCase), pair.Compare) << pair.First << " / " << pair.Second;
        EXPECT_EQ(RtlEqualString(&first, &second, pair.IgnoreCase), pair.Equal) << pair.First << " / " << pair.Second;
    }
    char text[] = "a\xE9z\xFF", upper[8] = {};
    STRING source, destination = {0, sizeof(upper), upper};
    RtlInitAnsiString(&source, text);
    RtlUpperString(&destination, &source);
    EXPECT_EQ(std::string(upper, 4), "A\xC9Z?");
}

// RtlCompareUnicodeString and RtlEqualUnicodeString ignoring case fold as RtlUpcaseUnicodeChar does, and a string against a longer one that starts
// with it compares as the difference of their lengths in bytes (the stock kernel's answers to rtl.compare.unicode_strings, for the letters OXOS's
// case mapping has).
TEST(RtlStrings, UnicodeCompares) {
    struct PAIR {
        const WCHAR First[4], Second[4];
        BOOLEAN IgnoreCase;
        LONG Compare;
        BOOLEAN Equal;
    };
    const PAIR pairs[] = {
        {{'a', 'b', 'c'}, {'A', 'B', 'C'}, FALSE, 0x20, FALSE}, {{'a', 'b', 'c'}, {'A', 'B', 'C'}, TRUE, 0, TRUE}, {{0xE9}, {0xC9}, TRUE, 0, TRUE},
        {{0xF7}, {0xD7}, TRUE, 0x20, FALSE},                    {{0xFF}, {0x178}, TRUE, 0, TRUE},                  {{0xFFFF}, {0x0001}, FALSE, 0xFFFE, FALSE},
        {{'a'}, {'a', 'b'}, TRUE, -2, FALSE},                   {{'a', 'b', 'd'}, {'A', 'B', 'C'}, TRUE, 1, FALSE},
    };
    for (const PAIR &pair : pairs) {
        UNICODE_STRING first, second;
        RtlInitUnicodeString(&first, pair.First);
        RtlInitUnicodeString(&second, pair.Second);
        EXPECT_EQ(RtlCompareUnicodeString(&first, &second, pair.IgnoreCase), pair.Compare) << std::hex << pair.First[0] << " / " << pair.Second[0];
        EXPECT_EQ(RtlEqualUnicodeString(&first, &second, pair.IgnoreCase), pair.Equal) << std::hex << pair.First[0] << " / " << pair.Second[0];
    }
}

// The stock kernel's answers to the conformance title's rtl.string_conversions, for "abcd" into the caller's buffer: the wide text needs room for
// its terminator too, and Length is set to the whole text's even when it does not fit; the 8-bit text is cut to one less than the room, with
// STATUS_BUFFER_OVERFLOW; the case conversions into too little room are STATUS_BUFFER_OVERFLOW.
TEST(RtlStrings, ConversionsTooLittleRoom) {
    constexpr NTSTATUS OVERFLOWED = (NTSTATUS)0x80000005;
    char text[] = "abcd";
    const WCHAR wideText[] = {'a', 'b', 'c', 'd', 0};
    STRING narrow;
    UNICODE_STRING wide;
    RtlInitAnsiString(&narrow, text);
    RtlInitUnicodeString(&wide, wideText);
    struct CASE {
        USHORT Room;
        NTSTATUS Status;
        USHORT Length;
    };
    for (const CASE &c : {CASE{4, OVERFLOWED, 8}, CASE{8, OVERFLOWED, 8}, CASE{10, STATUS_SUCCESS, 8}}) {
        WCHAR characters[8];
        memset(characters, 0xAA, sizeof(characters));
        UNICODE_STRING destination = {0, c.Room, characters};
        EXPECT_EQ(RtlAnsiStringToUnicodeString(&destination, &narrow, FALSE), c.Status) << c.Room;
        EXPECT_EQ(destination.Length, c.Length) << c.Room;
        EXPECT_EQ(characters[4], c.Status == STATUS_SUCCESS ? 0 : 0xAAAA) << c.Room;
    }
    for (const CASE &c : {CASE{2, OVERFLOWED, 1}, CASE{4, OVERFLOWED, 3}, CASE{5, STATUS_SUCCESS, 4}}) {
        char bytes[8];
        memset(bytes, 0xAA, sizeof(bytes));
        STRING destination = {0, c.Room, bytes};
        EXPECT_EQ(RtlUnicodeStringToAnsiString(&destination, &wide, FALSE), c.Status) << c.Room;
        EXPECT_EQ(destination.Length, c.Length) << c.Room;
        EXPECT_EQ(std::string(bytes, c.Length), std::string("abcd", c.Length)) << c.Room;
        EXPECT_EQ(bytes[c.Length], 0) << c.Room << ": the cut text ends in 0";
    }
    WCHAR characters[8];
    UNICODE_STRING destination = {0, 4, characters};
    EXPECT_EQ(RtlUpcaseUnicodeString(&destination, &wide, FALSE), OVERFLOWED);
    EXPECT_EQ(destination.Length, 0);
    EXPECT_EQ(RtlDowncaseUnicodeString(&destination, &wide, FALSE), OVERFLOWED);
}

// The stock kernel's answers to the conformance title's rtl.integer_to_char and rtl.unicode_integers: a negative length is that much room with no 0
// after the digits; a wide text that does not fit leaves Length at the whole text's.
TEST(RtlStrings, IntegerConversions) {
    char digits[8];
    memset(digits, 0xAA, sizeof(digits));
    EXPECT_EQ(RtlIntegerToChar(255, 16, -2, digits), STATUS_SUCCESS);
    EXPECT_EQ(std::string(digits, 2), "FF");
    EXPECT_EQ((UCHAR)digits[2], 0xAA) << "no terminator asked for";
    EXPECT_EQ(RtlIntegerToChar(255, 16, -1, digits), (NTSTATUS)0x80000005) << "more digits than the room";
    EXPECT_EQ(RtlIntegerToChar(255, 16, 3, digits), STATUS_SUCCESS);
    EXPECT_STREQ(digits, "FF");
    for (USHORT room : {4, 8}) {
        WCHAR characters[8];
        UNICODE_STRING text = {0, room, characters};
        EXPECT_EQ(RtlIntegerToUnicodeString(1234, 10, &text), (NTSTATUS)0x80000005) << room;
        EXPECT_EQ(text.Length, 8) << room;
    }
}

// U+00FF's capital is U+0178, which no byte holds: upcased into 8-bit text it is '?' (the conformance title's rtl.conversions.to_multibyte).
TEST(RtlStrings, UpcaseYDiaeresis) {
    EXPECT_EQ(RtlUpcaseUnicodeChar(0x00FF), 0x0178);
    EXPECT_EQ(RtlDowncaseUnicodeChar(0x0178), 0x00FF);
    const WCHAR wide[] = {'a', 0x00E9, 0x0101, 0x00FF};
    char bytes[8];
    ULONG length = 0;
    memset(bytes, 0xAA, sizeof(bytes));
    EXPECT_EQ(RtlUpcaseUnicodeToMultiByteN(bytes, 8, &length, (PWSTR)wide, 8), STATUS_SUCCESS);
    EXPECT_EQ(length, 4u);
    EXPECT_EQ(std::string(bytes, 4), "A\xC9??");
}

// What the stock kernel printed for the conformance title's format checks (rtl.format.strings, .integers, .floats, .unknown_conversions,
// .truncation), where OXOS printed something else.
TEST(RtlFormat, StockFormats) {
    char text[64];
    auto print = [&](const char *format, auto... arguments) {
        memset(text, 0, sizeof(text));
        int length = RtlSprintf(text, format, arguments...);
        EXPECT_EQ(length, (int)strlen(text)) << format;
        return std::string(text);
    };
    // h is the 8-bit string or character whatever the conversion's letter; w and l are the wide one; S and C alone are wide.
    EXPECT_EQ(print("[%hs]", "abc"), "[abc]");
    EXPECT_EQ(print("[%s]", "abc"), "[abc]");
    const WCHAR wide[] = {'a', 'b', 'c', 0}; // the kernel's 16-bit characters (the host's L"" literals are 32-bit)
    EXPECT_EQ(print("[%ws|%ls|%S]", wide, wide, wide), "[abc|abc|abc]");
    EXPECT_EQ(print("[%hS]", "abc"), "[abc]");
    EXPECT_EQ(print("[%c%hc%wc]", 'x', 'y', (int)L'z'), "[xyz]");
    // A second h is still a short; I alone is an int.
    EXPECT_EQ(print("%hhd|%d", 0x1234, 7), "4660|7");
    EXPECT_EQ(print("%Id|%Iu|%d", 5, 6, 7), "5|6|7");
    EXPECT_EQ(print("%I64d|%d", 0x123456789ABLL, 7), "1250999896491|7");
    // The alternate form gives 0 no prefix.
    EXPECT_EQ(print("%#x|%#X|%#o|%#x", 255, 255, 8, 0), "0xff|0XFF|010|0");
    // No floating point in the kernel: the conversion prints nothing and takes its 8 bytes.
    EXPECT_EQ(print("%f|%d", 1.5, 7), "|7");
    EXPECT_EQ(print("%e|%d", 1.5, 7), "|7");
    EXPECT_EQ(print("%g|%d", 1.5, 7), "|7");
    EXPECT_EQ(print("%.2f|%d", 2.25, 7), "|7");
    // A letter that is no conversion prints itself and takes nothing.
    EXPECT_EQ(print("%q|%d", 1, 2), "q|1");
    EXPECT_EQ(print("%lq|%d", 5, 6), "q|5");
}

// RtlSnprintf into room for exactly the text returns its length and writes no 0 after it; -1 only when the text does not fit.
TEST(RtlFormat, SnprintfExactFit) {
    char text[16];
    memset(text, 0xAA, sizeof(text));
    EXPECT_EQ(RtlSnprintf(text, 8, "%s", "abcdefgh"), 8);
    EXPECT_EQ(memcmp(text, "abcdefgh", 8), 0);
    EXPECT_EQ((UCHAR)text[8], 0xAA) << "no terminator";
    memset(text, 0xAA, sizeof(text));
    EXPECT_EQ(RtlSnprintf(text, 9, "%s", "abcdefgh"), 8);
    EXPECT_EQ(text[8], 0);
    memset(text, 0xAA, sizeof(text));
    EXPECT_EQ(RtlSnprintf(text, 4, "%s", "abcdefgh"), -1);
    EXPECT_EQ(memcmp(text, "abcd", 4), 0);
    EXPECT_EQ((UCHAR)text[4], 0xAA);
    EXPECT_EQ(RtlSnprintf(text, 0, "%s", "abcdefgh"), -1);
}

// Truncation as _snprintf reports it, and the conversions outside the C standard.
TEST(RtlFormat, TruncationAndExtensions) {
    char buf[8];
    memset(buf, '#', sizeof(buf));
    EXPECT_EQ(RtlSnprintf(buf, 4, "%s", "abcdef"), -1) << "_snprintf: -1 when truncated";
    EXPECT_EQ(std::string(buf, 4), "abcd") << "no terminator written when full";
    EXPECT_EQ(RtlSnprintf(buf, sizeof(buf), "%s", "abc"), 3);
    EXPECT_STREQ(buf, "abc");
    char big[64];
    EXPECT_EQ(RtlSprintf(big, "%s=%d", "x", 5), 3);
    EXPECT_STREQ(big, "x=5");
    const WCHAR wide[] = {'w', 'i', 'd', 'e', 0};
    RtlSnprintf(big, sizeof(big), "%S|%C", wide, (WCHAR)'Z');
    EXPECT_STREQ(big, "wide|Z");
    ANSI_STRING as;
    RtlInitAnsiString(&as, "counted");
    RtlSnprintf(big, sizeof(big), "%Z", &as);
    EXPECT_STREQ(big, "counted");
    RtlSnprintf(big, sizeof(big), "%s", (const char *)nullptr);
    EXPECT_STREQ(big, "(null)");
    int count = 0;
    RtlSnprintf(big, sizeof(big), "abc%n", &count);
    EXPECT_EQ(count, 3);
}

// --- Time

// Time fields round-trip and are validated.
TEST(RtlTime, TimeFields) {
    TIME_FIELDS f = {2026, 10, 23, 4, 5, 6, 789, 0};
    LARGE_INTEGER t;
    ASSERT_TRUE(RtlTimeFieldsToTime(&f, &t));
    TIME_FIELDS g = {};
    RtlTimeToTimeFields(&t, &g);
    EXPECT_EQ(g.Year, 2026);
    EXPECT_EQ(g.Month, 10);
    EXPECT_EQ(g.Day, 23);
    EXPECT_EQ(g.Hour, 4);
    EXPECT_EQ(g.Minute, 5);
    EXPECT_EQ(g.Second, 6);
    EXPECT_EQ(g.Milliseconds, 789);
    EXPECT_EQ(g.Weekday, 5) << "a Friday";
    TIME_FIELDS epoch = {1601, 1, 1, 0, 0, 0, 0, 0};
    ASSERT_TRUE(RtlTimeFieldsToTime(&epoch, &t));
    EXPECT_EQ(t.QuadPart, 0);
    TIME_FIELDS leap = {2024, 2, 29, 0, 0, 0, 0, 0}, notLeap = {2023, 2, 29, 0, 0, 0, 0, 0},
                century = {1900, 2, 29, 0, 0, 0, 0, 0}, y2k = {2000, 2, 29, 0, 0, 0, 0, 0},
                badMonth = {2024, 13, 1, 0, 0, 0, 0, 0}, badHour = {2024, 1, 1, 24, 0, 0, 0, 0};
    EXPECT_TRUE(RtlTimeFieldsToTime(&leap, &t));
    EXPECT_FALSE(RtlTimeFieldsToTime(&notLeap, &t));
    EXPECT_FALSE(RtlTimeFieldsToTime(&century, &t));
    EXPECT_TRUE(RtlTimeFieldsToTime(&y2k, &t));
    EXPECT_FALSE(RtlTimeFieldsToTime(&badMonth, &t));
    EXPECT_FALSE(RtlTimeFieldsToTime(&badHour, &t));
    // Every day across four years round-trips.
    TIME_FIELDS d = {2023, 1, 1, 12, 0, 0, 0, 0};
    ASSERT_TRUE(RtlTimeFieldsToTime(&d, &t));
    for (int day = 0; day < 4 * 366; day++) {
        LARGE_INTEGER u;
        u.QuadPart = t.QuadPart + (LONGLONG)day * 864000000000LL;
        TIME_FIELDS x;
        RtlTimeToTimeFields(&u, &x);
        LARGE_INTEGER back;
        ASSERT_TRUE(RtlTimeFieldsToTime(&x, &back)) << day;
        ASSERT_EQ(back.QuadPart, u.QuadPart) << day;
    }
}

// --- Critical sections and read/write locks

// A critical section is recursive and excludes other threads.
TEST(RtlSync, CriticalSection) {
    RTL_CRITICAL_SECTION cs;
    RtlInitializeCriticalSection(&cs);
    RtlEnterCriticalSection(&cs);
    RtlEnterCriticalSection(&cs);
    EXPECT_EQ(cs.RecursionCount, 2);
    EXPECT_EQ(cs.OwningThread, KeGetCurrentThread());
    std::atomic<int> state{0};
    PKTHREAD t = Spawn([&] {
        state = 1;
        EXPECT_FALSE(RtlTryEnterCriticalSection(&cs));
        RtlEnterCriticalSection(&cs);
        state = 2;
        RtlLeaveCriticalSection(&cs);
    }, 9);
    EXPECT_EQ(state, 1) << "blocked on the section";
    RtlLeaveCriticalSection(&cs);
    EXPECT_EQ(state, 1) << "still held once";
    RtlLeaveCriticalSection(&cs);
    Join(t);
    EXPECT_EQ(state, 2);
    EXPECT_EQ(cs.LockCount, -1);
    EXPECT_TRUE(RtlTryEnterCriticalSection(&cs));
    EXPECT_TRUE(RtlTryEnterCriticalSection(&cs)) << "recursive try";
    RtlLeaveCriticalSection(&cs);
    RtlLeaveCriticalSection(&cs);
    RtlEnterCriticalSectionAndRegion(&cs);
    EXPECT_LT((LONG)KeGetCurrentThread()->KernelApcDisable, 0);
    RtlLeaveCriticalSectionAndRegion(&cs);
    EXPECT_EQ(KeGetCurrentThread()->KernelApcDisable, 0);
}

// The read-write lock: readers share, writers exclude.
TEST(RtlSync, ReadWriteLock) {
    ERWLOCK l;
    ExInitializeReadWriteLock(&l);
    ExAcquireReadWriteLockShared(&l);
    ExAcquireReadWriteLockShared(&l); // a second reader gets in
    std::atomic<int> writer{0};
    PKTHREAD w = Spawn([&] {
        writer = 1;
        ExAcquireReadWriteLockExclusive(&l);
        writer = 2;
        SleepMs(5);
        ExReleaseReadWriteLock(&l);
    }, 9);
    EXPECT_EQ(writer, 1) << "waits for the readers";
    std::atomic<int> reader{0};
    PKTHREAD r = Spawn([&] {
        ExAcquireReadWriteLockShared(&l); // a writer is waiting: readers queue behind it
        reader = writer.load();
        ExReleaseReadWriteLock(&l);
    }, 9);
    EXPECT_EQ(reader, 0);
    ExReleaseReadWriteLock(&l);
    EXPECT_EQ(writer, 1);
    ExReleaseReadWriteLock(&l); // the last reader leaves: the writer runs
    Join(w);
    Join(r);
    EXPECT_EQ(writer, 2);
    EXPECT_EQ(reader, 2) << "the queued reader ran after the writer";
    EXPECT_EQ(l.LockCount, -1);
}

// --- Interlocked operations, S-lists, arithmetic

// The race the page-fault restart is for (spec/stock/13 "S-lists", spec/stock/14 "Page faults"): this thread's pop reads the header {X, ...}, another thread
// pops X and frees its page before this one reads X's Next. Played here: X's page is freed with the header still on X, so the pop's read of X's Next faults;
// at the restart the other thread's pop is done (the header moves on to Y), and the pop starts over and takes Y.
static SLIST_HEADER RacedList;
static SINGLE_LIST_ENTRY RacedSecond;
static int RacedRestarts;

// An S-list pop starts over when its entry was freed.
TEST(RtlRuntime, SListPopRestart) {
    auto page = (SINGLE_LIST_ENTRY *)MmAllocateSystemMemory(PAGE_SIZE, PAGE_READWRITE);
    ASSERT_NE(page, nullptr);
    RacedList = {};
    RacedRestarts = 0;
    InterlockedPushEntrySList(&RacedList, &RacedSecond);
    InterlockedPushEntrySList(&RacedList, page); // the list: X (in the page), Y; Depth 2, Sequence 2
    MmFreeSystemMemory(page, PAGE_SIZE);         // X's memory is gone, the header still names it
    host::OnSListPopRestart = [] {
        RacedRestarts++;
        RacedList.Next.Next = &RacedSecond; // the other thread's pop of X: Depth - 1, Sequence + 1
        RacedList.Depth = 1;
        RacedList.Sequence = 3;
    };
    ASSERT_TRUE(host::InterruptsEnabled());
    PSINGLE_LIST_ENTRY popped = InterlockedPopEntrySList(&RacedList);
    host::OnSListPopRestart = nullptr;
    EXPECT_EQ(RacedRestarts, 1) << "the read of the freed entry's Next faulted once and the pop started over";
    EXPECT_EQ(popped, &RacedSecond);
    EXPECT_EQ(RacedList.Next.Next, nullptr);
    EXPECT_EQ(RacedList.Depth, 0);
    EXPECT_EQ(RacedList.Sequence, 4);
}

// Only that read, and only with interrupts on (with them off the reference bug-checks 0xA instead), starts a pop over.
TEST(RtlRuntime, SListRestartRange) {
    extern char KiSListPopRead[], KiSListPopRestart[];
    ULONG eip = (ULONG)KiSListPopRead;
    EXPECT_TRUE(KiRestartSListPop(eip, true));
    EXPECT_EQ(eip, (ULONG)KiSListPopRestart);
    eip = (ULONG)KiSListPopRead;
    EXPECT_FALSE(KiRestartSListPop(eip, false));
    EXPECT_EQ(eip, (ULONG)KiSListPopRead);
    eip = (ULONG)KiSListPopRead + 2;
    EXPECT_FALSE(KiRestartSListPop(eip, true));
    EXPECT_EQ(eip, (ULONG)KiSListPopRead + 2);
}

// The S-list functions against spec/stock/13's words, step by step: a model list and the header's second DWORD, which push adds 0x10001 to, pop 0xFFFF, and
// flush clears with the rest. Random pushes, pops and flushes over 64 entries; after each the result, the whole header and the pushed entry's link agree.
TEST(RtlRuntime, SLists) {
    SLIST_HEADER h = {};
    SINGLE_LIST_ENTRY entries[64];
    std::vector<PSINGLE_LIST_ENTRY> model; // the list, first entry last
    uint32_t second = 0;                   // the header's second DWORD: Depth | Sequence << 16
    bool listed[64] = {};
    uint32_t x = 12345;
    for (int step = 0; step < 100000; step++) {
        x = x * 1664525 + 1013904223;
        unsigned op = (x >> 8) % 16, which = (x >> 16) % 64;
        PSINGLE_LIST_ENTRY first = model.empty() ? nullptr : model.back();
        if (op < 8 && !listed[which]) {
            PSINGLE_LIST_ENTRY entry = &entries[which];
            ASSERT_EQ(InterlockedPushEntrySList(&h, entry), first) << "step " << step;
            ASSERT_EQ(entry->Next, first) << "step " << step;
            model.push_back(entry);
            listed[which] = true;
            second += 0x10001;
        } else if (op < 15) {
            ASSERT_EQ(InterlockedPopEntrySList(&h), first) << "step " << step;
            if (first) {
                model.pop_back();
                listed[first - entries] = false;
                second += 0xFFFF;
            }
        } else {
            ASSERT_EQ(InterlockedFlushSList(&h), first) << "step " << step;
            if (first) {
                for (PSINGLE_LIST_ENTRY e : model)
                    listed[e - entries] = false;
                model.clear();
                second = 0;
            }
        }
        ASSERT_EQ(h.Next.Next, model.empty() ? nullptr : model.back()) << "step " << step;
        ASSERT_EQ((uint32_t)(h.Alignment >> 32), second) << "step " << step;
    }
}

TEST(RtlRuntime, InterlockedAndSLists) {
    volatile LONG v = 5;
    EXPECT_EQ(InterlockedIncrement(&v), 6);
    EXPECT_EQ(InterlockedDecrement(&v), 5);
    EXPECT_EQ(InterlockedExchange(&v, 9), 5);
    EXPECT_EQ(InterlockedExchangeAdd(&v, 3), 9);
    EXPECT_EQ(InterlockedCompareExchange(&v, 1, 12), 12);
    EXPECT_EQ(v, 1);
    EXPECT_EQ(InterlockedCompareExchange(&v, 7, 99), 1) << "no exchange";
    EXPECT_EQ(v, 1);
    volatile LONGLONG q = 10;
    LONGLONG x = 20, c = 10;
    EXPECT_EQ(ExInterlockedCompareExchange64(&q, &x, &c), 10);
    EXPECT_EQ(q, 20);
    // S-lists as the reference keeps them (spec/stock/13): push Depth + 1 and Sequence + 1, pop Depth - 1 and Sequence + 1, flush clears the whole header.
    SLIST_HEADER h = {};
    SINGLE_LIST_ENTRY e[3];
    EXPECT_EQ(InterlockedPushEntrySList(&h, &e[0]), nullptr);
    EXPECT_EQ(InterlockedPushEntrySList(&h, &e[1]), &e[0]);
    EXPECT_EQ(e[1].Next, &e[0]);
    InterlockedPushEntrySList(&h, &e[2]);
    EXPECT_EQ(h.Depth, 3);
    EXPECT_EQ(h.Sequence, 3);
    EXPECT_EQ(InterlockedPopEntrySList(&h), &e[2]);
    EXPECT_EQ(h.Next.Next, &e[1]);
    EXPECT_EQ(h.Depth, 2);
    EXPECT_EQ(h.Sequence, 4) << "a pop counts in the sequence too";
    EXPECT_EQ(InterlockedFlushSList(&h), &e[1]);
    EXPECT_EQ(h.Alignment, 0u) << "flush clears Next, Depth and Sequence";
    EXPECT_EQ(InterlockedPopEntrySList(&h), nullptr);
    EXPECT_EQ(InterlockedFlushSList(&h), nullptr);
    EXPECT_EQ(RtlUlongByteSwap(0x11223344), 0x44332211u);
    EXPECT_EQ(RtlUshortByteSwap(0x1122), 0x2211);
    LARGE_INTEGER a;
    a.QuadPart = 0x123456789LL;
    EXPECT_EQ(RtlExtendedIntegerMultiply(a, -3).QuadPart, -3 * 0x123456789LL);
    ULONG rem = 0;
    EXPECT_EQ(RtlExtendedLargeIntegerDivide(a, 1000, &rem).QuadPart, 0x123456789LL / 1000);
    EXPECT_EQ(rem, (ULONG)(0x123456789LL % 1000));
}

TEST(RtlRuntime, StatusToDosError) {
    EXPECT_EQ(RtlNtStatusToDosError(STATUS_SUCCESS), 0u);
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xC0000034), 2u) << "file not found";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xC000003A), 3u) << "path not found";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0x00000103), 997u) << "STATUS_PENDING is ERROR_IO_PENDING";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xC0000022), 5u) << "access denied";
    EXPECT_EQ(RtlNtStatusToDosError(STATUS_TIMEOUT), 317u) << "not in the table: ERROR_MR_MID_NOT_FOUND";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0x8007001F), 31u) << "Win32 warning form: the low word";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xC007001F), 317u) << "0xC007 is not special";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xC0010005), 5u) << "facility 0xC001: the low word";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xD0000034), 2u) << "0xD... looked up as 0xC...";
    EXPECT_EQ(RtlNtStatusToDosError((NTSTATUS)0xE0000001), 0xE0000001u) << "customer code unchanged";
}
