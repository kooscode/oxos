// RtlNtStatusToDosError (kernel/src/runtime/status.cpp): the stock kernel's answers (tests/conformance_title/stock_status_to_error.txt), given from the
// pinned table, the recent answers, or the full table in the kernel modules (kernel/modules/status_errors.cpp), which the harness "maps" on demand and
// counts (host/stubs.cpp).
#include "kernel_test.h"
#include <runtime/runtime.h>

#include <fstream>
#include <string>
#include <vector>

namespace host {
extern unsigned long KernelModuleLoads; // times the modules were mapped
extern unsigned long KernelModuleUsers; // users that have them mapped now
extern bool KernelModulesMissing;       // the modules cannot be mapped (no cache file)
} // namespace host

namespace {
constexpr ULONG UNKNOWN = 317;
// Statuses the kernel does not pin, with their stock answers: each costs a load of the modules the first time.
constexpr ULONG NOT_PINNED[] = {0xC0000006, 0xC0000007, 0xC0000009, 0xC000000A, 0xC000000B, 0xC0000012, 0xC0000019, 0xC000001B, 0xC000001C, 0xC000001E};
constexpr ULONG NOT_PINNED_ERRORS[] = {999, 1454, 1001, 193, 87, 34, 487, 87, 1, 5};

ULONG Ask(ULONG status) {
    return RtlNtStatusToDosError((NTSTATUS)status);
}
// How many times the modules are mapped for one question.
unsigned long LoadsFor(ULONG status) {
    unsigned long before = host::KernelModuleLoads;
    Ask(status);
    return host::KernelModuleLoads - before;
}

std::vector<std::string> StockLines() {
    // From the tests' folder (where make runs them) or from the repository's root.
    std::ifstream file;
    for (const char *path : {"../conformance_title/stock_status_to_error.txt", "tests/conformance_title/stock_status_to_error.txt"}) {
        file.open(path);
        if (file.good())
            break;
        file.clear();
    }
    EXPECT_TRUE(file.good()) << "tests/conformance_title/stock_status_to_error.txt not found";
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);) {
        if (!line.empty() && line[0] != '#')
            lines.push_back(line);
    }
    return lines;
}
} // namespace

// Every stock answer is given.
TEST(StatusErrors, StockAnswers) {
    ULONG pairs = 0;
    for (const std::string &line : StockLines()) {
        size_t equals = line.find('='), dots = line.find("..");
        if (dots == std::string::npos) {
            ULONG status = std::stoul(line.substr(0, equals), nullptr, 16), error = std::stoul(line.substr(equals + 1));
            ASSERT_EQ(Ask(status), error) << line;
            pairs++;
            continue;
        }
        ULONG first = std::stoul(line.substr(0, dots), nullptr, 16), last = std::stoul(line.substr(dots + 2, equals - dots - 2), nullptr, 16);
        bool itself = line.substr(equals + 1) == "status";
        for (ULONG status : {first, first + 1, first + (last - first) / 2, last - 1, last})
            ASSERT_EQ(Ask(status), itself ? status : status & 0xFFFF) << line;
    }
    EXPECT_GT(pairs, 1000u);
    EXPECT_EQ(Ask(0xC0000032), 1393u) << "STATUS_DISK_CORRUPT_ERROR is ERROR_DISK_CORRUPT (it was 1392)";
    EXPECT_EQ(Ask(0xC0FFEE00), UNKNOWN);
}

// The statuses OXOS returns need no modules.
TEST(StatusErrors, ResidentStatuses) {
    for (ULONG status : {0x00000000u, 0x00000103u, 0x80000005u, 0xC0000034u, 0xC000003Au, 0xC0000032u, 0xC00000A3u, 0xC0000185u, 0xD0000034u})
        EXPECT_EQ(LoadsFor(status), 0u) << std::hex << status;
    // Every status of the table the kernel had before the full one, the one that is its own error among them.
    for (ULONG status : {0x80000001u, 0xC0000039u, 0xC000003Bu, 0xC000003Eu, 0xC000003Fu, 0xC0000128u, 0xC000026Eu})
        EXPECT_EQ(LoadsFor(status), 0u) << std::hex << status;
    EXPECT_EQ(Ask(0x80000001), 0x80000001u);
    EXPECT_EQ(LoadsFor(0x80070005), 0u) << "answered by rule";
    EXPECT_EQ(LoadsFor(0xE0001234), 0u) << "answered by rule";
}

// The least recently used answer is evicted and a used one is kept.
TEST(StatusErrors, CacheEviction) {
    // Eight answers are kept. Ask ten statuses that are not pinned: the first two are evicted.
    for (ULONG status : NOT_PINNED)
        Ask(status);
    for (ULONG i = 2; i < 10; i++)
        EXPECT_EQ(LoadsFor(NOT_PINNED[i]), 0u) << "kept: " << i;
    EXPECT_EQ(LoadsFor(NOT_PINNED[0]), 1u) << "the oldest was evicted, and is read again";
    // Now the cache holds, most recent first: 0, 9, 8, 7, 6, 5, 4, 3 (2 went out for 0). Using 3 promotes it; the next new one evicts 4, not 3.
    EXPECT_EQ(LoadsFor(NOT_PINNED[3]), 0u);
    EXPECT_EQ(LoadsFor(NOT_PINNED[1]), 1u);
    EXPECT_EQ(LoadsFor(NOT_PINNED[3]), 0u) << "the one just used stays";
    EXPECT_EQ(LoadsFor(NOT_PINNED[4]), 1u) << "the least recently used went out";
    // Whichever way an answer comes (read, or from the cache), it is the stock kernel's.
    for (ULONG i = 0; i < 10; i++)
        EXPECT_EQ(Ask(NOT_PINNED[i]), NOT_PINNED_ERRORS[i]) << i;
}

// A status the stock kernel does not know is remembered with its neighbours.
TEST(StatusErrors, UnknownStatus) {
    for (ULONG status : NOT_PINNED) // a known state of the cache
        Ask(status);
    EXPECT_EQ(Ask(0xC0FFEE00), UNKNOWN);
    EXPECT_EQ(LoadsFor(0xC0FFEE00), 0u);
    EXPECT_EQ(LoadsFor(0xC0FFEE01), 0u) << "the whole gap between two known statuses is one remembered answer";
    EXPECT_EQ(Ask(0xC0FFEE01), UNKNOWN);
}

// Nothing is loaded at a raised IRQL or without the modules.
TEST(StatusErrors, NoLoadRaisedIrql) {
    for (ULONG status : NOT_PINNED)
        Ask(status);
    ULONG evicted = NOT_PINNED[0], answer = 0;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    EXPECT_EQ(LoadsFor(evicted), 0u);
    EXPECT_EQ(Ask(evicted), UNKNOWN) << "no disk read at a raised IRQL: the answer OXOS always gave";
    KfLowerIrql(old);
    host::KernelModulesMissing = true;
    EXPECT_EQ(Ask(evicted), UNKNOWN) << "no modules (after a format, in safe mode)";
    host::KernelModulesMissing = false;
    answer = Ask(evicted);
    EXPECT_NE(answer, UNKNOWN) << "neither failure was remembered as an answer";
    EXPECT_EQ(LoadsFor(evicted), 0u);
    EXPECT_EQ(host::KernelModuleUsers, 0u) << "every lookup gave the modules back";
}
