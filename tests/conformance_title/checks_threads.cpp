// tests/conformance_title: the scheduler's checks (Ke*, Ps*, and the thread calls of Nt*): how long waits and timers take, in clock ticks and rounded half
// milliseconds, the clocks' rates, priorities, suspend counts, yields, DPCs, IRQL and the floating-point state.
#include "conformance.h"

#include <initializer_list>

namespace conformance {
namespace {

// --- A thread that waits until it is released

struct WAITER {
    HANDLE Release;            // the event it waits for
    volatile PKTHREAD Thread;  // its thread object, once it runs
    volatile ULONG Started;    // 1 once it runs
    volatile ULONG Finished;   // 1 once its wait is over
};

void WaitForRelease(void *context) {
    auto waiter = static_cast<WAITER *>(context);
    waiter->Thread = KeGetCurrentThread();
    waiter->Started = 1;
    NtWaitForSingleObject(waiter->Release, FALSE, nullptr);
    waiter->Finished = 1;
}

// Starts a waiter's thread and waits until it is inside its wait; nullptr when the thread does not start.
HANDLE StartWaiter(WAITER &waiter, bool suspended = false) {
    waiter = {};
    waiter.Release = CreateEvent(NOTIFICATION_EVENT);
    HANDLE thread = StartThread(WaitForRelease, &waiter, suspended);
    for (ULONG i = 0; thread && !suspended && !waiter.Started && i < 1000; i++)
        SleepMilliseconds(1);
    if (thread && !suspended)
        SleepMilliseconds(2);
    return thread;
}

// Releases a waiter's thread and waits for it to end; the wait's status.
NTSTATUS FinishWaiter(WAITER &waiter, HANDLE thread) {
    NtSetEvent(waiter.Release, nullptr);
    NTSTATUS status = JoinThread(thread);
    CloseHandle(waiter.Release);
    return status;
}

// --- How long waits take

// What repeating one wait showed: the middle duration in half milliseconds, and the most common number of clock ticks (KeTickCount) it took.
struct TIMING {
    ULONG HalfMilliseconds;
    ULONG Ticks;
};

// Times wait(context) often enough that one slow run of the emulator does not show. The first call is not timed: it puts the start of the others just after a
// clock tick.
TIMING MeasureWait(void (*wait)(void *context), void *context) {
    constexpr ULONG SAMPLES = 41;
    ULONG durations[SAMPLES], ticks[SAMPLES];
    wait(context);
    for (ULONG i = 0; i < SAMPLES; i++) {
        LONGLONG start = KeQueryPerformanceCounter().QuadPart;
        ULONG tick = KeTickCount;
        wait(context);
        ticks[i] = KeTickCount - tick;
        durations[i] = ConvertCounterToHalfMilliseconds(KeQueryPerformanceCounter().QuadPart - start);
    }
    return {FindMedian(durations, SAMPLES), FindMostCommon(ticks, SAMPLES)};
}

void RecordTiming(const TIMING &timing) {
    Record(timing.HalfMilliseconds);
    Record(timing.Ticks);
}

// The event the timed waits wait on, never signalled.
HANDLE NeverSignalled;

void DelayFor(void *milliseconds) {
    SleepMilliseconds(static_cast<LONG>(reinterpret_cast<ULONG>(milliseconds)));
}

void WaitWithTimeout(void *milliseconds) {
    LARGE_INTEGER timeout = MakeInterval(static_cast<LONG>(reinterpret_cast<ULONG>(milliseconds)));
    NtWaitForSingleObject(NeverSignalled, FALSE, &timeout);
}

void WaitUntilSystemTime(void *milliseconds) {
    LARGE_INTEGER due;
    KeQuerySystemTime(&due);
    due.QuadPart += 10000LL * reinterpret_cast<ULONG>(milliseconds);
    NtWaitForSingleObject(NeverSignalled, FALSE, &due);
}

void WaitForTimer(void *timer) {
    LARGE_INTEGER timeout = MakeInterval(1000);
    NtWaitForSingleObject(timer, FALSE, &timeout);
}

void CheckDelayGranularity() {
    RecordTiming(MeasureWait(DelayFor, reinterpret_cast<void *>(1)));
    RecordTiming(MeasureWait(DelayFor, reinterpret_cast<void *>(2)));
    RecordTiming(MeasureWait(DelayFor, reinterpret_cast<void *>(10)));
    LARGE_INTEGER interval = {};
    Record(KeDelayExecutionThread(KernelMode, FALSE, &interval));
    interval = MakeInterval(1);
    Record(KeDelayExecutionThread(KernelMode, TRUE, &interval));
}

void CheckWaitTimeoutGranularity() {
    NeverSignalled = CreateEvent(NOTIFICATION_EVENT);
    Record(NeverSignalled != nullptr);
    if (!NeverSignalled)
        return;
    LARGE_INTEGER timeout = MakeInterval(5);
    Record(NtWaitForSingleObject(NeverSignalled, FALSE, &timeout));
    RecordTiming(MeasureWait(WaitWithTimeout, reinterpret_cast<void *>(1)));
    RecordTiming(MeasureWait(WaitWithTimeout, reinterpret_cast<void *>(5)));
    RecordTiming(MeasureWait(WaitUntilSystemTime, reinterpret_cast<void *>(5)));
    CloseHandle(NeverSignalled);
}

void CheckPeriodicTimer() {
    HANDLE timer = nullptr;
    Record(NtCreateTimer(&timer, nullptr, SYNCHRONIZATION_EVENT));
    if (!timer)
        return;
    LARGE_INTEGER due = MakeInterval(16);
    Record(NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, FALSE, 16, nullptr));
    RecordTiming(MeasureWait(WaitForTimer, timer));
    BOOLEAN state = 0x55;
    Record(NtCancelTimer(timer, &state));
    Record(state);
    due = MakeInterval(3);
    NtSetTimerEx(timer, &due, nullptr, KernelMode, nullptr, FALSE, 3, nullptr);
    RecordTiming(MeasureWait(WaitForTimer, timer));
    NtCancelTimer(timer, nullptr);
    CloseHandle(timer);
}

void CheckClockRates() {
    constexpr ULONG TICKS = 50;
    Record(KeQueryPerformanceFrequency().LowPart);
    Record(KeQueryPerformanceFrequency().HighPart);
    ULONG tick = KeTickCount;
    while (KeTickCount == tick) {
        // until the clock ticks: the counts below start on a tick's edge
    }
    tick = KeTickCount;
    ULONGLONG interruptTime = KeQueryInterruptTime();
    LARGE_INTEGER systemTime, systemTimeEnd;
    KeQuerySystemTime(&systemTime);
    LONGLONG counter = KeQueryPerformanceCounter().QuadPart;
    while (KeTickCount - tick < TICKS) {
        // until the clock has ticked TICKS times
    }
    ULONG halfMilliseconds = ConvertCounterToHalfMilliseconds(KeQueryPerformanceCounter().QuadPart - counter);
    KeQuerySystemTime(&systemTimeEnd);
    Record(static_cast<ULONG>((KeQueryInterruptTime() - interruptTime) / TICKS));
    Record(static_cast<ULONG>((systemTimeEnd.QuadPart - systemTime.QuadPart) / TICKS));
    Record((halfMilliseconds + TICKS / 2) / TICKS);
}

// --- Threads

// What the thread started with PsCreateSystemThread was given.
volatile ULONG PlainThreadContext;

void NTAPI RunPlainThread(PVOID context) {
    PlainThreadContext = reinterpret_cast<ULONG>(context);
}

void NTAPI EndPlainThread(PVOID context) {
    PlainThreadContext = reinterpret_cast<ULONG>(context);
    PsTerminateSystemThread(0x1234);
}

void CheckThreadCreateAndWait() {
    for (auto routine : {RunPlainThread, EndPlainThread}) {
        HANDLE thread = nullptr, id = nullptr;
        PlainThreadContext = 0;
        Record(PsCreateSystemThread(&thread, &id, reinterpret_cast<PVOID>(routine), reinterpret_cast<PVOID>(0x77), FALSE));
        Record(thread != nullptr);
        Record(id != nullptr);
        if (!thread)
            continue;
        LARGE_INTEGER timeout = MakeInterval(5000);
        Record(NtWaitForSingleObject(thread, FALSE, &timeout));
        Record(PlainThreadContext);
        LARGE_INTEGER noWait = {};
        Record(NtWaitForSingleObject(thread, FALSE, &noWait));
        Record(NtClose(thread));
    }
}

void CheckPriorities() {
    WAITER waiter;
    HANDLE handle = StartWaiter(waiter);
    Record(handle && waiter.Thread);
    if (!handle || !waiter.Thread)
        return;
    PKTHREAD thread = waiter.Thread;
    Record(KeQueryBasePriorityThread(thread));
    Record(KeQueryBasePriorityThread(KeGetCurrentThread()));
    for (LONG increment : {1, 2, 15, 16, -15, -16, 8, 0}) {
        Record(KeSetBasePriorityThread(thread, increment));
        Record(KeQueryBasePriorityThread(thread));
    }
    for (LONG priority : {10, 31, 1, 8}) {
        Record(KeSetPriorityThread(thread, priority));
        Record(KeQueryBasePriorityThread(thread));
    }
    Record(KeSetDisableBoostThread(thread, TRUE));
    Record(KeSetDisableBoostThread(thread, FALSE));
    Record(KeSetDisableBoostThread(thread, FALSE));
    Record(FinishWaiter(waiter, handle));
}

void CheckSuspendAndResume() {
    WAITER waiter;
    HANDLE thread = StartWaiter(waiter);
    Record(thread != nullptr);
    if (!thread)
        return;
    ULONG previous = 0x5555;
    Record(NtSuspendThread(thread, &previous));
    Record(previous);
    Record(NtSuspendThread(thread, &previous));
    Record(previous);
    Record(NtResumeThread(thread, &previous));
    Record(previous);
    Record(NtResumeThread(thread, &previous));
    Record(previous);
    previous = 0x5555;
    Record(NtResumeThread(thread, &previous));
    Record(previous);

    // A suspended thread whose wait is over does not go on until it is resumed.
    NtSuspendThread(thread, nullptr);
    NtSetEvent(waiter.Release, nullptr);
    SleepMilliseconds(50);
    Record(waiter.Finished);
    Record(NtResumeThread(thread, nullptr));
    Record(JoinThread(thread));
    Record(waiter.Finished);
    CloseHandle(waiter.Release);

    // A thread created suspended.
    thread = StartWaiter(waiter, true);
    Record(thread != nullptr);
    if (!thread)
        return;
    SleepMilliseconds(30);
    Record(waiter.Started);
    previous = 0x5555;
    Record(NtResumeThread(thread, &previous));
    Record(previous);
    Record(FinishWaiter(waiter, thread));
    Record(NtResumeThread(reinterpret_cast<HANDLE>(0x12345678), &previous));
}

// A thread suspended until the kernel refuses, then resumed as often.
void CheckSuspendCountLimit() {
    constexpr ULONG MOST = 300;
    WAITER waiter;
    HANDLE thread = StartWaiter(waiter);
    Record(thread != nullptr);
    if (!thread)
        return;
    ULONG suspended = 0, previous = 0, lastPrevious = 0;
    NTSTATUS status = STATUS_SUCCESS;
    for (; suspended < MOST; suspended++) {
        status = NtSuspendThread(thread, &previous);
        if (!NT_SUCCESS(status))
            break;
        lastPrevious = previous;
    }
    Record(suspended);
    Record(status);
    Record(lastPrevious);
    ULONG resumed = 0;
    for (; resumed < MOST; resumed++) {
        previous = 0;
        if (!NT_SUCCESS(NtResumeThread(thread, &previous)) || previous == 0)
            break;
    }
    Record(resumed);
    Record(FinishWaiter(waiter, thread));
}

void NTAPI IgnoreApc(PVOID, PVOID, PVOID) {
    // queued to a thread that has ended: it never runs
}

// Calls on the handle of a thread that has ended.
void CheckEndedThread() {
    WAITER waiter;
    HANDLE thread = StartWaiter(waiter);
    Record(thread != nullptr);
    if (!thread)
        return;
    NtSetEvent(waiter.Release, nullptr);
    LARGE_INTEGER timeout = MakeInterval(5000);
    Record(NtWaitForSingleObject(thread, FALSE, &timeout));
    ULONG previous = 0x5555;
    Record(NtSuspendThread(thread, &previous));
    Record(previous);
    previous = 0x5555;
    Record(NtResumeThread(thread, &previous));
    Record(previous);
    Record(NtQueueApcThread(thread, IgnoreApc, nullptr, nullptr, nullptr));
    NtClose(thread);
    CloseHandle(waiter.Release);
}

void CheckYield() {
    constexpr ULONG MOST_POLLS = 256;
    HANDLE never = CreateEvent(NOTIFICATION_EVENT);
    Record(never != nullptr);
    if (!never)
        return;

    // With a thread of the same priority ready to run, and without.
    WAITER waiter = {};
    waiter.Release = CreateEvent(NOTIFICATION_EVENT);
    SleepMilliseconds(1);
    HANDLE thread = StartThread(WaitForRelease, &waiter);
    Record(waiter.Started);
    Record(NtYieldExecution());
    Record(waiter.Started);
    SleepMilliseconds(2);
    Record(NtYieldExecution());
    if (thread)
        FinishWaiter(waiter, thread);

    // Waits that never block, until a thread of the same priority has run: the count when it is small, all ones when it takes many.
    waiter = {};
    waiter.Release = CreateEvent(NOTIFICATION_EVENT);
    SleepMilliseconds(1);
    thread = StartThread(WaitForRelease, &waiter);
    ULONG polls = 0;
    LARGE_INTEGER noWait = {};
    for (; !waiter.Started && polls < 4000000; polls++)
        NtWaitForSingleObject(never, FALSE, &noWait);
    Record(polls <= MOST_POLLS ? polls : 0xFFFFFFFF);
    if (thread)
        FinishWaiter(waiter, thread);
    CloseHandle(never);
}

// --- DPCs and IRQL

// Calls a kernel function that takes no arguments with all ones in EAX, and returns all 32 bits it leaves there: the bits a function that answers in fewer
// leaves alone show.
ULONG CallWithFilledEax(void *function) {
    ULONG result;
    __asm__ volatile("movl $0xFFFFFFFF, %%eax\n\tcall *%%esi" : "=&a"(result) : "S"(function) : "ecx", "edx", "memory", "cc");
    return result;
}

// What the DPC routine saw: that it ran, KeIsExecutingDpc's answer (all 32 bits), the IRQL and its context argument.
volatile ULONG DpcRan;
volatile ULONG DpcIsExecuting;
volatile ULONG DpcIrql;
volatile ULONG DpcContext;

void NTAPI RecordInDpc(PKDPC, PVOID context, PVOID, PVOID) {
    DpcIsExecuting = CallWithFilledEax(reinterpret_cast<void *>(&KeIsExecutingDpc));
    DpcIrql = KeGetCurrentIrql();
    DpcContext = reinterpret_cast<ULONG>(context);
    DpcRan = 1;
}

void CheckIsExecutingDpc() {
    // The kernel's DPC object: 0x1C bytes, which only the kernel reads.
    alignas(8) static UCHAR storage[64];
    auto dpc = reinterpret_cast<PKDPC>(storage);
    Record(CallWithFilledEax(reinterpret_cast<void *>(&KeIsExecutingDpc)));
    KeInitializeDpc(dpc, RecordInDpc, reinterpret_cast<PVOID>(0x1234));
    DpcRan = 0;
    Record(KeInsertQueueDpc(dpc, nullptr, nullptr));
    for (ULONG i = 0; !DpcRan && i < 100; i++)
        SleepMilliseconds(1);
    Record(DpcRan);
    // Inside a DPC the answer's value is the kernel's own business: recorded is which of its parts are not zero.
    Record(DpcIsExecuting != 0);
    Record((DpcIsExecuting & 0xFF) != 0);
    Record((DpcIsExecuting & 0xFFFFFF00) != 0);
    Record(DpcIrql);
    Record(DpcContext);

    // Queued twice and taken back while DPCs cannot run.
    DpcRan = 0;
    KIRQL irql = KeRaiseIrqlToDpcLevel();
    BOOLEAN first = KeInsertQueueDpc(dpc, nullptr, nullptr);
    BOOLEAN second = KeInsertQueueDpc(dpc, nullptr, nullptr);
    BOOLEAN removed = KeRemoveQueueDpc(dpc);
    BOOLEAN removedAgain = KeRemoveQueueDpc(dpc);
    KfLowerIrql(irql);
    Record(first);
    Record(second);
    Record(removed);
    Record(removedAgain);
    SleepMilliseconds(2);
    Record(DpcRan);
}

void CheckIrql() {
    Record(KeGetCurrentIrql());
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KIRQL raised = KeGetCurrentIrql();
    KfLowerIrql(old);
    Record(old);
    Record(raised);
    Record(KeGetCurrentIrql());
    old = KfRaiseIrql(1);
    raised = KeGetCurrentIrql();
    KfLowerIrql(old);
    Record(old);
    Record(raised);
    old = KeRaiseIrqlToSynchLevel();
    raised = KeGetCurrentIrql();
    KfLowerIrql(old);
    Record(old);
    Record(raised);
    Record(KeGetCurrentIrql());
}

// --- The floating-point state

USHORT ReadX87ControlWord() {
    USHORT word;
    __asm__ volatile("fnstcw %0" : "=m"(word));
    return word;
}

void WriteX87ControlWord(USHORT word) {
    __asm__ volatile("fldcw %0" : : "m"(word));
}

ULONG ReadSseControlWord() {
    ULONG word;
    __asm__ volatile("stmxcsr %0" : "=m"(word));
    return word;
}

void WriteSseControlWord(ULONG word) {
    __asm__ volatile("ldmxcsr %0" : : "m"(word));
}

void CheckFloatStateSaveRestore() {
    // Control words no default has: every exception masked, rounding towards zero.
    constexpr USHORT X87_ROUND_TO_ZERO = 0x0F7F;
    constexpr ULONG SSE_ROUND_TO_ZERO = 0x7F80;
    USHORT x87 = ReadX87ControlWord();
    ULONG sse = ReadSseControlWord();
    Record(x87);
    Record(sse);
    WriteX87ControlWord(X87_ROUND_TO_ZERO);
    WriteSseControlWord(SSE_ROUND_TO_ZERO);

    // The kernel's save block: 0x18 bytes, which only the kernel reads.
    alignas(16) static UCHAR storage[64];
    auto save = reinterpret_cast<KFLOATING_SAVE_ *>(storage);
    NTSTATUS status = KeSaveFloatingPointState(save);
    Record(status);
    Record(ReadX87ControlWord());
    Record(ReadSseControlWord());
    if (NT_SUCCESS(status)) {
        WriteX87ControlWord(0x037F);
        WriteSseControlWord(0x1F80);
        Record(KeRestoreFloatingPointState(save));
        Record(ReadX87ControlWord());
        Record(ReadSseControlWord());
    }
    WriteX87ControlWord(x87);
    WriteSseControlWord(sse);
}

const CHECK CHECKS[] = {
    {"ke.delay.granularity",
     "delay_1_ms_half_ms,delay_1_ms_ticks,delay_2_ms_half_ms,delay_2_ms_ticks,delay_10_ms_half_ms,delay_10_ms_ticks,delay_zero_status,"
     "alertable_delay_status",
     CheckDelayGranularity},
    {"ke.wait.timeout_granularity",
     "created,timeout_status,wait_1_ms_half_ms,wait_1_ms_ticks,wait_5_ms_half_ms,wait_5_ms_ticks,until_time_5_ms_half_ms,until_time_5_ms_ticks",
     CheckWaitTimeoutGranularity},
    {"ke.timer.periodic",
     "create_status,set_status,period_16_ms_half_ms,period_16_ms_ticks,cancel_status,cancel_was_signalled,period_3_ms_half_ms,period_3_ms_ticks",
     CheckPeriodicTimer},
    {"ke.clock.rates", "counter_frequency,counter_frequency_high,interrupt_time_per_tick,system_time_per_tick,half_ms_per_tick", CheckClockRates},
    {"ke.thread.create_and_wait",
     "returning_create_status,returning_handle,returning_id,returning_wait_status,returning_context,returning_wait_again,returning_close_status,"
     "ending_create_status,ending_handle,ending_id,ending_wait_status,ending_context,ending_wait_again,ending_close_status",
     CheckThreadCreateAndWait},
    {"ke.priority.base_and_priority",
     "started,base_when_new,own_base,set_base_1_returns,base_after_1,set_base_2_returns,base_after_2,set_base_15_returns,base_after_15,set_base_16_returns,"
     "base_after_16,set_base_minus_15_returns,base_after_minus_15,set_base_minus_16_returns,base_after_minus_16,set_base_8_returns,base_after_8,"
     "set_base_0_returns,base_after_0,set_priority_10_returns,base_after_priority_10,set_priority_31_returns,base_after_priority_31,"
     "set_priority_1_returns,base_after_priority_1,set_priority_8_returns,base_after_priority_8,disable_boost_returns,enable_boost_returns,"
     "enable_boost_again_returns,thread_ended_status",
     CheckPriorities},
    {"ke.suspend.counts",
     "started,suspend_status,suspend_previous,suspend_again_status,suspend_again_previous,resume_status,resume_previous,resume_again_status,"
     "resume_again_previous,resume_not_suspended_status,resume_not_suspended_previous,finished_while_suspended,resume_no_previous_status,"
     "thread_ended_status,finished_after_resume,created_suspended,started_while_suspended,first_resume_status,first_resume_previous,"
     "suspended_thread_ended_status,resume_invalid_handle_status",
     CheckSuspendAndResume},
    {"ke.yield", "created,started_before_yield,yield_status,started_after_yield,yield_alone_status,polls_until_other_thread_ran", CheckYield},
    {"ke.is_executing_dpc",
     "at_thread_level,queued,dpc_ran,in_dpc_not_zero,in_dpc_low_byte_not_zero,in_dpc_upper_bits_not_zero,irql_in_dpc,context_in_dpc,insert_at_dpc_level,"
     "insert_again,remove,remove_again,ran_after_remove",
     CheckIsExecutingDpc},
    {"ke.irql.raise_and_lower",
     "at_start,dpc_level_old,dpc_level_raised,after_lower,level_1_old,level_1_raised,synch_level_old,synch_level_raised,at_end", CheckIrql},
    {"ke.float_state.save_and_restore",
     "x87_control_at_start,sse_control_at_start,save_status,x87_control_after_save,sse_control_after_save,restore_status,x87_control_after_restore,"
     "sse_control_after_restore",
     CheckFloatStateSaveRestore},
    {"ke.thread.ended",
     "started,thread_ended_status,suspend_status,suspend_previous,resume_status,resume_previous,queue_apc_status", CheckEndedThread, LATE},
    {"ke.suspend.count_limit", "started,suspends_accepted,refusing_status,last_previous,resumes_needed,thread_ended_status", CheckSuspendCountLimit, LATE},
};

} // namespace

const CHECK_BLOCK ThreadChecks = {CHECKS, sizeof(CHECKS) / sizeof(CHECKS[0])};

} // namespace conformance
