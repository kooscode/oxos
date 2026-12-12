// The OXOS Boot Manager's UDMA test results (shared/disk_udma/udma_tests.cpp, spec/oxos_internal/57 §10): what a run means, which modes may be chosen, the
// mode suggested, and the status names in the results file.
#include <gtest/gtest.h>

#include <disk_udma/udma_tests.h>

using namespace oxos::disk_udma;

namespace {

// A run that came back right, at Write and Read MB/s (tenths).
MODE_RUN GoodRun(uint32_t Write, uint32_t Read) {
    return MODE_RUN{true, true, true, true, Read, Write, Read};
}

} // namespace

// A run fails on any mismatch or refusal.
TEST(UdmaTests, RunFails) {
    MODE_RESULTS results{};
    EXPECT_EQ(JudgeRun(6, MODE_RUN{false, false, false, false, 0, 0, 0}, results), MODE_STATUS::NOT_OFFERED);
    MODE_RUN run = GoodRun(860, 870);
    run.Switched = false;
    EXPECT_EQ(JudgeRun(5, run, results), MODE_STATUS::FAILED) << "the disk refused the mode";
    run = GoodRun(860, 870);
    run.ChecksSame = false;
    EXPECT_EQ(JudgeRun(5, run, results), MODE_STATUS::FAILED) << "a check read failed or differed";
    run = GoodRun(860, 870);
    run.FileSame = false;
    EXPECT_EQ(JudgeRun(5, run, results), MODE_STATUS::FAILED) << "the file came back different";
    EXPECT_EQ(JudgeRun(5, GoodRun(860, 870), results), MODE_STATUS::PASSED) << "nothing below it tested: nothing to be slower than";
}

// A run slower than a lower mode is not passed.
TEST(UdmaTests, SlowerThanLowerMode) {
    // The debug kit (2026-12-10): UDMA 4 63 MB/s reads, UDMA 5 86 MB/s writes but 21 MB/s reads.
    MODE_RESULTS results{};
    results[2] = MODE_RESULT{MODE_STATUS::PASSED, 320, 315, 324};
    results[4] = MODE_RESULT{MODE_STATUS::PASSED, 622, 603, 633};
    EXPECT_EQ(JudgeRun(5, GoodRun(867, 212), results), MODE_STATUS::SLOWER);
    EXPECT_EQ(JudgeRun(5, GoodRun(865, 862), results), MODE_STATUS::PASSED);
    EXPECT_EQ(JudgeRun(3, GoodRun(374, 300), results), MODE_STATUS::SLOWER) << "UDMA 2 counts as a lower mode";
    EXPECT_EQ(JudgeRun(5, GoodRun(600, 620), results), MODE_STATUS::PASSED) << "within 95 % of UDMA 4's";
    EXPECT_EQ(JudgeRun(5, GoodRun(570, 620), results), MODE_STATUS::SLOWER) << "a write under 95 % of UDMA 4's";
    results[4].Status = MODE_STATUS::FAILED;
    EXPECT_EQ(JudgeRun(5, GoodRun(867, 212), results), MODE_STATUS::SLOWER) << "a failed lower mode does not count, UDMA 2 still does";
}

// Only passed modes and the stock mode are choosable.
TEST(UdmaTests, ChoosableModes) {
    MODE_RESULTS results{};
    EXPECT_TRUE(IsChoosable(2, results));
    for (uint32_t mode = 3; mode <= HIGHEST_MODE; mode++)
        EXPECT_FALSE(IsChoosable(mode, results)) << "untested " << mode;
    results[3].Status = MODE_STATUS::PASSED;
    results[4].Status = MODE_STATUS::SLOWER;
    results[5].Status = MODE_STATUS::FAILED;
    results[6].Status = MODE_STATUS::FROZE;
    EXPECT_TRUE(IsChoosable(3, results));
    EXPECT_FALSE(IsChoosable(4, results));
    EXPECT_FALSE(IsChoosable(5, results));
    EXPECT_FALSE(IsChoosable(6, results));
    EXPECT_FALSE(IsChoosable(1, results));
    EXPECT_FALSE(IsChoosable(7, results));
}

// Recommends the fastest passed mode.
TEST(UdmaTests, Recommends) {
    MODE_RESULTS results{};
    EXPECT_EQ(RecommendedMode(results), 2u) << "none passed: the stock mode";
    results[3] = MODE_RESULT{MODE_STATUS::PASSED, 393, 374, 415};
    results[4] = MODE_RESULT{MODE_STATUS::PASSED, 586, 601, 635};
    results[5] = MODE_RESULT{MODE_STATUS::SLOWER, 757, 867, 212};
    results[6] = MODE_RESULT{MODE_STATUS::FROZE, 0, 0, 0};
    EXPECT_EQ(RecommendedMode(results), 4u);
    results[5] = MODE_RESULT{MODE_STATUS::PASSED, 757, 859, 876};
    EXPECT_EQ(RecommendedMode(results), 5u);
}

// Status names go both ways.
TEST(UdmaTests, StatusNames) {
    for (MODE_STATUS status : {MODE_STATUS::NOT_TESTED, MODE_STATUS::PASSED, MODE_STATUS::SLOWER, MODE_STATUS::FAILED, MODE_STATUS::FROZE,
                               MODE_STATUS::NOT_OFFERED})
        EXPECT_EQ(StatusFromName(StatusName(status)), status);
    EXPECT_STREQ(StatusName(MODE_STATUS::NOT_OFFERED), "not_offered");
    EXPECT_EQ(StatusFromName("PASSED"), MODE_STATUS::NOT_TESTED) << "names are written in lower case";
    EXPECT_EQ(StatusFromName(""), MODE_STATUS::NOT_TESTED);
    EXPECT_EQ(StatusFromName(nullptr), MODE_STATUS::NOT_TESTED);
}
