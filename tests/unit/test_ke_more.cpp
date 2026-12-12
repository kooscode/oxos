// More of the kernel core: alerts, boosts and priorities, time keeping, FPU state, process-level thread APIs, the RTC, and the rarer memory-manager entry
// points.
#include "kernel_test.h"
#include <core/core.h>
#include <memory/memory.h>
#include <objects/objects.h>

#include <atomic>
#include <vector>

using namespace xk; // the kernel's subsystems as storage::, memory::, ...

#define Prcb (KiPcr.PrcbData)

// --- Alerts and boosts

// KeTestAlertThread consumes a pending alert.
TEST(Alert, TestAlert) {
    EXPECT_FALSE(KeTestAlertThread(KernelMode));
    KeAlertThread(KeGetCurrentThread(), KernelMode);
    EXPECT_TRUE(KeTestAlertThread(KernelMode));
    EXPECT_FALSE(KeTestAlertThread(KernelMode));
}

// Alert-and-resume wakes a suspended alertable thread.
TEST(Alert, AlertResume) {
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    std::atomic<NTSTATUS> result{-1};
    PKTHREAD t = Spawn([&] { result = KeWaitForSingleObject(&e, Executive, KernelMode, TRUE, nullptr); });
    SleepMs(1);
    KeSuspendThread(t);
    EXPECT_EQ(KeAlertResumeThread(t), 1u);
    Join(t);
    EXPECT_EQ(result, STATUS_ALERTED);
}

// KeSetEventBoostPriority wakes the first waiter.
TEST(Boost, SetEventBoostPriority) {
    KEVENT e;
    KeInitializeEvent(&e, SynchronizationEvent, FALSE);
    PKTHREAD woken = nullptr;
    KeSetEventBoostPriority(&e, &woken);
    EXPECT_EQ(e.Header.SignalState, 1) << "no waiter: the event is set";
    KeResetEvent(&e);
    PKTHREAD t = Spawn([&] { KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, nullptr); });
    SleepMs(1);
    KeSetEventBoostPriority(&e, &woken);
    EXPECT_EQ(woken, t);
    EXPECT_EQ(e.Header.SignalState, 0);
    Join(t);
}

// The stock kernel's answers (the conformance title's ke.priority.base_and_priority), for a thread of the system process (base 8): an increment of 16 or
// more either way saturates and reads back as 16 or -16; a smaller one is added and kept inside 1 to 15; each set returns what the query gave before it.
TEST(Priority, BasePriorityAndSaturation) {
    std::atomic<bool> stop{false};
    PKTHREAD t = Spawn([&] {
        while (!stop)
            SleepMs(1);
    });
    EXPECT_EQ(KeQueryBasePriorityThread(t), 0) << "system process base 8, thread base 8";
    EXPECT_EQ(KeSetBasePriorityThread(t, 1), 0);
    EXPECT_EQ(KeQueryBasePriorityThread(t), 1);
    EXPECT_EQ(KeSetBasePriorityThread(t, 2), 1);
    EXPECT_EQ(t->BasePriority, 10);
    EXPECT_EQ(KeQueryBasePriorityThread(t), 2);
    EXPECT_EQ(KeSetBasePriorityThread(t, 15), 2);
    EXPECT_EQ(t->BasePriority, 15) << "8 + 15 stops at the top of the class";
    EXPECT_EQ(KeQueryBasePriorityThread(t), 7) << "not saturated: the difference to the process's base";
    EXPECT_EQ(KeSetBasePriorityThread(t, 16), 7);
    EXPECT_EQ(t->BasePriority, 15);
    EXPECT_EQ(KeQueryBasePriorityThread(t), 16) << "saturated: +16 reads back as 16";
    EXPECT_EQ(KeSetBasePriorityThread(t, -15), 16);
    EXPECT_EQ(t->BasePriority, 1) << "8 - 15 stops at the bottom of the class";
    EXPECT_EQ(KeQueryBasePriorityThread(t), -7);
    EXPECT_EQ(KeSetBasePriorityThread(t, -16), -7);
    EXPECT_EQ(t->BasePriority, 1);
    EXPECT_EQ(KeQueryBasePriorityThread(t), -16);
    EXPECT_EQ(KeSetBasePriorityThread(t, 8), -16);
    EXPECT_EQ(KeQueryBasePriorityThread(t), 7);
    EXPECT_EQ(KeSetBasePriorityThread(t, 0), 7);
    EXPECT_EQ(t->BasePriority, 8);
    EXPECT_EQ(KeQueryBasePriorityThread(t), 0);
    EXPECT_FALSE(KeSetDisableBoostThread(t, TRUE));
    EXPECT_TRUE(KeSetDisableBoostThread(t, FALSE));
    stop = true;
    Join(t);
}

// A thread that carries a boost when its base goes to the top of its class stays in that class: priority 15, not above it (16 and more are the
// real-time priorities, where no quantum end and no wake-up brings a thread back down).
TEST(Priority, BoostedStaysInClass) {
    std::atomic<bool> stop{false};
    PKTHREAD t = Spawn([&] {
        while (!stop)
            SleepMs(1);
    });
    KIRQL old = KeRaiseIrqlToDpcLevel();
    t->Priority = (SCHAR)(t->BasePriority + 3); // as a wake-up boost leaves it
    KfLowerIrql(old);
    KeSetBasePriorityThread(t, 16);
    EXPECT_EQ(t->BasePriority, 15);
    EXPECT_EQ(t->Priority, 15);
    KeSetBasePriorityThread(t, 0);
    stop = true;
    Join(t);
}

// A boost raises a variable-priority thread once.
TEST(Priority, BoostOnce) {
    std::atomic<bool> stop{false};
    PKTHREAD t = Spawn([&] {
        while (!stop)
            SleepMs(1);
    }, 6);
    SleepMs(2);
    KeBoostPriorityThread(t, 4);
    EXPECT_EQ(t->Priority, 10);
    EXPECT_EQ(t->PriorityDecrement, 4);
    KeBoostPriorityThread(t, 6); // a decrement is outstanding: no second boost
    EXPECT_EQ(t->Priority, 10);
    stop = true;
    Join(t);
}

// The process's base priority shifts its threads.
TEST(Priority, ProcessBasePriority) {
    std::atomic<bool> stop{false};
    PKTHREAD t = Spawn([&] {
        while (!stop)
            SleepMs(1);
    });
    SleepMs(1);
    KPRIORITY old = KeSetPriorityProcess(&core::SystemProcess, 10);
    EXPECT_EQ(old, 8);
    EXPECT_EQ(t->BasePriority, 10);
    EXPECT_EQ(KeGetCurrentThread()->BasePriority, 10);
    KeSetPriorityProcess(&core::SystemProcess, old);
    EXPECT_EQ(t->BasePriority, 8);
    stop = true;
    Join(t);
}

// --- Time

// Interrupt time and system time advance with the clock.
TEST(Time, TimesAdvance) {
    ULONGLONG i0 = KeQueryInterruptTime();
    LARGE_INTEGER s0, s1;
    KeQuerySystemTime(&s0);
    host::AdvanceTime(25);
    EXPECT_EQ(KeQueryInterruptTime() - i0, 25u * 10000);
    KeQuerySystemTime(&s1);
    EXPECT_EQ(s1.QuadPart - s0.QuadPart, 25LL * 10000);
}

// The performance counter follows the PM timer across bit 31.
TEST(Time, PerformanceCounter) {
    EXPECT_EQ(KeQueryPerformanceFrequency().QuadPart, 3375000);
    LARGE_INTEGER a = KeQueryPerformanceCounter();
    host::SkipTime(10);
    LARGE_INTEGER b = KeQueryPerformanceCounter();
    EXPECT_NEAR((double)(b.QuadPart - a.QuadPart), 33750.0, 2.0);
    // Past a toggle of the timer's bit 31 (636 s at 3.375 MHz) before and after the SCI reports it.
    host::SkipTime(640000);
    LARGE_INTEGER c = KeQueryPerformanceCounter();
    EXPECT_NEAR((double)(c.QuadPart - b.QuadPart), 640000.0 * 3375, 4.0) << "bit 31 toggled, not yet reported";
    core::PerfCounterOverflow();
    LARGE_INTEGER d = KeQueryPerformanceCounter();
    EXPECT_NEAR((double)(d.QuadPart - c.QuadPart), 0.0, 2.0) << "reported: the same count";
    host::SkipTime(1000);
    EXPECT_GT(KeQueryPerformanceCounter().QuadPart, d.QuadPart);
}

TEST(Time, StallReturns) {
    KeStallExecutionProcessor(0);
    KeStallExecutionProcessor(50);
}

// Setting the system time updates the RTC and its signature.
TEST(Time, SetSystemTime) {
    hardware::chipset::InitRtc();
    TIME_FIELDS f = {2026, 10, 23, 13, 45, 30, 0, 5};
    LARGE_INTEGER t;
    ASSERT_TRUE(RtlTimeFieldsToTime(&f, &t));
    LARGE_INTEGER previous;
    ASSERT_EQ(NtSetSystemTime(&t, &previous), STATUS_SUCCESS);
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    EXPECT_EQ(now.QuadPart, t.QuadPart);
    EXPECT_TRUE(hardware::chipset::CmosSignatureValid());
    TIME_FIELDS r = {};
    hardware::chipset::QueryRealTimeClock(&r);
    EXPECT_EQ(r.Year, 2026);
    EXPECT_EQ(r.Month, 10);
    EXPECT_EQ(r.Day, 23);
    EXPECT_EQ(r.Hour, 13);
    EXPECT_EQ(r.Minute, 45);
    EXPECT_EQ(r.Second, 30);
    EXPECT_EQ(hardware::chipset::ReadCmos(0x09), 0x26) << "BCD year";
    EXPECT_EQ(hardware::chipset::ReadCmos(0x7F), 0x20) << "BCD century";
    LARGE_INTEGER bad;
    bad.QuadPart = -1;
    EXPECT_NE(NtSetSystemTime(&bad, nullptr), STATUS_SUCCESS);
    hardware::chipset::WriteCmos(0x10, 0); // break the signature
    EXPECT_FALSE(hardware::chipset::CmosSignatureValid());
    hardware::chipset::WriteCmosSignature();
    EXPECT_TRUE(hardware::chipset::CmosSignatureValid());
}

// --- FPU state

// A save gives fresh state, and a restore brings the old back.
TEST(Fpu, SaveAndRestore) {
    KFLOATING_SAVE_ save = {};
    ASSERT_EQ(KeSaveFloatingPointState(&save), STATUS_SUCCESS);
    EXPECT_NE(save.Buffer, nullptr);
    EXPECT_EQ(save.Thread, KeGetCurrentThread());
    EXPECT_EQ(Prcb.NpxThread, KeGetCurrentThread());
    ASSERT_EQ(KeRestoreFloatingPointState(&save), STATUS_SUCCESS);
    EXPECT_EQ(save.Buffer, nullptr);
    EXPECT_EQ(KeRestoreFloatingPointState(&save), STATUS_SUCCESS) << "nothing to restore";
}

// The device-not-available fault switches the FPU's owner.
TEST(Fpu, OwnerSwitch) {
    // What the #NM handler does when another thread's FPU state is loaded: save it there, load ours.
    PKTHREAD self = KeGetCurrentThread();
    PKTHREAD other = Spawn([] { SleepMs(5); });
    SleepMs(1);
    Prcb.NpxThread = other;
    other->NpxState = NPX_STATE_LOADED;
    self->NpxState = NPX_STATE_NOT_LOADED;
    KiNpxNotAvailable();
    EXPECT_EQ(Prcb.NpxThread, self);
    EXPECT_EQ(self->NpxState, NPX_STATE_LOADED);
    EXPECT_EQ(other->NpxState, NPX_STATE_NOT_LOADED);
    KiNpxNotAvailable(); // already ours: nothing to do
    EXPECT_EQ(Prcb.NpxThread, self);
    Join(other);
}

// --- Threads through handles

namespace {
std::atomic<int> Notified;
void NTAPI Notify(PVOID, HANDLE, BOOLEAN create) {
    Notified += create ? 1 : 100;
}

std::atomic<int> UserApcs;
void NTAPI UserApc(PVOID a, PVOID b, PVOID c) {
    UserApcs += (int)(ULONG)a + (int)(ULONG)b + (int)(ULONG)c;
}

std::atomic<bool> HandleThreadStop;
void NTAPI HandleThread(PVOID) {
    while (!HandleThreadStop) {
        LARGE_INTEGER t = RelativeMs(1);
        KeDelayExecutionThread(UserMode, TRUE, &t); // alertable: user APCs run here
    }
}
} // namespace

// Create, suspend, resume, queue an APC, and the statistics.
TEST(Ps, ThreadCalls) {
    PS_STATISTICS st = {sizeof(st)};
    ASSERT_EQ(PsQueryStatistics(&st), STATUS_SUCCESS);
    ULONG threads = st.ThreadCount;
    ASSERT_EQ(PsSetCreateThreadNotifyRoutine(Notify), STATUS_SUCCESS);
    Notified = 0;
    HandleThreadStop = false;
    HANDLE h = nullptr, id = nullptr;
    ASSERT_EQ(PsCreateSystemThread(&h, &id, (PVOID)HandleThread, nullptr, FALSE), STATUS_SUCCESS);
    EXPECT_NE(h, nullptr);
    EXPECT_NE(id, nullptr);
    EXPECT_EQ(Notified, 1);
    PsQueryStatistics(&st);
    EXPECT_EQ(st.ThreadCount, threads + 1);
    ULONG prev = 99;
    EXPECT_EQ(NtSuspendThread(h, &prev), STATUS_SUCCESS);
    EXPECT_EQ(prev, 0u);
    EXPECT_EQ(NtResumeThread(h, &prev), STATUS_SUCCESS);
    EXPECT_EQ(prev, 1u);
    UserApcs = 0;
    EXPECT_EQ(NtQueueApcThread(h, UserApc, (PVOID)1, (PVOID)2, (PVOID)3), STATUS_SUCCESS);
    SleepMs(5);
    EXPECT_EQ(UserApcs, 6);
    EXPECT_NE(NtSuspendThread((HANDLE)0x7FFC, nullptr), STATUS_SUCCESS) << "bad handle";
    HandleThreadStop = true;
    PVOID t;
    ASSERT_EQ(ObReferenceObjectByHandle(h, nullptr, &t), STATUS_SUCCESS);
    NtClose(h);
    KeWaitForSingleObject(t, Executive, KernelMode, FALSE, nullptr);
    ObfDereferenceObject(t);
    EXPECT_EQ(Notified, 101);
    PsQueryStatistics(&st);
    EXPECT_EQ(st.ThreadCount, threads);
    PS_STATISTICS bad = {1};
    EXPECT_NE(PsQueryStatistics(&bad), STATUS_SUCCESS);
}

// NtSuspendThread answers with a status where the thread cannot be suspended: a thread already suspended 127 times is not suspended once more
// (STATUS_SUSPEND_COUNT_EXCEEDED), and a thread that has ended is not suspended at all (STATUS_THREAD_IS_TERMINATING, the previous count left alone). The
// kernel does not stop for either.
TEST(Ps, SuspendLimit) {
    constexpr NTSTATUS SUSPEND_COUNT_EXCEEDED = (NTSTATUS)0xC000004A, THREAD_IS_TERMINATING = (NTSTATUS)0xC000004B;
    HandleThreadStop = false;
    HANDLE h = nullptr;
    ASSERT_EQ(PsCreateSystemThread(&h, nullptr, (PVOID)HandleThread, nullptr, FALSE), STATUS_SUCCESS);
    ULONG previous = 0;
    for (ULONG i = 0; i < 127; i++) {
        ASSERT_EQ(NtSuspendThread(h, &previous), STATUS_SUCCESS) << i;
        ASSERT_EQ(previous, i);
    }
    previous = 0x5555;
    EXPECT_EQ(NtSuspendThread(h, &previous), SUSPEND_COUNT_EXCEEDED);
    for (ULONG i = 127; i > 0; i--) {
        ASSERT_EQ(NtResumeThread(h, &previous), STATUS_SUCCESS);
        ASSERT_EQ(previous, i);
    }
    HandleThreadStop = true;
    PVOID thread;
    ASSERT_EQ(ObReferenceObjectByHandle(h, nullptr, &thread), STATUS_SUCCESS);
    KeWaitForSingleObject(thread, Executive, KernelMode, FALSE, nullptr);
    previous = 0x5555;
    EXPECT_EQ(NtSuspendThread(h, &previous), THREAD_IS_TERMINATING);
    EXPECT_EQ(previous, 0x5555u);
    EXPECT_EQ(NtResumeThread(h, &previous), STATUS_SUCCESS);
    EXPECT_EQ(previous, 0u);
    ObfDereferenceObject(thread);
    NtClose(h);
}

namespace {
std::atomic<int> FailedThreadRuns;
void NTAPI FailedThreadRoutine(PVOID) {
    FailedThreadRuns++;
}
void NTAPI FailedThreadSystemRoutine(PVOID routine, PVOID context) {
    ((void(NTAPI *)(PVOID))routine)(context);
    PsTerminateSystemThread(STATUS_SUCCESS);
}
} // namespace

// A thread marked as ended before it first ran (what a creation that fails after the thread was made leaves) never calls its routine: it ends with
// STATUS_NO_MEMORY.
TEST(Ps, FailedCreation) {
    HANDLE h = nullptr;
    FailedThreadRuns = 0;
    ASSERT_EQ(PsCreateSystemThreadEx(&h, 0, 0x3000, 0, nullptr, (PVOID)FailedThreadRoutine, nullptr, TRUE, FALSE, FailedThreadSystemRoutine), STATUS_SUCCESS);
    ETHREAD *t;
    ASSERT_EQ(ObReferenceObjectByHandle(h, &PsThreadObjectType, (PVOID *)&t), STATUS_SUCCESS);
    t->Tcb.HasTerminated = TRUE;
    NtResumeThread(h, nullptr);
    KeWaitForSingleObject(t, Executive, KernelMode, FALSE, nullptr);
    EXPECT_EQ(FailedThreadRuns, 0);
    EXPECT_EQ(t->ExitStatus, (NTSTATUS)0xC0000017);
    ObfDereferenceObject(t);
    NtClose(h);
}

// A system routine that returns is a bug check.
TEST(Ps, RoutineReturns) {
    EXPECT_BUGCHECK(0x0E, KiThreadReturned());
}

// --- Memory manager leftovers

// MmPersistContiguousMemory marks contiguous pages and clears the mark.
TEST(MmMore, PersistPages) {
    auto p = MmAllocateContiguousMemory(2 * 4096);
    ULONG pfn = MmGetPhysicalAddress(p) >> 12;
    MmPersistContiguousMemory(p, 2 * 4096, TRUE);
    EXPECT_TRUE(PfnEntry(pfn) & PTE_PERSIST);
    EXPECT_TRUE(PfnEntry(pfn + 1) & PTE_PERSIST);
    MmPersistContiguousMemory(p, 2 * 4096, FALSE);
    EXPECT_FALSE(PfnEntry(pfn) & PTE_PERSIST);
    MmFreeContiguousMemory(p);
}

// The GPU's instance memory sits below the page tables.
TEST(MmMore, GpuInstanceMemory) {
    ULONG padding = 0;
    EXPECT_EQ(MmClaimGpuInstanceMemory(0xFFFFFFFF, &padding), (PVOID)(0x84000000 - 0x10000));
    EXPECT_EQ(padding, 0x10000u);
    ULONG available = memory::AvailablePages;
    MmClaimGpuInstanceMemory(0x8000, &padding); // shrink from 64 KB to 32 KB: 8 pages come back
    EXPECT_EQ(memory::AvailablePages, available + 8);
    EXPECT_EQ(CheckPfnDatabase(), "");
}

// Image memory commits into a reservation.
TEST(MmMore, ImageMemory) {
    PVOID base = (PVOID)0x00800000;
    SIZE_T size = 0x20000;
    ASSERT_EQ(NtAllocateVirtualMemory(&base, 0, &size, MEM_RESERVE, PAGE_READWRITE), STATUS_SUCCESS);
    MM_STATISTICS st0 = {sizeof(st0)}, st1 = {sizeof(st1)};
    MmQueryStatistics(&st0);
    size = 0x3000;
    ASSERT_EQ(memory::CommitImageMemory(&base, &size), STATUS_SUCCESS);
    MmQueryStatistics(&st1);
    EXPECT_EQ(st1.ImagePagesCommitted, st0.ImagePagesCommitted + 3);
    ((volatile ULONG *)0x00800000)[0] = 1;
    size = 0;
    EXPECT_EQ(NtFreeVirtualMemory(&base, &size, MEM_RELEASE), STATUS_SUCCESS);
}

// A damaged system PTE list is reported, not followed.
TEST(MmMore, DamagedPteList) {
    // An isolated 8-PTE free run (the page after it stays allocated), its link corrupted, then a request for more than it holds: the search must stop at the
    // bad link, report it and fail, not follow it.
    auto a = (uint8_t *)MmAllocateSystemMemory(8 * 4096, PAGE_READWRITE);
    auto b = (uint8_t *)MmAllocateSystemMemory(4096, PAGE_READWRITE);
    if (b != a + 8 * 4096) {
        MmFreeSystemMemory(a, 8 * 4096);
        MmFreeSystemMemory(b, 4096);
        GTEST_SKIP() << "no adjacent placement";
    }
    MmFreeSystemMemory(a, 8 * 4096);
    uint32_t *run = (uint32_t *)memory::PteAddress((ULONG)a);
    if ((run[0] & 2) || run[1] >> 2 != 8) { // merged with a free run before it
        MmFreeSystemMemory(b, 4096);
        GTEST_SKIP() << "the run merged with a neighbour";
    }
    uint32_t saved = run[0];
    ULONG damaged = memory::PteListDamaged;
    run[0] = 0x12345670; // a link that points nowhere sane
    PVOID got = memory::ReserveSystemPtes(20);
    run[0] = saved; // repair before anything else allocates
    EXPECT_EQ(got, nullptr);
    EXPECT_EQ(memory::PteListDamaged, damaged + 1);
    PVOID ok = memory::ReserveSystemPtes(20);
    EXPECT_NE(ok, nullptr);
    memory::ReleaseSystemPtes(ok, 20);
    MmFreeSystemMemory(b, 4096);
}
