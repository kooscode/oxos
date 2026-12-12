// The directory search template (kernel/src/filesystems/name_pattern.cpp): which templates are taken and which names each lists, as a stock kernel
// answered for a folder of seven names (tests/conformance_title, io.directory.patterns) and as spec/stock/04b §2 gives the rules.
#include "kernel_test.h"
#include <filesystems/filesystems.h>

#include <string>
#include <vector>

using namespace xk;

namespace {
const std::vector<std::string> NAMES = {"alpha.txt", "beta", "a.b.c", "gamma.dat", "sub", "x", "delta.t"};

// The names the template lists, joined with spaces; "REFUSED" for a template that is not taken.
std::string List(const std::string &pattern) {
    std::string stored = pattern;
    if (!filesystems::PrepareNamePattern(stored.data(), (ULONG)stored.size()))
        return "REFUSED";
    std::string listed;
    for (const std::string &name : NAMES) {
        if (filesystems::MatchNamePattern(stored.data(), (ULONG)stored.size(), name.data(), (ULONG)name.size()))
            listed += (listed.empty() ? "" : " ") + name;
    }
    return listed;
}
const char *const ALL = "alpha.txt beta a.b.c gamma.dat sub x delta.t";
} // namespace

TEST(NamePattern, AStarMustBeLastOrBeFollowedByADot) {
    for (const char *refused : {"a*c", "*a*", "*x", "**"})
        EXPECT_EQ(List(refused), "REFUSED") << refused;
    for (const char *taken : {"*", "a*", "*.", "*.*", "*.t*", "*.*.*", "?", "<.txt", "s>b"})
        EXPECT_NE(List(taken), "REFUSED") << taken;
}

TEST(NamePattern, ListsWhatAStockKernelListed) {
    EXPECT_EQ(List("*"), ALL);
    EXPECT_EQ(List("*.*"), ALL) << "names without a dot too";
    EXPECT_EQ(List("*.*.*"), ALL);
    EXPECT_EQ(List("*."), "beta sub x") << "the names without a dot";
    EXPECT_EQ(List("*.txt"), "alpha.txt");
    EXPECT_EQ(List("*.t"), "delta.t");
    EXPECT_EQ(List("*.t*"), "alpha.txt delta.t");
    EXPECT_EQ(List("a*"), "alpha.txt a.b.c");
    EXPECT_EQ(List("?"), "x");
    EXPECT_EQ(List("????"), "beta");
    EXPECT_EQ(List("?.?.?"), "a.b.c");
    EXPECT_EQ(List("beta"), "beta");
    EXPECT_EQ(List("BETA"), "beta");
    EXPECT_EQ(List("a.b.c"), "a.b.c");
    EXPECT_EQ(List("beta."), "") << "a dot in the template must be in the name";
    EXPECT_EQ(List("nomatch"), "");
    EXPECT_EQ(List("<.txt"), "") << "< and > are ordinary characters";
    EXPECT_EQ(List("s>b"), "");
}

TEST(NamePattern, AStarAndDotStopAtTheFirstDotAndAQuestionMarkCrossesDots) {
    auto matches = [](std::string pattern, const std::string &name) {
        EXPECT_TRUE(filesystems::PrepareNamePattern(pattern.data(), (ULONG)pattern.size()));
        return filesystems::MatchNamePattern(pattern.data(), (ULONG)pattern.size(), name.data(), (ULONG)name.size());
    };
    EXPECT_FALSE(matches("*.txt", "a.b.txt")) << "after the first dot, b.txt is left";
    EXPECT_TRUE(matches("?????????", "alpha.txt")) << "? takes any byte, a dot too";
    EXPECT_FALSE(matches("?", "")) << "an empty name never matches";
    EXPECT_FALSE(matches("*", ""));
    EXPECT_TRUE(matches("caf\xE9", "CAF\xE9")) << "only a-z fold";
    EXPECT_FALSE(matches("caf\xE9", "CAF\xC9")) << "the bytes from 0x80 up compare as they are";
}
