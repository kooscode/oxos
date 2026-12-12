// XcUpdateCrypto (kernel/src/crypto/public_key.cpp, spec/stock/15 "Crypto vector"): what it replaces and what it hands back.
#include "kernel_test.h"
#include <crypto/crypto.h>

#include <cstring>

using namespace xk;

namespace {
bool OwnInitRan; // the replacement was called
void NTAPI OwnSHAInit(PUCHAR) {
    OwnInitRan = true;
}
} // namespace

// An update hands back the kernel's own routines: not zeros, and not a replacement.
TEST(CryptoVector, UpdateReturnsOwnRoutines) {
    CRYPTO_VECTOR nothing = {}, defaults = {};
    XcUpdateCrypto(&nothing, (PUCHAR)&defaults);
    auto entries = (void **)&defaults;
    for (int i = 0; i < 16; i++)
        ASSERT_NE(entries[i], nullptr) << "entry " << i << ": a caller chains to these from its replacements";

    CRYPTO_VECTOR mine = {}, again = {};
    mine.SHAInit = OwnSHAInit;
    XcUpdateCrypto(&mine, (PUCHAR)&again);
    EXPECT_EQ(memcmp(&again, &defaults, sizeof(defaults)), 0) << "always the kernel's own table, also once an entry has been replaced";
    UCHAR context[116];
    XcSHAInit(context);
    EXPECT_TRUE(OwnInitRan) << "the export calls the replacement";

    XcUpdateCrypto(&defaults, nullptr); // the kernel's own again; a null second argument gets nothing
    OwnInitRan = false;
    XcSHAInit(context);
    EXPECT_FALSE(OwnInitRan);
}

// XcHMAC (spec/stock/15): HMAC-SHA1, with a key longer than a 64-byte block cut to its first 64 bytes, as the stock kernel answered the conformance
// title (xc.hmac.long_key); the published HMAC hashes such a key first.
TEST(CryptoVector, HMACLongKey) {
    UCHAR key[80], digest[20], other[20];
    // RFC 2202's first case: a short key works as published.
    std::memset(key, 0x0B, 20);
    XcHMAC(key, 20, (const UCHAR *)"Hi There", 8, nullptr, 0, digest);
    const UCHAR published[20] = {0xB6, 0x17, 0x31, 0x86, 0x55, 0x05, 0x72, 0x64, 0xE2, 0x8B, 0xC0, 0xB6, 0xFB, 0x37, 0x8C, 0x8E, 0xF1, 0x46, 0xBE, 0x00};
    EXPECT_EQ(std::memcmp(digest, published, 20), 0);
    // RFC 2202's sixth case, a key of 80 bytes: the stock kernel's answer, not the published one.
    std::memset(key, 0xAA, 80);
    const char *text = "Test Using Larger Than Block-Size Key - Hash Key First";
    XcHMAC(key, 80, (const UCHAR *)text, (ULONG)std::strlen(text), nullptr, 0, digest);
    const UCHAR stock[20] = {0x07, 0x0A, 0x98, 0x99, 0x2C, 0x4C, 0x1A, 0x83, 0x47, 0x4C, 0xB7, 0x80, 0xFC, 0x56, 0x46, 0x08, 0xDF, 0x3C, 0xF5, 0x03};
    EXPECT_EQ(std::memcmp(digest, stock, 20), 0);
    // A key of 65 bytes gives what its first 64 give.
    for (ULONG i = 0; i < 65; i++)
        key[i] = (UCHAR)(i + 1);
    XcHMAC(key, 65, (const UCHAR *)"abc", 3, nullptr, 0, digest);
    XcHMAC(key, 64, (const UCHAR *)"abc", 3, nullptr, 0, other);
    EXPECT_EQ(std::memcmp(digest, other, 20), 0);
}
