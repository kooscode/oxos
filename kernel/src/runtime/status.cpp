// NTSTATUS -> Win32 error translation (RtlNtStatusToDosError; spec/stock/13 and, for the pairs, what a stock kernel answered the conformance title,
// tests/conformance_title/stock_status_to_error.txt; spec/oxos_internal/59). In three steps, so that the whole stock table costs a title no page:
//   1. pinned: the statuses OXOS's own kernel returns, resident (status_errors_pinned.inc, tools/gen_status_errors.py): nearly every call ends here;
//   2. recent: the last few answers that came from the full table, least recently used out first;
//   3. the full table, in the kernel modules (kernel/modules/status_errors.cpp): mapped from their cache file for the one lookup, at PASSIVE_LEVEL only.
// Any thread may ask at any time: the recent answers change with interrupts off, and threads that need the modules at the same time share their mapping.
#include <runtime/runtime.h>
#include <runtime/types.h>
#include <kernel_modules/kernel_modules.h>
#include <core/core.h>
#include <arch/arch.h>
#include <diagnostics/diagnostics.h>

namespace xk::runtime {

namespace {
// A pinned pair: the status as 16 bits (its two top bits and its low 14 bits: PINNED_ZERO_BITS are zero in every pinned status) and its error
// (PINNED_ITSELF: the status itself).
struct RTL_PINNED_ERROR {
    USHORT Key, Error;
};
const RTL_PINNED_ERROR PINNED_ERRORS[] = {
#include "status_errors_pinned.inc"
};
constexpr ULONG PINNED_ZERO_BITS = 0x3FFFC000;
constexpr USHORT PINNED_ITSELF = 0xFFFF;
constexpr ULONG ERROR_NOT_KNOWN = 317; // ERROR_MR_MID_NOT_FOUND: the answer for a status the table does not have

// A recent answer from the full table: the error for every status from First to Last (one status, or a gap the stock table does not know).
struct RTL_RECENT_ERROR {
    ULONG First, Last, Error;
};
constexpr ULONG RECENT_COUNT = 8;
} // namespace

// The recent answers, most recently used first; an unused slot holds zeros (status 0 is pinned and never asks here).
static RTL_RECENT_ERROR RecentErrors[RECENT_COUNT];
#if XK_DEBUG_SERIAL
// How the answers came, for the report at each title's end (serial builds): all of them, and of those the recent ones, the ones read from the modules
// and the ones that could not be read just then. The rest were pinned or by rule.
volatile ULONG StatusAnswers, StatusAnswersRecent, StatusAnswersRead, StatusAnswersNotRead;
#define COUNT_ANSWER(Counter) (Counter = Counter + 1)
#else
#define COUNT_ANSWER(Counter) ((void)0)
#endif

// The recent answers, one routine for both uses, so the list is reordered in one place, with interrupts off (any thread, any IRQL). The answer that
// holds for Status, if one is kept, moves to the front (the most recently used) and its error is returned in *Error. When none is kept and Answer is
// given (what the full table just said), Answer goes to the front and the least recently used one drops off the end. False: none kept, none given.
static bool UseRecentError(ULONG Status, const RTL_RECENT_ERROR *Answer, ULONG *Error) {
    ULONG flags = save_flags_cli();
    ULONG at = 0;
    while (at < RECENT_COUNT && (Status < RecentErrors[at].First || Status > RecentErrors[at].Last))
        at++;
    bool kept = at < RECENT_COUNT;
    if (!kept && Answer)
        at = RECENT_COUNT - 1; // the least recently used one's place
    if (at < RECENT_COUNT) {
        RTL_RECENT_ERROR front = kept ? RecentErrors[at] : *Answer;
        memmove(&RecentErrors[1], &RecentErrors[0], at * sizeof(RTL_RECENT_ERROR));
        RecentErrors[0] = front;
        *Error = front.Error;
    }
    restore_flags(flags);
    return at < RECENT_COUNT;
}

// The full table's answer for Status, kept among the recent ones. False when it cannot be read now: above PASSIVE_LEVEL (the read would wait), or with
// no kernel modules (no cache file after a format, a kernel linked differently, no memory for the image). The thread cannot be suspended while it has
// the modules mapped (a critical region): the mapping would stay.
static bool ReadFullTable(ULONG Status, ULONG *Error) {
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return false;
    KeEnterCriticalRegion();
    bool read = kernel_modules::LoadKernelModules();
    if (read) {
        RTL_RECENT_ERROR answer;
        answer.Error = kernel_modules::Modules->FindStatusError(Status, &answer.First, &answer.Last);
        kernel_modules::UnloadKernelModules();
        UseRecentError(Status, &answer, Error);
        XK_SERIAL_NO_MARK("status: %08lx read from the kernel modules: %lu (the answer for %08lx-%08lx)\n", Status, answer.Error, answer.First, answer.Last);
    }
    KeLeaveCriticalRegion();
    return read;
}

XBAPI ULONG NTAPI RtlNtStatusToDosError(NTSTATUS Status) {
    // The reference's order (spec/stock/13): customer codes unchanged, Win32 warnings (0x8007xxxx) to their low word, 0xD... looked up as 0xC..., the table,
    // then facility 0xC001 to its low word, else ERROR_MR_MID_NOT_FOUND. Small success codes that the table does not list (STATUS_TIMEOUT among them) also end
    // there.
    ULONG s = (ULONG)Status, error;
    COUNT_ANSWER(StatusAnswers);
    if (s & 0x20000000)
        return s;
    if ((s >> 16) == 0x8007)
        return s & 0xFFFF;
    if ((s >> 28) == 0xD)
        s &= ~0x30000000u;
    if (!(s & PINNED_ZERO_BITS)) {
        for (const RTL_PINNED_ERROR &pinned : PINNED_ERRORS) {
            if (pinned.Key == (USHORT)(s >> 16 | s))
                return pinned.Error == PINNED_ITSELF ? s : pinned.Error;
        }
    }
    if ((s >> 16) == 0xC001)
        return s & 0xFFFF;
    if (UseRecentError(s, nullptr, &error)) {
        COUNT_ANSWER(StatusAnswersRecent);
        return error;
    }
    if (ReadFullTable(s, &error)) {
        COUNT_ANSWER(StatusAnswersRead);
        return error;
    }
    COUNT_ANSWER(StatusAnswersNotRead);
    return ERROR_NOT_KNOWN;
}

#if XK_DEBUG_SERIAL
// Serial builds, as a title ends: how its status translations were answered (to judge the recent answers' size and how often the disk is read).
void ReportStatusTranslations() {
    XK_SERIAL("status: translations: %lu pinned or by rule, %lu recent, %lu read from the kernel modules, %lu not readable\n",
              StatusAnswers - StatusAnswersRecent - StatusAnswersRead - StatusAnswersNotRead, StatusAnswersRecent, StatusAnswersRead, StatusAnswersNotRead);
    StatusAnswers = 0;
    StatusAnswersRecent = 0;
    StatusAnswersRead = 0;
    StatusAnswersNotRead = 0;
}
#endif

} // namespace xk::runtime
