// The directory search template (kernel/src/filesystems/name_pattern.cpp): which templates are taken and which names each lists, as a stock kernel
// answered for a folder of seven names (tests/conformance_title, io.directory.patterns) and as spec/stock/04b §2 gives the rules.
#include "kernel_test.h"
#include <filesystems/filesystems.h>

#include <string>
#include <vector>

using namespace xk;

namespace {
const std::vector<std::string> NAMES = {"alpha.txt", "beta", "a.b.c", "gamma.dat", "sub", "x", "delta.t"};

// The names the template lists, joined with spaces.
std::string List(const std::string &pattern) {
    std::string stored = pattern;
    filesystems::PrepareNamePattern(stored.data(), (ULONG)stored.size());
    std::string listed;
    for (const std::string &name : NAMES) {
        if (filesystems::MatchNamePattern(stored.data(), (ULONG)stored.size(), name.data(), (ULONG)name.size()))
            listed += (listed.empty() ? "" : " ") + name;
    }
    return listed;
}
const char *const ALL = "alpha.txt beta a.b.c gamma.dat sub x delta.t";
} // namespace

// A '*' that is neither the template's last byte nor followed by a dot: the stock kernel refuses the template; OXOS lets it take any run of bytes
// (spec/stock/04b §2), so a title or a tool that asks for *abc* gets the names with abc in them.
TEST(NamePattern, Star) {
    EXPECT_EQ(List("a*c"), "a.b.c");
    EXPECT_EQ(List("*a*"), "alpha.txt beta a.b.c gamma.dat delta.t");
    EXPECT_EQ(List("*x"), "x");
    EXPECT_EQ(List("**"), ALL);
    EXPECT_EQ(List("*m*"), "gamma.dat");
    EXPECT_EQ(List("*t*a*"), "beta delta.t") << "two of them";
    EXPECT_EQ(List("g*a.dat"), "gamma.dat") << "the run grows until the rest fits: not the first a";
    EXPECT_EQ(List("*a*.txt"), "alpha.txt") << "with the *. of the stock kernel's rule after it";
    EXPECT_EQ(List("*z*"), "");
    EXPECT_EQ(List("*ta"), "beta") << "the name must end there";
}

// Lists what a stock kernel listed.
TEST(NamePattern, StockListing) {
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

// A star and a dot stop at the first dot, and a question mark crosses dots.
TEST(NamePattern, DotsAndQuestionMarks) {
    auto matches = [](std::string pattern, const std::string &name) {
        filesystems::PrepareNamePattern(pattern.data(), (ULONG)pattern.size());
        return filesystems::MatchNamePattern(pattern.data(), (ULONG)pattern.size(), name.data(), (ULONG)name.size());
    };
    EXPECT_FALSE(matches("*.txt", "a.b.txt")) << "after the first dot, b.txt is left";
    EXPECT_TRUE(matches("?????????", "alpha.txt")) << "? takes any byte, a dot too";
    EXPECT_FALSE(matches("?", "")) << "an empty name never matches";
    EXPECT_FALSE(matches("*", ""));
    EXPECT_TRUE(matches("caf\xE9", "CAF\xE9")) << "only a-z fold";
    EXPECT_FALSE(matches("caf\xE9", "CAF\xC9")) << "the bytes from 0x80 up compare as they are";
}
