// Bug checks: record the code (in memory, in CMOS for the next boot, and on the serial port) and halt. The reference also reports through the fatal-error path
// (spec/stock/05 §6); OXOS's bug check does not.
#include <core/core.h>
#include <diagnostics/diagnostics.h>
#include <user_interface/user_interface.h>
#include <arch/arch.h>
#include <titles/titles.h>
#include <debugger/debug_port.h>

XBAPI ULONG KiBugCheckData[5] = {}; // exported: code and the four parameters

namespace xk::core {

volatile ULONG LastBugCheckCode;           // the last bug check, for the boot tests and a debugger
volatile bool BugCheckInProgress;
volatile ULONG BugCheckParameters[4];

#ifdef XK_HOST_TEST
// Host unit tests: a test can expect a bug check (the harness returns to it); any other one ends the run.
extern "C" void HostBugCheck(ULONG Code, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4);
#endif

XBAPI void NTAPI KeBugCheckEx(ULONG BugCheckCode, ULONG_PTR P1, ULONG_PTR P2, ULONG_PTR P3, ULONG_PTR P4) {
#ifdef XK_HOST_TEST
    HostBugCheck(BugCheckCode, P1, P2, P3, P4);
#endif
    cli();
    BugCheckInProgress = true;
    // CMOS first (needs no log; reported at the next boot): a release build otherwise halts without a trace. An unhandled exception (0x1E) is always raised
    // from the dispatcher: record where it happened instead, the faulting instruction (P2) and, for an access violation, the address it touched (P4).
    if (BugCheckCode == 0x1E)
        diagnostics::SaveBugCheckLastWords(BugCheckCode, P4, P2);
    else
        diagnostics::SaveBugCheckLastWords(BugCheckCode, P1, (ULONG)__builtin_return_address(0));
    XK_SERIAL("*** bug check %#lx (%#lx, %#lx, %#lx, %#lx)\n", BugCheckCode, P1, P2, P3, P4);
    debugger::StopOnBugCheck(BugCheckCode); // a debugger stops here, in the bug check's caller's stack, before the screen
#if XK_TRACE_IMPORTS
    // Trace builds: the title's last kernel calls (ordinal, return value, caller, arguments), oldest first.
    XK_SERIAL("    trace ring %p, %lu calls\n", (void *)XkTraceRing, XkTraceCount);
    if (XkTraceRing) {
        ULONG count = XkTraceCount;
        for (ULONG k = count > 30 ? count - 30 : 0; k < count; k++) {
            volatile ULONG *e = XkTraceRing[k % XK_TRACE_RING];
            XK_SERIAL("    call %lu: ordinal %lu -> %#lx, from %#lx args %#lx %#lx %#lx\n", k, e[0], e[6], e[1], e[3], e[4], e[5]);
        }
    }
#endif
    BugCheckParameters[0] = P1;
    BugCheckParameters[1] = P2;
    BugCheckParameters[2] = P3;
    BugCheckParameters[3] = P4;
    LastBugCheckCode = BugCheckCode;
    KiBugCheckData[0] = BugCheckCode;
    for (int i = 0; i < 4; i++)
        KiBugCheckData[i + 1] = BugCheckParameters[i];
    post(0xBC);
#ifndef XK_HOST_TEST
    {
        const ULONG_PTR parameters[4] = {P1, P2, P3, P4};
        user_interface::ShowBugCheck(BugCheckCode, parameters);
    }
#endif
    debugger::WaitAfterBugCheck(); // a debugger can attach and look; without one the processor halts
}

XBAPI void NTAPI KeBugCheck(ULONG BugCheckCode) {
    KeBugCheckEx(BugCheckCode, 0, 0, 0, 0);
}

// A thread's system routine returned instead of terminating the thread (reference: bugcheck 0x0E).
extern "C" void KiThreadReturned() {
    KeBugCheck(0x0E);
}

} // namespace xk::core
