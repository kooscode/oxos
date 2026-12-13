// Test extension (spec/oxos_internal/53 §13): a crash on demand for the crash dump test (make test_crash_dump). When C:\OXOS\crash\crash_now exists it is
// deleted at once (the next boot does not crash again), a page is filled with a mark and its physical address logged, and crash_after_ms later the run loop
// crashes: crash_kind = bugcheck (KeBugCheckEx 0xC0DEDEAD), exception (a write to address 0: bug check 0x1E with the exception's frame), kernel (the kernel's
// memset given the address 0x10: the fault in kernel code, called from here) or dispatch (a write to address 0 at DISPATCH_LEVEL: bug check 0x0A). oxos_gdb,
// listed before it with save_crash_dump = yes, saves the dump.
#include <oxos_sdk.h>

namespace {

constexpr const char *TRIGGER = "\\Device\\Harddisk0\\Partition2\\OXOS\\crash\\crash_now";

bool Armed;          // the trigger was there: crash after crash_after_ms
ULONG ArmTick;       // KeTickCount at the start
ULONG CrashAfterMs;  // the setting
bool Exception;      // crash_kind = exception
bool InKernel;       // crash_kind = kernel
bool AtDispatch;     // crash_kind = dispatch
ULONG *Mark;         // the marked page (kept to the crash)

BOOLEAN ExtensionStart(void) {
    if (!oxos_file_exists(TRIGGER))
        return TRUE;
    oxos_file_delete(TRIGGER);
    CrashAfterMs = oxos_setting_number("crash_after_ms", 10000);
    const char *kind = oxos_setting("crash_kind");
    Exception = kind && strcasecmp(kind, "exception") == 0;
    InKernel = kind && strcasecmp(kind, "kernel") == 0;
    AtDispatch = kind && strcasecmp(kind, "dispatch") == 0;
    Mark = (ULONG *)MmAllocateContiguousMemoryEx(0x1000, 0, 0x03FFFFFF, 0x1000, PAGE_READWRITE);
    if (Mark) {
        for (ULONG i = 0; i < 0x400; i++)
            Mark[i] = 0x4B52414D ^ i; // "MARK" ^ its index
    }
    oxos_log("crash_now: mark at physical %#lx; %s in %lu ms", (unsigned long)(Mark ? (ULONG)MmGetPhysicalAddress(Mark) : 0),
             Exception ? "an exception" : InKernel ? "a fault in the kernel" : AtDispatch ? "a fault at DISPATCH_LEVEL" : "a bug check", CrashAfterMs);
    Armed = true;
    ArmTick = KeTickCount;
    return TRUE;
}

void ExtensionRunLoop(void) {
    if (!Armed || KeTickCount - ArmTick < CrashAfterMs)
        return;
    Armed = false;
    if (Exception)
        *(volatile ULONG *)0 = 1;
    if (InKernel)
        memset((void *)0x10, 0, 64); // no page at 0: the kernel's memset faults
    if (AtDispatch) {
        KfRaiseIrql(2); // DISPATCH_LEVEL
        *(volatile ULONG *)0 = 1;
    }
    KeBugCheckEx(0xC0DEDEAD, 1, 2, 3, 4);
}

} // namespace

OXOS_DEFINE_EXTENSION(.Name = "crash_now", .Version = "1.0.0", .Start = ExtensionStart, .RunLoop = ExtensionRunLoop);
