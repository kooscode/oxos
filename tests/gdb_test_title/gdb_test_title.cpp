// OXOS gdb test title (XODK): code with known names for tests/gdb_test.py, which drives the kernel's GDB stub (GDB=1 builds, kernel/src/debugger) over
// xemu's serial port. A function to break in, a variable to watch, floating-point work, a debug line per round, and an access violation at the end of the
// fourth round (GdbTestCrashRound). The names are C
// names (extern "C"), so the test finds them in the symbol table as _StepGdbTest and _GdbTestCounter.
#include <oxos_kernel.h>

extern "C" {
// Written and read by StepGdbTest: the target of the test's watchpoints.
volatile int GdbTestCounter;
// Halved and added to every round, after the counter: floating-point work, so from then on the thread owns the FPU and the stub reads its float registers
// from the processor (before it, from the thread's save area).
volatile float GdbTestAverage;
// The round whose end makes the access violation: 3, unless the test moves it (it lets the title run on without gdb for a while, then brings it back).
volatile int GdbTestCrashRound = 3;

// One round: adds Value to the counter and the average, returns twice the counter. Not inlined, so the test's breakpoint at its address is hit every round.
__attribute__((noinline)) int StepGdbTest(int Value) {
    GdbTestCounter += Value;
    GdbTestAverage = GdbTestAverage * 0.5f + static_cast<float>(Value);
    return GdbTestCounter * 2;
}
}

// The running kernel's export Ordinal, found in its export table (0x80010000), or null: the title runs under kernels without OXOS's exports too.
static void *FindKernelExport(ULONG Ordinal) {
    auto base = reinterpret_cast<const UCHAR *>(0x80010000);
    const UCHAR *pe = base + *reinterpret_cast<const ULONG *>(base + 0x3C);
    const UCHAR *exports = base + *reinterpret_cast<const ULONG *>(pe + 24 + 96);
    ULONG first = *reinterpret_cast<const ULONG *>(exports + 16), count = *reinterpret_cast<const ULONG *>(exports + 20);
    if (Ordinal < first || Ordinal - first >= count)
        return nullptr;
    ULONG rva = reinterpret_cast<const ULONG *>(base + *reinterpret_cast<const ULONG *>(exports + 28))[Ordinal - first];
    return rva ? const_cast<UCHAR *>(base + rva) : nullptr;
}

// The extension list's entry as exports 440-441 give it (spec/oxos_internal/34 §4.5; the fields this test reads, then the rest).
struct EXTENSION_INFO {
    ULONG Size;
    char Name[32];
    char File[64];
    char Version[24];
    ULONG State;
    ULONG Reason;
    LONG Status;
    PVOID Base;
    ULONG ImageSize;
};

// oxos_gdb's State in the extension list (its own bits: spec/oxos_internal/51 §3.5), or 0xFFFFFFFF when the list has no oxos_gdb (a GDB=1 kernel).
static ULONG DebuggerState() {
    auto count = reinterpret_cast<ULONG (*)()>(FindKernelExport(440));
    auto info = reinterpret_cast<BOOLEAN (*)(ULONG, EXTENSION_INFO *)>(FindKernelExport(441));
    for (ULONG i = 0; count && info && i < count(); i++) {
        EXTENSION_INFO entry = {sizeof(entry)};
        if (info(i, &entry) && __builtin_strcmp(entry.Name, "oxos_gdb") == 0)
            return entry.State;
    }
    return 0xFFFFFFFF;
}

int main() {
    for (int round = 0;; round++) {
        int result = StepGdbTest(round);
        DbgPrint("gdb test: round %d result %d debugger %08lx\n", round, result, DebuggerState());
        if (round >= GdbTestCrashRound) {
            volatile int *nothing = reinterpret_cast<volatile int *>(0x10);
            *nothing = 1; // an access violation: the stub's exception stop
        }
        LARGE_INTEGER wait;
        wait.QuadPart = -100 * 10000LL; // 100 ms
        KeDelayExecutionThread(KernelMode, FALSE, &wait);
    }
}
