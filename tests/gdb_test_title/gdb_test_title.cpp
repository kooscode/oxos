// OXOS gdb test title (XODK): code with known names for tests/gdb_test.py, which drives the kernel's GDB stub (GDB=1 builds, kernel/src/debugger) over
// xemu's serial port. A function to break in, a variable to watch, floating-point work, a debug line per round, and an access violation at the end of the
// fourth round (GdbTestCrashRound). On the test's request (GdbTestRequest) it also calls the kernel's breakpoint export, makes an access violation that its
// own handler takes, loads and unloads a section that is not preloaded, and calls itself until its stack is used up. The names are C names (extern "C"), so the test finds them in the symbol table
// as _StepGdbTest and _GdbTestCounter. Each round also busy-loops 20 ms in a nested call chain for the sampling profiler's tests.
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

// --- What the test asks for

extern "C" {
// The request the title serves next, once, after its round's debug line (the test writes it while the title is stopped): 1 calls DbgBreakPoint, 2 makes
// an access violation under a handler that skips it, 3 loads the section that is not preloaded, calls its function and unloads it, twice, 4 uses up
// the stack (GdbTestOverflow): the console's double fault, which nothing comes back from.
volatile int GdbTestRequest;
// How many requests the title has served: the test sees that the title went on after each.
volatile int GdbTestRequestsServed;
// What GdbTestOnDemand returned last: its calls are not optimised away.
volatile int GdbTestOnDemandResult;

// Calls itself until the thread's stack is used up: each call takes a kilobyte (below the size the compiler probes the stack for, so the stack ends
// inside this function). It never returns.
__attribute__((noinline)) int GdbTestOverflow(int Depth) {
    volatile char frame[1024];
    frame[0] = static_cast<char>(Depth);
    return GdbTestRequest == -1 ? 0 : GdbTestOverflow(Depth + 1) + frame[0];
}

// Busy-loops ~20 ms, four calls deep with 256-byte frames: title-code samples for the sampling profiler, with return addresses beyond the dense stack
// words (stack scan, spec/oxos_internal/52 §4.8).
__attribute__((noinline)) int GdbTestBusy(int Depth) {
    volatile char frame[256];
    frame[0] = static_cast<char>(Depth);
    if (Depth > 0)
        return GdbTestBusy(Depth - 1) + frame[0];
    unsigned long long end = __builtin_ia32_rdtsc() + 20 * 733333ULL;
    while (__builtin_ia32_rdtsc() < end)
        frame[1] = 0;
    return frame[0];
}

// Called after every request: where the test's breakpoint waits for the title to be through with one.
__attribute__((noinline)) void NoteGdbTestRequestServed() {
    GdbTestRequestsServed = GdbTestRequestsServed + 1;
}

// In a section of its own, which the test marks as not preloaded in the XBE: its pages are there only between XeLoadSection and XeUnloadSection.
__attribute__((noinline, section("ondem"))) int GdbTestOnDemand(int Value) {
    return Value + 1;
}

// The handler of GdbTestFaultUnderHandler's frame: the thread goes on after the faulting write (CONTEXT.Eip, at 0x224). Returns 0, "continue execution".
extern char GdbTestFaultAfter[];
int GdbTestSkipFault(void *Record, void *Frame, void *Context, void *Dispatcher) {
    *reinterpret_cast<ULONG *>(static_cast<UCHAR *>(Context) + 0x224) = reinterpret_cast<ULONG>(GdbTestFaultAfter);
    return 0;
}

// An access violation (the write to address 0x10 at GdbTestFaultAt) under a frame handler of its own, GdbTestSkipFault, on the thread's handler list (fs:0).
void GdbTestFaultUnderHandler();
}
__asm__(".text\n"
        ".globl _GdbTestFaultUnderHandler, _GdbTestFaultAt, _GdbTestFaultAfter\n"
        "_GdbTestFaultUnderHandler:\n"
        "    pushl $_GdbTestSkipFault\n"
        "    pushl %fs:0\n"
        "    movl %esp, %fs:0\n"
        "_GdbTestFaultAt:\n"
        "    movl $1, 0x10\n"
        "_GdbTestFaultAfter:\n"
        "    popl %fs:0\n"
        "    addl $4, %esp\n"
        "    ret\n");

// The header of the title's section that holds Address (the XBE header at 0x10000: the count at 0x11C, the headers' address at 0x120; each 0x38 bytes,
// its address and size in the second and third word), or null.
static XBE_SECTION_HEADER *FindSection(const void *Address) {
    auto image = reinterpret_cast<const UCHAR *>(0x10000);
    ULONG count = *reinterpret_cast<const ULONG *>(image + 0x11C);
    auto headers = *reinterpret_cast<ULONG *const *>(image + 0x120);
    for (ULONG i = 0; i < count; i++) {
        ULONG *header = headers + i * (0x38 / sizeof(ULONG));
        if (reinterpret_cast<ULONG>(Address) - header[1] < header[2])
            return reinterpret_cast<XBE_SECTION_HEADER *>(header);
    }
    return nullptr;
}

static void ServeGdbTestRequest(int Request) {
    if (Request == 1) {
        DbgBreakPoint();
    } else if (Request == 2) {
        GdbTestFaultUnderHandler();
    } else if (Request == 4) {
        GdbTestOverflow(1);
    } else if (Request == 3) {
        XBE_SECTION_HEADER *section = FindSection(reinterpret_cast<const void *>(&GdbTestOnDemand));
        for (int i = 0; section && i < 2; i++) {
            if (XeLoadSection(section) >= 0) {
                GdbTestOnDemandResult = GdbTestOnDemand(i);
                XeUnloadSection(section);
            }
        }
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

// The kernel's debugger flags as a title reads them (data exports 88 and 89): KdDebuggerEnabled in the tens, KdDebuggerNotPresent in the ones.
static int KernelDebuggerFlags() {
    auto enabled = static_cast<const volatile UCHAR *>(FindKernelExport(88)), notPresent = static_cast<const volatile UCHAR *>(FindKernelExport(89));
    return enabled && notPresent ? *enabled * 10 + *notPresent : 99;
}

alignas(8) static UCHAR GdbTestEvents[2][16]; // KEVENT is opaque in the SDK; the kernel's is 16 bytes (kernel/src/core/core.h)

// Two more threads for the thread list and switch records (OXOS-THREADS?, OXOS-SWITCHES?): each wakes every 2 ms, so its context switches rise. Written
// by the test (OXOS-MEMW) to 1, they hand an event back and forth 1,000 times, then set it to 2. The start routine is a C symbol, so the test finds its
// address in the title's symbol table (the threads' start= token).
extern "C" {
volatile int GdbTestThreadTicks[2];
volatile int GdbTestHandoff; // 1: hand the event back and forth; 2 when both threads are done
volatile int GdbTestHandoffDone;
void NTAPI GdbTestExtraThread(PVOID Context) {
    int index = (int)(ULONG_PTR)Context, other = index ^ 1;
    auto mine = reinterpret_cast<PKEVENT>(GdbTestEvents[index]);
    auto theirs = reinterpret_cast<PKEVENT>(GdbTestEvents[other]);
    LARGE_INTEGER wait;
    wait.QuadPart = -2 * 10000LL; // 2 ms
    bool handedOff = false;
    for (;;) {
        if (GdbTestHandoff == 1 && !handedOff) {
            handedOff = true;
            if (index == 1)
                KeSetEvent(theirs, 0, FALSE); // wake thread 0 first
            for (int n = 0; n < 500; n++) {
                KeWaitForSingleObject(mine, (KWAIT_REASON)6 /* UserRequest */, KernelMode, FALSE, nullptr);
                KeSetEvent(theirs, 0, FALSE);
            }
            if (__atomic_add_fetch(&GdbTestHandoffDone, 1, __ATOMIC_SEQ_CST) == 2)
                GdbTestHandoff = 2;
            continue;
        }
        GdbTestThreadTicks[index]++;
        KeDelayExecutionThread(KernelMode, FALSE, &wait);
    }
}
}

int main() {
    for (int index = 0; index < 2; index++)
        KeInitializeEvent(reinterpret_cast<PKEVENT>(GdbTestEvents[index]), (EVENT_TYPE)1 /* SynchronizationEvent */, FALSE);
    for (int index = 0; index < 2; index++) {
        HANDLE thread = nullptr;
        PsCreateSystemThread(&thread, nullptr, reinterpret_cast<PVOID>(GdbTestExtraThread), reinterpret_cast<PVOID>((ULONG_PTR)index), FALSE);
    }
    for (int round = 0;; round++) {
        int result = StepGdbTest(round);
        DbgPrint("gdb test: round %d result %d kd %02d debugger %08lx\n", round, result, KernelDebuggerFlags(), DebuggerState());
        while (int request = GdbTestRequest) {
            GdbTestRequest = 0;
            ServeGdbTestRequest(request);
            NoteGdbTestRequestServed();
        }
        if (round >= GdbTestCrashRound) {
            volatile int *nothing = reinterpret_cast<volatile int *>(0x10);
            *nothing = 1; // an access violation: the stub's exception stop
        }
        GdbTestBusy(3);
        LARGE_INTEGER wait;
        wait.QuadPart = -100 * 10000LL; // 100 ms
        KeDelayExecutionThread(KernelMode, FALSE, &wait);
    }
}
