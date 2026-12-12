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

TEST(CryptoVector, UpdateHandsBackTheKernelsOwnRoutinesNotZerosAndNotAReplacement) {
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
