// The kernel's C library (kernel/src/runtime/c_library.h), as OXOS's own code and kernel extensions use it. On the host the kernel's versions are named
// Xk_strlen, ... (the C library's own keep their names); each is checked against what the standard says.
#include "kernel_test.h"

#include <runtime/runtime.h>

#include <climits>
#include <cstring>

// --- Strings

TEST(CLibrary, LengthAndCompare) {
    EXPECT_EQ(Xk_strlen(""), 0u);
    EXPECT_EQ(Xk_strlen("OXOS"), 4u);
    EXPECT_EQ(Xk_strnlen("OXOS", 2), 2u);
    EXPECT_EQ(Xk_strnlen("OX", 8), 2u);
    EXPECT_EQ(Xk_strcmp("abc", "abc"), 0);
    EXPECT_LT(Xk_strcmp("abc", "abd"), 0);
    EXPECT_GT(Xk_strcmp("abcd", "abc"), 0);
    EXPECT_GT(Xk_strcmp("\xE9", "a"), 0); // bytes compare unsigned
    EXPECT_EQ(Xk_strncmp("abcX", "abcY", 3), 0);
    EXPECT_NE(Xk_strncmp("abcX", "abcY", 4), 0);
    EXPECT_EQ(Xk_strcasecmp("OXOS FTP server", "oxos ftp SERVER"), 0);
    EXPECT_LT(Xk_strcasecmp("apple", "BANANA"), 0);
    EXPECT_EQ(Xk_strncasecmp("HELLO there", "hello world", 6), 0);
    EXPECT_NE(Xk_strncasecmp("HELLO there", "hello world", 7), 0);
}

TEST(CLibrary, Search) {
    const char *text = "C:\\OXOS\\log\\extensions.log";
    EXPECT_EQ(Xk_strchr(text, '\\'), text + 2);
    EXPECT_EQ(Xk_strrchr(text, '\\'), text + 11);
    EXPECT_EQ(Xk_strchr(text, 0), text + strlen(text));
    EXPECT_EQ(Xk_strchr(text, 'Z'), nullptr);
    EXPECT_EQ(Xk_strstr(text, "log"), text + 8);
    EXPECT_EQ(Xk_strstr(text, ""), text);
    EXPECT_EQ(Xk_strstr(text, "logs"), nullptr);
    EXPECT_EQ(Xk_memchr(text, 'O', 8), text + 3);
    EXPECT_EQ(Xk_memchr(text, 'x', 8), nullptr);
}

TEST(CLibrary, BoundedCopy) {
    char b[8];
    EXPECT_EQ(Xk_strlcpy(b, "abc", sizeof(b)), 3u);
    EXPECT_STREQ(b, "abc");
    EXPECT_EQ(Xk_strlcpy(b, "abcdefghij", sizeof(b)), 10u); // cut short: the result says so
    EXPECT_STREQ(b, "abcdefg");
    EXPECT_EQ(Xk_strlcpy(b, "zz", 0), 2u);                  // nothing written
    EXPECT_STREQ(b, "abcdefg");
    Xk_strlcpy(b, "ab", sizeof(b));
    EXPECT_EQ(Xk_strlcat(b, "cd", sizeof(b)), 4u);
    EXPECT_STREQ(b, "abcd");
    EXPECT_EQ(Xk_strlcat(b, "efghij", sizeof(b)), 10u);
    EXPECT_STREQ(b, "abcdefg");
}

// --- Numbers and characters

TEST(CLibrary, Numbers) {
    char *end;
    EXPECT_EQ(Xk_strtoul("  42abc", &end, 10), 42ul);
    EXPECT_STREQ(end, "abc");
    EXPECT_EQ(Xk_strtoul("0x1F", nullptr, 0), 31ul);
    EXPECT_EQ(Xk_strtoul("0x1F", nullptr, 16), 31ul);
    EXPECT_EQ(Xk_strtoul("017", nullptr, 0), 15ul);
    EXPECT_EQ(Xk_strtoul("ff", nullptr, 16), 255ul);
    EXPECT_EQ(Xk_strtoul("99999999999", nullptr, 10), ULONG_MAX); // too large
    const char *none = "  x";
    EXPECT_EQ(Xk_strtoul(none, &end, 10), 0ul);
    EXPECT_EQ(end, none);                                        // nothing read
    EXPECT_EQ(Xk_strtol("-123", &end, 10), -123l);
    EXPECT_EQ(*end, 0);
    EXPECT_EQ(Xk_strtol("+7", nullptr, 10), 7l);
    EXPECT_EQ(Xk_strtol("-99999999999", nullptr, 10), LONG_MIN);
    EXPECT_EQ(Xk_strtol("99999999999", nullptr, 10), LONG_MAX);
    EXPECT_EQ(Xk_strtol("-", &end, 10), 0l);
    EXPECT_STREQ(end, "-");
    EXPECT_EQ(Xk_atoi(" 10 s"), 10);
    for (int c = 0; c < 256; c++) {
        EXPECT_EQ(!!Xk_isdigit(c), !!isdigit(c)) << c;
        EXPECT_EQ(!!Xk_isspace(c), !!isspace(c)) << c;
        EXPECT_EQ(!!Xk_isalpha(c), c < 128 && !!isalpha(c)) << c;
        EXPECT_EQ(!!Xk_isalnum(c), c < 128 && !!isalnum(c)) << c;
        EXPECT_EQ(Xk_tolower(c), c < 128 ? tolower(c) : c) << c;
        EXPECT_EQ(Xk_toupper(c), c < 128 ? toupper(c) : c) << c;
    }
}

// --- Formatting: C99's rules (the titles' RtlSnprintf keeps _snprintf's, test_rtl.cpp)

TEST(CLibrary, Snprintf) {
    char b[8];
    EXPECT_EQ(Xk_snprintf(b, sizeof(b), "%d|%s", 42, "ab"), 5);
    EXPECT_STREQ(b, "42|ab");
    EXPECT_EQ(Xk_snprintf(b, sizeof(b), "%s", "abcdefghij"), 10); // cut short: still ends in 0
    EXPECT_STREQ(b, "abcdefg");
    EXPECT_EQ(Xk_snprintf(b, 0, "%s", "abc"), 3);                 // nothing written
    EXPECT_STREQ(b, "abcdefg");
    char exact[4];
    EXPECT_EQ(Xk_snprintf(exact, sizeof(exact), "abc"), 3);
    EXPECT_STREQ(exact, "abc");
}

// --- Memory: dword fast paths across alignments, lengths and overlaps

TEST(CLibrary, MemoryFillAndCopy) {
    UCHAR buf[96], ref[96];
    for (size_t align = 0; align < 4; align++) {
        for (size_t len = 0; len <= 40; len++) {
            memset(buf, 0xCC, sizeof(buf));
            memset(ref, 0xCC, sizeof(ref));
            EXPECT_EQ(Xk_memset(buf + 4 + align, 0xA5, len), buf + 4 + align);
            memset(ref + 4 + align, 0xA5, len);
            ASSERT_EQ(memcmp(buf, ref, sizeof(buf)), 0) << align << "/" << len;
        }
    }
    UCHAR src[96];
    for (size_t i = 0; i < sizeof(src); i++)
        src[i] = (UCHAR)(i * 37 + 11);
    for (size_t da = 0; da < 4; da++) {
        for (size_t sa = 0; sa < 4; sa++) {
            for (size_t len = 0; len <= 40; len++) {
                memset(buf, 0xEE, sizeof(buf));
                memset(ref, 0xEE, sizeof(ref));
                EXPECT_EQ(Xk_memcpy(buf + 4 + da, src + 4 + sa, len), buf + 4 + da);
                memcpy(ref + 4 + da, src + 4 + sa, len);
                ASSERT_EQ(memcmp(buf, ref, sizeof(buf)), 0) << da << "/" << sa << "/" << len;
            }
        }
    }
}

TEST(CLibrary, MemoryMoveOverlap) {
    UCHAR buf[96], ref[96];
    const size_t shifts[] = {0, 1, 2, 3, 4, 5, 7, 8, 13, 16};
    for (size_t shift : shifts) {
        for (size_t len = 0; len <= 45; len++) {
            for (size_t i = 0; i < sizeof(buf); i++) {
                buf[i] = (UCHAR)(i * 19 + 3);
                ref[i] = buf[i];
            }
            EXPECT_EQ(Xk_memmove(buf + 8 + shift, buf + 8, len), buf + 8 + shift);
            memmove(ref + 8 + shift, ref + 8, len);
            ASSERT_EQ(memcmp(buf, ref, sizeof(buf)), 0) << "fwd shift=" << shift << " len=" << len;

            for (size_t i = 0; i < sizeof(buf); i++) {
                buf[i] = (UCHAR)(i * 23 + 7);
                ref[i] = buf[i];
            }
            EXPECT_EQ(Xk_memmove(buf + 8, buf + 8 + shift, len), buf + 8);
            memmove(ref + 8, ref + 8 + shift, len);
            ASSERT_EQ(memcmp(buf, ref, sizeof(buf)), 0) << "bwd shift=" << shift << " len=" << len;
        }
    }
}

TEST(CLibrary, MemoryCompareAndSearch) {
    UCHAR a[48], b[48];
    for (size_t i = 0; i < sizeof(a); i++)
        a[i] = b[i] = (UCHAR)(i * 13 + 5);
    for (size_t off = 0; off < 4; off++) {
        EXPECT_EQ(Xk_memcmp(a + off, b + off, 32), 0);
        for (size_t pos = 0; pos < 20; pos++) {
            b[off + pos] = (UCHAR)(a[off + pos] + 1);
            int expect = a[off + pos] < b[off + pos] ? -1 : 1;
            ASSERT_EQ(Xk_memcmp(a + off, b + off, 20), expect) << off << "/" << pos;
            b[off + pos] = a[off + pos];
        }
    }
    UCHAR u1[8] = {0, 0, 0, 0, 0x7F, 0, 0, 0};
    UCHAR u2[8] = {0, 0, 0, 0, 0x80, 0, 0, 0};
    EXPECT_LT(Xk_memcmp(u1, u2, 8), 0);
    EXPECT_GT(Xk_memcmp(u2, u1, 8), 0);

    UCHAR scan[40];
    const UCHAR targets[] = {0x00, 0x01, 0x7F, 0x80, 0xFF};
    for (size_t off = 0; off < 4; off++) {
        for (size_t len = 0; len <= 24; len++) {
            for (UCHAR target : targets) {
                UCHAR fill = (UCHAR)(target ^ 0x55);
                memset(scan, fill, sizeof(scan));
                EXPECT_EQ(Xk_memchr(scan + off, target, len), nullptr);
                for (size_t pos = 0; pos < len; pos++) {
                    scan[off + pos] = target;
                    ASSERT_EQ(Xk_memchr(scan + off, target, len), scan + off + pos) << off << "/" << len << "/" << pos;
                    scan[off + pos] = fill;
                }
            }
        }
    }
}
