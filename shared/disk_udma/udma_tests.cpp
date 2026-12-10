// What the OXOS Boot Manager's UDMA tests found, and what it means (udma_tests.h, spec/oxos_internal/57 §10).
#include <disk_udma/udma_tests.h>

namespace oxos::disk_udma {

namespace {

// The names of MODE_STATUS in the results file, in its order.
constexpr const char *STATUS_NAMES[] = {"not_tested", "passed", "slower", "failed", "froze", "not_offered"};

// The lower of a result's write and read: what the mode can be counted on for.
uint32_t SlowerRate(const MODE_RESULT &Result) {
    return Result.WriteTenths < Result.ReadTenths ? Result.WriteTenths : Result.ReadTenths;
}

} // namespace

MODE_STATUS JudgeRun(uint32_t Mode, const MODE_RUN &Run, const MODE_RESULTS &Results) {
    if (!Run.Offered)
        return MODE_STATUS::NOT_OFFERED;
    if (!Run.Switched || !Run.ChecksSame || !Run.FileSame)
        return MODE_STATUS::FAILED;
    uint32_t bestWrite = 0, bestRead = 0;
    for (uint32_t lower = STOCK_MODE; lower < Mode && lower <= HIGHEST_MODE; lower++) {
        const MODE_RESULT &result = Results[lower];
        if (result.Status != MODE_STATUS::PASSED && result.Status != MODE_STATUS::SLOWER)
            continue;
        if (result.WriteTenths > bestWrite)
            bestWrite = result.WriteTenths;
        if (result.ReadTenths > bestRead)
            bestRead = result.ReadTenths;
    }
    bool slowerWrite = (uint64_t)Run.WriteTenths * 100 < (uint64_t)bestWrite * SLOWER_BELOW_PERCENT;
    bool slowerRead = (uint64_t)Run.ReadTenths * 100 < (uint64_t)bestRead * SLOWER_BELOW_PERCENT;
    return slowerWrite || slowerRead ? MODE_STATUS::SLOWER : MODE_STATUS::PASSED;
}

bool IsChoosable(uint32_t Mode, const MODE_RESULTS &Results) {
    if (Mode == STOCK_MODE)
        return true;
    return Mode > STOCK_MODE && Mode <= HIGHEST_MODE && Results[Mode].Status == MODE_STATUS::PASSED;
}

uint32_t RecommendedMode(const MODE_RESULTS &Results) {
    uint32_t best = STOCK_MODE, bestRate = 0;
    for (uint32_t mode = STOCK_MODE + 1; mode <= HIGHEST_MODE; mode++) {
        if (Results[mode].Status != MODE_STATUS::PASSED)
            continue;
        uint32_t rate = SlowerRate(Results[mode]);
        if (rate > bestRate) {
            best = mode;
            bestRate = rate;
        }
    }
    return best;
}

const char *StatusName(MODE_STATUS Status) {
    uint32_t index = (uint32_t)Status;
    return index < sizeof(STATUS_NAMES) / sizeof(STATUS_NAMES[0]) ? STATUS_NAMES[index] : STATUS_NAMES[0];
}

MODE_STATUS StatusFromName(const char *Name) {
    for (uint32_t index = 0; Name && index < sizeof(STATUS_NAMES) / sizeof(STATUS_NAMES[0]); index++) {
        if (strcmp(Name, STATUS_NAMES[index]) == 0)
            return (MODE_STATUS)index;
    }
    return MODE_STATUS::NOT_TESTED;
}

} // namespace oxos::disk_udma
