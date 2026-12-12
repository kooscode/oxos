// The stock kernel's whole table of status-to-error pairs (RtlNtStatusToDosError), for the statuses the kernel's own small table does not hold
// (kernel/src/runtime/status.cpp): in the kernel modules, so it is on the disk and not in memory while a title runs (spec/oxos_internal/43, 59). The
// pairs are what the stock kernel answered the conformance title (tools/gen_status_errors.py).
#include "modules.h"

namespace xk::modules {

namespace {
// Statuses that follow one another: the first, how many, and where their errors start in STATUS_RUN_ERRORS.
struct STATUS_RUN {
    ULONG First;
    USHORT Count, At;
};
#include "status_errors_all.inc"
constexpr ULONG STATUS_RUN_COUNT = sizeof(STATUS_RUNS) / sizeof(STATUS_RUNS[0]);
constexpr USHORT ERROR_IS_STATUS = 0xFFFF; // in STATUS_RUN_ERRORS: the error is the status itself
constexpr ULONG ERROR_NOT_KNOWN = 317;     // ERROR_MR_MID_NOT_FOUND
} // namespace

// The error for Status, with the range of statuses the answer holds for: the status alone when the table has it, else ERROR_NOT_KNOWN for the whole gap
// between its neighbours in the table.
ULONG FindStatusError(ULONG Status, ULONG *First, ULONG *Last) {
    ULONG low = 0, high = STATUS_RUN_COUNT; // the first run that starts above Status ends up at low
    while (low < high) {
        ULONG middle = (low + high) / 2;
        if (STATUS_RUNS[middle].First <= Status)
            low = middle + 1;
        else
            high = middle;
    }
    ULONG gapStart = 0; // where the gap Status is in begins: after the run before it
    if (low) {
        const STATUS_RUN &run = STATUS_RUNS[low - 1];
        if (Status - run.First < run.Count) {
            USHORT error = STATUS_RUN_ERRORS[run.At + (Status - run.First)];
            *First = *Last = Status;
            return error == ERROR_IS_STATUS ? Status : error;
        }
        gapStart = run.First + run.Count;
    }
    *First = gapStart;
    *Last = low < STATUS_RUN_COUNT ? STATUS_RUNS[low].First - 1 : 0xFFFFFFFF;
    return ERROR_NOT_KNOWN;
}

} // namespace xk::modules
