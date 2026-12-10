// What the OXOS Boot Manager's UDMA tests found, and what it means (spec/oxos_internal/57 §10): a mode the user may choose only after its test passed.
// It makes no kernel calls and touches no hardware, so the host unit tests run it unchanged (tests/unit/test_udma_tests.cpp); the tests themselves run in
// apps/oxos_boot_manager/udma_tab.cpp, on the hardware through disk_udma.h.
#pragma once
#include <c_library.h> // uint32_t: the kernel's in the kernel, else the standard headers
#include <disk_udma/disk_udma.h>

namespace oxos::disk_udma {

// A mode's state in the UDMA tab.
enum class MODE_STATUS : uint32_t {
    NOT_TESTED,  // no test yet (or one on another disk): greyed out
    PASSED,      // its test passed: the user may choose it
    SLOWER,      // the data came back right, but slower than a mode below it: greyed out
    FAILED,      // a check read failed or gave other data, the file came back different, or the disk refused the mode: greyed out
    FROZE,       // the console stopped during its test (the test's marker file was still there at the next start): greyed out
    NOT_OFFERED, // the disk does not list it: greyed out
};

// What one test of a mode measured (rates in tenths of MB/s, 10^6 bytes).
struct MODE_RUN {
    bool Offered;          // the disk lists the mode
    bool Switched;         // the disk took it (disk_udma::SwitchUdmaMode)
    bool ChecksSame;       // every check read finished and matched the one at UDMA 2
    bool FileSame;         // the test file read back as written, every time
    uint32_t CheckTenths;  // the slowest check read
    uint32_t WriteTenths;  // the test file's write (with its flush)
    uint32_t ReadTenths;   // the slowest of its reads
};

// A mode's result as the UDMA tab keeps it (C:\OXOS\cache\oxos_udma_tests.ini).
struct MODE_RESULT {
    MODE_STATUS Status = MODE_STATUS::NOT_TESTED;
    uint32_t CheckTenths = 0;
    uint32_t WriteTenths = 0;
    uint32_t ReadTenths = 0;
};

// The results by mode, 0 to HIGHEST_MODE (only 2 and up are used).
using MODE_RESULTS = MODE_RESULT[HIGHEST_MODE + 1];

// The proportion of the best lower mode's rates a mode must reach, in percent: below it, SLOWER.
constexpr uint32_t SLOWER_BELOW_PERCENT = 95;

// What Run of Mode means, given the results of the modes below it: FAILED or NOT_OFFERED from the run itself; else SLOWER when its write or its slowest read
// is under SLOWER_BELOW_PERCENT of the best tested lower mode's (the highest write and read among them, UDMA 2's included), else PASSED.
[[nodiscard]] MODE_STATUS JudgeRun(uint32_t Mode, const MODE_RUN &Run, const MODE_RESULTS &Results);

// Whether the UDMA tab lets the user choose Mode: UDMA 2 always (the stock mode), another once its test PASSED.
[[nodiscard]] bool IsChoosable(uint32_t Mode, const MODE_RESULTS &Results);

// The mode the tab suggests: the PASSED mode with the highest of its write and its read the lower (UDMA 2 when none passed).
[[nodiscard]] uint32_t RecommendedMode(const MODE_RESULTS &Results);

// The status's name in the results file ("passed", "not_offered") and back (NOT_TESTED for anything else).
[[nodiscard]] const char *StatusName(MODE_STATUS Status);
[[nodiscard]] MODE_STATUS StatusFromName(const char *Name);

} // namespace oxos::disk_udma
