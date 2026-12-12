// Kernel dispatcher: IRQL and software interrupts, DPCs, timers, threads and scheduling, waits and dispatcher objects, APCs, suspend/resume, queues, interrupt
// objects.
#include "kernel_test.h"

#include <atomic>
#include <string>
#include <vector>

#define Prcb (KiPcr.PrcbData)

// --- IRQL and software interrupts

TEST(Irql, RaiseAndLower) {
    EXPECT_EQ(KeGetCurrentIrql(), PASSIVE_LEVEL);
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    EXPECT_EQ(old, PASSIVE_LEVEL);
    EXPECT_EQ(KeGetCurrentIrql(), DISPATCH_LEVEL);
    EXPECT_EQ(KfRaiseIrql(APC_LEVEL), DISPATCH_LEVEL) << "never lowers";
    EXPECT_EQ(KeGetCurrentIrql(), DISPATCH_LEVEL);
    KIRQL old2 = KeRaiseIrqlToSynchLevel();
    EXPECT_EQ(old2, DISPATCH_LEVEL);
    KfLowerIrql(old2);
    KfLowerIrql(old);
    EXPECT_EQ(KeGetCurrentIrql(), PASSIVE_LEVEL);
}

// Devices above the current level stay unmasked, the others are masked.
TEST(Irql, DeviceMasks) {
    // At DISPATCH_LEVEL the clock (IRQ 0, level 28) is still taken; at 28 it is masked.
    KIRQL old = KeRaiseIrqlToDpcLevel();
    ULONG t0 = KeTickCount;
    host::AdvanceTime(3);
    EXPECT_EQ(KeTickCount - t0, 3u);
    KfRaiseIrql(28);
    host::AdvanceTime(3);
    EXPECT_EQ(KeTickCount - t0, 3u) << "clock masked at CLOCK_LEVEL";
    KfLowerIrql(old); // the pending tick is delivered now
    EXPECT_GE(KeTickCount - t0, 4u);
}

// --- DPCs

namespace {
std::vector<std::string> Events;
KDPC DpcA, DpcB;
void NTAPI RecordDpc(PKDPC, PVOID ctx, PVOID a1, PVOID) {
    Events.push_back(std::string((const char *)ctx) + "@" + std::to_string(KeGetCurrentIrql()) + (KeIsExecutingDpc() ? "+dpc" : "") + (a1 ? "+arg" : ""));
}
} // namespace

// A DPC runs at dispatch level once the IRQL drops.
TEST(Dpc, RunsAtDispatchLevel) {
    Events.clear();
    KeInitializeDpc(&DpcA, RecordDpc, (PVOID) "A");
    KeInitializeDpc(&DpcB, RecordDpc, (PVOID) "B");
    KIRQL old = KeRaiseIrqlToDpcLevel();
    EXPECT_TRUE(KeInsertQueueDpc(&DpcA, (PVOID)1, nullptr));
    EXPECT_FALSE(KeInsertQueueDpc(&DpcA, nullptr, nullptr)) << "already queued";
    EXPECT_TRUE(KeInsertQueueDpc(&DpcB, nullptr, nullptr));
    EXPECT_TRUE(Events.empty()) << "not at DISPATCH_LEVEL";
    KfLowerIrql(old);
    ASSERT_EQ(Events.size(), 2u);
    EXPECT_EQ(Events[0], "A@2+dpc+arg");
    EXPECT_EQ(Events[1], "B@2+dpc");
}

namespace {
ULONG AnswerInDpc; // KeIsExecutingDpc's whole answer inside a DPC
void NTAPI AskInDpc(PKDPC, PVOID, PVOID, PVOID) {
    AnswerInDpc = KeIsExecutingDpc();
}
} // namespace

// The stock kernel's answers (the conformance title's ke.is_executing_dpc): 0 in all 32 bits at thread level; inside a DPC not zero, in the low byte
// and in the bits above it. A caller compiled for a 32-bit answer tests all of EAX.
TEST(Dpc, IsExecutingDpc) {
    EXPECT_EQ(sizeof(KeIsExecutingDpc()), sizeof(ULONG));
    EXPECT_EQ(KeIsExecutingDpc(), 0u);
    AnswerInDpc = 0;
    KeInitializeDpc(&DpcA, AskInDpc, nullptr);
    EXPECT_TRUE(KeInsertQueueDpc(&DpcA, nullptr, nullptr));
    EXPECT_NE(AnswerInDpc & 0xFF, 0u);
    EXPECT_NE(AnswerInDpc & 0xFFFFFF00, 0u);
    EXPECT_EQ(KeIsExecutingDpc(), 0u) << "over again once the DPC has returned";
}

// A removed DPC does not run.
TEST(Dpc, Removed) {
    Events.clear();
    KeInitializeDpc(&DpcA, RecordDpc, (PVOID) "A");
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KeInsertQueueDpc(&DpcA, nullptr, nullptr);
    EXPECT_TRUE(KeRemoveQueueDpc(&DpcA));
    EXPECT_FALSE(KeRemoveQueueDpc(&DpcA));
    KfLowerIrql(old);
    EXPECT_TRUE(Events.empty());
}

// After a removed DPC, the next one still requests its interrupt.
TEST(Dpc, NextAfterRemoved) {
    // Regression (2026-10-23): the DISPATCH interrupt of a DPC that was removed again found an empty list and left DpcInterruptRequested set, so the next DPC
    // never asked for its interrupt.
    Events.clear();
    KeInitializeDpc(&DpcA, RecordDpc, (PVOID) "A");
    KeInitializeDpc(&DpcB, RecordDpc, (PVOID) "B");
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KeInsertQueueDpc(&DpcA, nullptr, nullptr);
    KeRemoveQueueDpc(&DpcA);
    KfLowerIrql(old); // the DISPATCH interrupt runs with nothing queued
    EXPECT_FALSE(Prcb.DpcInterruptRequested);
    KeInsertQueueDpc(&DpcB, nullptr, nullptr); // at PASSIVE_LEVEL: runs at once
    ASSERT_EQ(Events.size(), 1u);
    EXPECT_EQ(Events[0], "B@2+dpc");
}

// --- Timers

namespace {
volatile int TimerDpcs;
KDPC TimerDpc;
void NTAPI CountDpc(PKDPC, PVOID, PVOID, PVOID) {
    TimerDpcs = TimerDpcs + 1;
}
} // namespace

// A relative timer signals and queues its DPC when due.
TEST(Timer, RelativeTimer) {
    KTIMER t;
    KeInitializeTimerEx(&t, NotificationTimer);
    KeInitializeDpc(&TimerDpc, CountDpc, nullptr);
    TimerDpcs = 0;
    EXPECT_FALSE(KeSetTimer(&t, RelativeMs(10), &TimerDpc));
    host::AdvanceTime(9);
    EXPECT_EQ(t.Header.SignalState, 0);
    EXPECT_EQ(TimerDpcs, 0);
    host::AdvanceTime(2);
    EXPECT_EQ(t.Header.SignalState, 1);
    EXPECT_EQ(TimerDpcs, 1);
    EXPECT_FALSE(KeCancelTimer(&t)) << "already expired";
}

// A cancelled timer never fires.
TEST(Timer, Cancelled) {
    KTIMER t;
    KeInitializeTimerEx(&t, NotificationTimer);
    KeInitializeDpc(&TimerDpc, CountDpc, nullptr);
    TimerDpcs = 0;
    KeSetTimer(&t, RelativeMs(5), &TimerDpc);
    EXPECT_TRUE(KeSetTimer(&t, RelativeMs(5), &TimerDpc)) << "re-arming reports it was set";
    EXPECT_TRUE(KeCancelTimer(&t));
    host::AdvanceTime(20);
    EXPECT_EQ(TimerDpcs, 0);
    EXPECT_EQ(t.Header.SignalState, 0);
}

// A periodic timer keeps firing.
TEST(Timer, Periodic) {
    KTIMER t;
    KeInitializeTimerEx(&t, SynchronizationTimer);
    KeInitializeDpc(&TimerDpc, CountDpc, nullptr);
    TimerDpcs = 0;
    KeSetTimerEx(&t, RelativeMs(3), 3, &TimerDpc);
    host::AdvanceTime(31);
    EXPECT_EQ(TimerDpcs, 7) << "a period of 3 ms comes every 4 clock ticks, as on the stock kernel";
    KeCancelTimer(&t);
    int n = TimerDpcs;
    host::AdvanceTime(10);
    EXPECT_EQ(TimerDpcs, n);
}

// A timer fires at the first clock tick after its due time (the stock kernel's timing, measured by the conformance title: a delay of 1 ms takes 2
// ticks, of 10 ms 11; a wait with a 5 ms limit 6).
TEST(Timer, FiresAfterDueTime) {
    for (ULONG ms : {1u, 2u, 5u, 10u}) {
        KTIMER t;
        KeInitializeTimerEx(&t, NotificationTimer);
        KeSetTimer(&t, RelativeMs(ms), nullptr);
        host::AdvanceTime(ms);
        EXPECT_EQ(t.Header.SignalState, 0) << ms << " ms: not at the tick that reaches the due time";
        host::AdvanceTime(1);
        EXPECT_EQ(t.Header.SignalState, 1) << ms << " ms: at the tick after it";
        KeCancelTimer(&t);
    }
}

// Timers fire in due order, and past due times fire at once.
TEST(Timer, DueOrder) {
    KTIMER a, b, c;
    KeInitializeTimerEx(&a, NotificationTimer);
    KeInitializeTimerEx(&b, NotificationTimer);
    KeInitializeTimerEx(&c, NotificationTimer);
    KeSetTimer(&a, RelativeMs(8), nullptr);
    KeSetTimer(&b, RelativeMs(4), nullptr);
    host::AdvanceTime(5);
    EXPECT_EQ(a.Header.SignalState, 0);
    EXPECT_EQ(b.Header.SignalState, 1);
    LARGE_INTEGER past;
    past.QuadPart = 1; // an absolute time long gone
    KeSetTimer(&c, past, nullptr);
    EXPECT_EQ(c.Header.SignalState, 1);
    host::AdvanceTime(5);
    EXPECT_EQ(a.Header.SignalState, 1);
}

// The most negative relative time never fires.
TEST(Timer, NeverFires) {
    // 0x8000000000000000 is a relative time 2^63 ahead (the stock kernel's arithmetic wraps, spec/stock/06 §5.1): the timer stays inserted.
    KTIMER t;
    KeInitializeTimerEx(&t, NotificationTimer);
    LARGE_INTEGER forever;
    forever.QuadPart = INT64_MIN;
    EXPECT_FALSE(KeSetTimer(&t, forever, nullptr));
    host::AdvanceTime(100);
    EXPECT_EQ(t.Header.SignalState, 0);
    EXPECT_TRUE(KeCancelTimer(&t)) << "still inserted";
}

// --- Threads, priorities, waits

// A thread runs and can be joined.
TEST(Thread, RunAndJoin) {
    std::atomic<int> ran{0};
    PKTHREAD t = Spawn([&] { ran = KeGetCurrentIrql() == PASSIVE_LEVEL ? 1 : 2; });
    ASSERT_NE(t, nullptr);
    Join(t);
    EXPECT_EQ(ran, 1);
}

// A higher-priority thread preempts at once.
TEST(Thread, HigherPriorityPreempts) {
    KEVENT go;
    KeInitializeEvent(&go, SynchronizationEvent, FALSE);
    std::vector<int> order;
    PKTHREAD high = Spawn([&] {
        KeWaitForSingleObject(&go, Executive, KernelMode, FALSE, nullptr);
        order.push_back(2);
    }, 20);
    SleepMs(1); // let it reach its wait
    order.push_back(1);
    KeSetEvent(&go, 0, FALSE); // wakes the priority-20 thread: it runs before KeSetEvent returns
    order.push_back(3);
    Join(high);
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

// A lower-priority thread waits for the CPU.
TEST(Thread, LowerPriorityWaits) {
    std::vector<int> order;
    PKTHREAD low = Spawn([&] { order.push_back(2); }, 4);
    order.push_back(1); // we (priority 8) keep running until we wait
    Join(low);
    EXPECT_EQ(order, (std::vector<int>{1, 2}));
}

// Equal-priority threads share the CPU by quantum.
TEST(Thread, EqualPriorityQuantum) {
    std::atomic<bool> stop{false};
    std::atomic<int> otherRan{0};
    PKTHREAD other = Spawn([&] {
        while (!stop) {
            otherRan++;
            host::AdvanceTime(1); // clock ticks inside the busy loop: quantum end
        }
    }, 8);
    for (int i = 0; i < 200 && !otherRan; i++)
        host::AdvanceTime(1); // our quantum runs out; the other thread gets the CPU
    EXPECT_GT(otherRan, 0);
    stop = true;
    Join(other);
}

// Priority changes take effect.
TEST(Thread, PriorityChanges) {
    PKTHREAD self = KeGetCurrentThread();
    LONG old = KeSetPriorityThread(self, 12);
    EXPECT_EQ(self->Priority, 12);
    std::vector<int> order;
    PKTHREAD t = Spawn([&] { order.push_back(2); }, 10);
    order.push_back(1); // 12 > 10: still ours
    KeSetPriorityThread(self, old);
    // Now 8 < 10: the other thread runs as soon as we lowered ourselves.
    order.push_back(3);
    Join(t);
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST(Wait, PollAndTimeout) {
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    EXPECT_EQ(KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, &zero), STATUS_TIMEOUT);
    uint64_t t0 = host::NowMs();
    LARGE_INTEGER t = RelativeMs(20);
    EXPECT_EQ(KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, &t), STATUS_TIMEOUT);
    EXPECT_GE(host::NowMs() - t0, 20u);
    EXPECT_LE(host::NowMs() - t0, 22u);
}

// The most negative timeout waits for ever.
TEST(Wait, InfiniteTimeout) {
    // Titles sleep for ever with the interval 0x8000000000000000 (spec/stock/06 §5.1): neither a wait nor a delay given it times out.
    LARGE_INTEGER forever;
    forever.QuadPart = INT64_MIN;
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    std::atomic<NTSTATUS> waited{-1}, delayed{-1};
    PKTHREAD waiter = Spawn([&] { waited = KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, &forever); });
    PKTHREAD sleeper = Spawn([&] { delayed = KeDelayExecutionThread(UserMode, TRUE, &forever); });
    SleepMs(100);
    EXPECT_EQ(waited, -1) << "the wait timed out";
    EXPECT_EQ(delayed, -1) << "the delay ended";
    KeSetEvent(&e, 0, FALSE);
    Join(waiter);
    EXPECT_EQ(waited, STATUS_SUCCESS);
    EXPECT_FALSE(KeAlertThread(sleeper, UserMode));
    Join(sleeper);
    EXPECT_EQ(delayed, STATUS_ALERTED);
}

// A notification event releases every waiter and stays signalled.
TEST(Wait, NotificationEvent) {
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    std::atomic<int> woke{0};
    std::vector<PKTHREAD> ts;
    for (int i = 0; i < 3; i++) {
        ts.push_back(Spawn([&] {
            KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, nullptr);
            woke++;
        }));
    }
    SleepMs(1);
    EXPECT_EQ(woke, 0);
    EXPECT_EQ(KeSetEvent(&e, 0, FALSE), 0) << "previous state";
    for (auto t : ts)
        Join(t);
    EXPECT_EQ(woke, 3);
    EXPECT_EQ(e.Header.SignalState, 1);
    EXPECT_EQ(KeResetEvent(&e), 1);
    EXPECT_EQ(e.Header.SignalState, 0);
}

// A synchronization event releases one waiter at a time.
TEST(Wait, SynchronizationEvent) {
    KEVENT e;
    KeInitializeEvent(&e, SynchronizationEvent, FALSE);
    std::atomic<int> woke{0};
    std::vector<PKTHREAD> ts;
    for (int i = 0; i < 3; i++) {
        ts.push_back(Spawn([&] {
            KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, nullptr);
            woke++;
        }));
    }
    SleepMs(1);
    KeSetEvent(&e, 0, FALSE);
    SleepMs(1);
    EXPECT_EQ(woke, 1);
    EXPECT_EQ(e.Header.SignalState, 0) << "consumed by the waiter";
    KeSetEvent(&e, 0, FALSE);
    KeSetEvent(&e, 0, FALSE);
    for (auto t : ts)
        Join(t);
    EXPECT_EQ(woke, 3);
}

// A pulse wakes the waiters and leaves the event clear.
TEST(Wait, PulseEvent) {
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    std::atomic<int> woke{0};
    PKTHREAD t = Spawn([&] {
        KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, nullptr);
        woke++;
    });
    SleepMs(1);
    KePulseEvent(&e, 0, FALSE);
    EXPECT_EQ(e.Header.SignalState, 0);
    Join(t);
    EXPECT_EQ(woke, 1);
}

// A wait for any object returns its index; a wait for all needs every object.
TEST(Wait, WaitAnyAndAll) {
    KEVENT a, b;
    KeInitializeEvent(&a, NotificationEvent, FALSE);
    KeInitializeEvent(&b, NotificationEvent, FALSE);
    PVOID objs[2] = {&a, &b};
    KeSetEvent(&b, 0, FALSE);
    EXPECT_EQ(KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, nullptr, nullptr), 1);
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    EXPECT_EQ(KeWaitForMultipleObjects(2, objs, WaitAll, Executive, KernelMode, FALSE, &zero, nullptr), STATUS_TIMEOUT);
    std::atomic<NTSTATUS> result{-1};
    PKTHREAD t = Spawn([&] {
        result = KeWaitForMultipleObjects(2, objs, WaitAll, Executive, KernelMode, FALSE, nullptr, nullptr);
    });
    SleepMs(1);
    EXPECT_EQ(result, -1);
    KeSetEvent(&a, 0, FALSE);
    Join(t);
    EXPECT_EQ(result, STATUS_SUCCESS);
}

// A wait on several objects with a timeout.
TEST(Wait, MultipleWithTimeout) {
    KEVENT a, b;
    KeInitializeEvent(&a, SynchronizationEvent, FALSE);
    KeInitializeEvent(&b, SynchronizationEvent, FALSE);
    PVOID objs[2] = {&a, &b};
    LARGE_INTEGER t = RelativeMs(5);
    EXPECT_EQ(KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, &t, nullptr), STATUS_TIMEOUT);
    // The timed-out wait left nothing behind: a later signal is still there for the next waiter.
    KeSetEvent(&a, 0, FALSE);
    EXPECT_EQ(KeWaitForMultipleObjects(2, objs, WaitAny, Executive, KernelMode, FALSE, &t, nullptr), 0);
    EXPECT_EQ(a.Header.SignalState, 0);
}

// Too many objects without wait blocks is a bug check.
TEST(Wait, TooManyObjects) {
    KEVENT e[4];
    PVOID objs[4];
    for (int i = 0; i < 4; i++) {
        KeInitializeEvent(&e[i], NotificationEvent, TRUE);
        objs[i] = &e[i];
    }
    EXPECT_BUGCHECK(0x0C, KeWaitForMultipleObjects(4, objs, WaitAny, Executive, KernelMode, FALSE, nullptr, nullptr));
}

TEST(Semaphore, CountsAndLimit) {
    KSEMAPHORE s;
    KeInitializeSemaphore(&s, 0, 2);
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    EXPECT_EQ(KeWaitForSingleObject(&s, Executive, KernelMode, FALSE, &zero), STATUS_TIMEOUT);
    EXPECT_EQ(KeReleaseSemaphore(&s, 0, 2, FALSE), 0);
    EXPECT_EQ(KeWaitForSingleObject(&s, Executive, KernelMode, FALSE, &zero), STATUS_SUCCESS);
    EXPECT_EQ(KeWaitForSingleObject(&s, Executive, KernelMode, FALSE, &zero), STATUS_SUCCESS);
    EXPECT_EQ(KeWaitForSingleObject(&s, Executive, KernelMode, FALSE, &zero), STATUS_TIMEOUT);
    KeReleaseSemaphore(&s, 0, 2, FALSE);
    EXPECT_BUGCHECK(0x1E, KeReleaseSemaphore(&s, 0, 1, FALSE)); // above the limit
}

TEST(Mutant, RecursiveOwnershipAndRelease) {
    KMUTANT m;
    KeInitializeMutant(&m, FALSE);
    EXPECT_EQ(KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, nullptr), STATUS_SUCCESS);
    EXPECT_EQ(KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, nullptr), STATUS_SUCCESS) << "recursive";
    std::atomic<int> got{0};
    PKTHREAD t = Spawn([&] {
        KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, nullptr);
        got = 1;
        KeReleaseMutant(&m, 0, FALSE, FALSE);
    });
    SleepMs(1);
    KeReleaseMutant(&m, 0, FALSE, FALSE);
    SleepMs(1);
    EXPECT_EQ(got, 0) << "still owned once";
    KeReleaseMutant(&m, 0, FALSE, FALSE);
    Join(t);
    EXPECT_EQ(got, 1);
    EXPECT_EQ(m.Header.SignalState, 1);
}

// A release by a thread that does not own it is a bug check.
TEST(Mutant, ReleaseByNonOwner) {
    KMUTANT m;
    KeInitializeMutant(&m, FALSE);
    PKTHREAD t = Spawn([&] { KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, nullptr); });
    Join(t);
    EXPECT_BUGCHECK(0x1E, KeReleaseMutant(&m, 0, FALSE, FALSE));
}

// An abandoned mutant reports it to the next owner.
TEST(Mutant, Abandoned) {
    KMUTANT m;
    KeInitializeMutant(&m, TRUE);
    KeReleaseMutant(&m, 0, TRUE, FALSE); // abandoned
    EXPECT_EQ(KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, nullptr), STATUS_ABANDONED);
    KeReleaseMutant(&m, 0, FALSE, FALSE);
}

// A thread that ends hands the mutants it owns on as abandoned: the next owner's wait returns STATUS_ABANDONED. They are not kept by a thread that is gone,
// with every waiter blocked for ever and the mutant still linked into the freed thread's list.
TEST(Mutant, AbandonedAtThreadEnd) {
    KMUTANT once, twice;
    KeInitializeMutant(&once, FALSE);
    KeInitializeMutant(&twice, FALSE);
    PKTHREAD t = Spawn([&] {
        KeWaitForSingleObject(&once, Executive, KernelMode, FALSE, nullptr);
        KeWaitForSingleObject(&twice, Executive, KernelMode, FALSE, nullptr);
        KeWaitForSingleObject(&twice, Executive, KernelMode, FALSE, nullptr); // owned twice over
    });
    Join(t);
    EXPECT_EQ(once.OwnerThread, nullptr);
    EXPECT_EQ(twice.OwnerThread, nullptr);
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    EXPECT_EQ(KeWaitForSingleObject(&once, Executive, KernelMode, FALSE, &zero), STATUS_ABANDONED);
    EXPECT_EQ(KeWaitForSingleObject(&twice, Executive, KernelMode, FALSE, &zero), STATUS_ABANDONED);
    KeReleaseMutant(&once, 0, FALSE, FALSE);
    KeReleaseMutant(&twice, 0, FALSE, FALSE);
}

// A waiter gets the mutant of a thread that ends.
TEST(Mutant, WaiterAfterThreadEnd) {
    KMUTANT m;
    KeInitializeMutant(&m, FALSE);
    KEVENT owned, release;
    KeInitializeEvent(&owned, NotificationEvent, FALSE);
    KeInitializeEvent(&release, NotificationEvent, FALSE);
    PKTHREAD owner = Spawn([&] {
        KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, nullptr);
        KeSetEvent(&owned, 0, FALSE);
        KeWaitForSingleObject(&release, Executive, KernelMode, FALSE, nullptr);
    });
    KeWaitForSingleObject(&owned, Executive, KernelMode, FALSE, nullptr);
    std::atomic<NTSTATUS> got{-1};
    PKTHREAD waiter = Spawn([&] {
        LARGE_INTEGER limit = RelativeMs(200);
        got = KeWaitForSingleObject(&m, Executive, KernelMode, FALSE, &limit);
        if (got == STATUS_ABANDONED)
            KeReleaseMutant(&m, 0, FALSE, FALSE);
    });
    SleepMs(2);
    KeSetEvent(&release, 0, FALSE); // the owner ends without releasing
    Join(owner);
    Join(waiter);
    EXPECT_EQ(got, STATUS_ABANDONED);
}

// Waiting on a thread waits for its end.
TEST(Thread, WaitForEnd) {
    std::atomic<int> state{0};
    PKTHREAD t = Spawn([&] {
        SleepMs(30);
        state = 1;
    });
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    EXPECT_EQ(KeWaitForSingleObject(t, Executive, KernelMode, FALSE, &zero), STATUS_TIMEOUT);
    Join(t);
    EXPECT_EQ(state, 1);
}

// A delay of zero yields to an equal-priority thread.
TEST(Thread, ZeroDelayYields) {
    std::atomic<int> ran{0};
    PKTHREAD t = Spawn([&] { ran = 1; }, 8);
    EXPECT_EQ(ran, 0);
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    KeDelayExecutionThread(KernelMode, FALSE, &zero);
    EXPECT_EQ(ran, 1);
    Join(t);
}

// --- APCs, alerts, suspend/resume

namespace {
std::vector<std::string> ApcLog;
void NTAPI ApcKernel(PKAPC, PKNORMAL_ROUTINE *, PVOID *ctx, PVOID *, PVOID *) {
    ApcLog.push_back("kernel:" + std::string(*ctx ? (const char *)*ctx : "special") + "@" + std::to_string(KeGetCurrentIrql()));
}

void NTAPI ApcNormal(PVOID ctx, PVOID, PVOID) {
    ApcLog.push_back("normal:" + std::string((const char *)ctx) + "@" + std::to_string(KeGetCurrentIrql()));
}
} // namespace

// A kernel APC to the current thread runs when the IRQL drops.
TEST(Apc, KernelApcOwnThread) {
    ApcLog.clear();
    KAPC apc;
    KeInitializeApc(&apc, KeGetCurrentThread(), ApcKernel, nullptr, ApcNormal, KernelMode, (PVOID) "x");
    KIRQL old = KeRaiseIrqlToDpcLevel();
    EXPECT_TRUE(KeInsertQueueApc(&apc, nullptr, nullptr, 0));
    EXPECT_FALSE(KeInsertQueueApc(&apc, nullptr, nullptr, 0)) << "already queued";
    EXPECT_TRUE(ApcLog.empty());
    KfLowerIrql(old);
    EXPECT_EQ(ApcLog, (std::vector<std::string>{"kernel:x@1", "normal:x@0"}));
}

// A critical region holds normal APCs but not special ones.
TEST(Apc, CriticalRegion) {
    ApcLog.clear();
    KAPC normal, special;
    KeInitializeApc(&normal, KeGetCurrentThread(), ApcKernel, nullptr, ApcNormal, KernelMode, (PVOID) "n");
    KeInitializeApc(&special, KeGetCurrentThread(), ApcKernel, nullptr, nullptr, KernelMode, (PVOID) "s");
    KeEnterCriticalRegion();
    KeInsertQueueApc(&normal, nullptr, nullptr, 0);
    KeInsertQueueApc(&special, nullptr, nullptr, 0);
    // The special APC (no normal routine) ran; the normal one waits for the region to end. (A special APC's context argument is ignored: nullptr.)
    ASSERT_EQ(ApcLog.size(), 1u);
    KeLeaveCriticalRegion();
    ASSERT_EQ(ApcLog.size(), 3u);
    EXPECT_EQ(ApcLog[1], "kernel:n@1");
    EXPECT_EQ(ApcLog[2], "normal:n@0");
}

namespace {
KAPC NestedSpecial, NestedSecond;
// The first normal routine queues a second normal APC and a special one to its own thread while it runs.
void NTAPI QueueTwoMoreApcs(PVOID, PVOID, PVOID) {
    ApcLog.push_back("first begins");
    KeInsertQueueApc(&NestedSecond, nullptr, nullptr, 0);
    KeInsertQueueApc(&NestedSpecial, nullptr, nullptr, 0);
    ApcLog.push_back("first ends");
}
void NTAPI KeepNormalRoutine(PKAPC, PKNORMAL_ROUTINE *, PVOID *, PVOID *, PVOID *) {
}
void NTAPI LogSpecial(PKAPC, PKNORMAL_ROUTINE *, PVOID *, PVOID *, PVOID *) {
    ApcLog.push_back("special");
}
void NTAPI LogSecond(PVOID, PVOID, PVOID) {
    ApcLog.push_back("second");
}
} // namespace

// Normal kernel APCs never nest (spec/stock/08, Delivery): a special APC delivered while a normal routine runs (an I/O completion, for one) does not
// let the next normal APC start inside that routine.
TEST(Apc, NoNestedNormalApc) {
    ApcLog.clear();
    KAPC first;
    KeInitializeApc(&first, KeGetCurrentThread(), KeepNormalRoutine, nullptr, QueueTwoMoreApcs, KernelMode, nullptr);
    KeInitializeApc(&NestedSecond, KeGetCurrentThread(), KeepNormalRoutine, nullptr, LogSecond, KernelMode, nullptr);
    KeInitializeApc(&NestedSpecial, KeGetCurrentThread(), LogSpecial, nullptr, nullptr, KernelMode, nullptr);
    KeInsertQueueApc(&first, nullptr, nullptr, 0);
    ASSERT_EQ(ApcLog.size(), 4u);
    EXPECT_EQ(ApcLog[0], "first begins");
    EXPECT_EQ(ApcLog[1], "special") << "a special APC runs at once, inside the normal routine";
    EXPECT_EQ(ApcLog[2], "first ends") << "the second normal APC waits for the first routine to return";
    EXPECT_EQ(ApcLog[3], "second");
}

// A kernel APC interrupts a wait, which then continues.
TEST(Apc, KernelApcDuringWait) {
    ApcLog.clear();
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    std::atomic<NTSTATUS> result{-1};
    PKTHREAD t = Spawn([&] { result = KeWaitForSingleObject(&e, Executive, KernelMode, FALSE, nullptr); });
    SleepMs(1);
    KAPC apc;
    KeInitializeApc(&apc, t, ApcKernel, nullptr, ApcNormal, KernelMode, (PVOID) "w");
    KeInsertQueueApc(&apc, nullptr, nullptr, 0);
    SleepMs(1);
    EXPECT_EQ(ApcLog.size(), 2u) << "delivered to the waiting thread";
    EXPECT_EQ(result, -1) << "the wait resumed";
    KeSetEvent(&e, 0, FALSE);
    Join(t);
    EXPECT_EQ(result, STATUS_SUCCESS);
}

// An alertable user wait runs user APCs.
TEST(Apc, UserApcAlertableWait) {
    ApcLog.clear();
    std::atomic<NTSTATUS> result{-1};
    PKTHREAD t = Spawn([&] {
        LARGE_INTEGER forever = RelativeMs(100000);
        result = KeDelayExecutionThread(UserMode, TRUE, &forever);
    });
    SleepMs(1);
    KAPC apc;
    KeInitializeApc(&apc, t, ApcKernel, nullptr, ApcNormal, UserMode, (PVOID) "u");
    KeInsertQueueApc(&apc, nullptr, nullptr, 0);
    Join(t);
    EXPECT_EQ(result, STATUS_USER_APC);
    EXPECT_EQ(ApcLog, (std::vector<std::string>{"kernel:u@0", "normal:u@0"}));
}

namespace {
std::atomic<int> ApcRundowns;
void NTAPI CountApcRundown(PKAPC) {
    ApcRundowns++;
}
} // namespace

// Once a thread has ended it takes no APC, and the user-mode APCs it never got to are run down (their rundown routine called) instead of staying linked
// into the thread object.
TEST(Apc, EndedThread) {
    KEVENT go;
    KeInitializeEvent(&go, NotificationEvent, FALSE);
    PKTHREAD t = Spawn([&] { KeWaitForSingleObject(&go, Executive, KernelMode, FALSE, nullptr); }); // not alertable: user APCs stay queued
    SleepMs(1);
    ApcRundowns = 0;
    ApcLog.clear();
    KAPC queued;
    KeInitializeApc(&queued, t, ApcKernel, CountApcRundown, ApcNormal, UserMode, (PVOID) "u");
    EXPECT_TRUE(KeInsertQueueApc(&queued, nullptr, nullptr, 0));
    KeSetEvent(&go, 0, FALSE);
    KeWaitForSingleObject(t, Executive, KernelMode, FALSE, nullptr);
    EXPECT_EQ(ApcRundowns, 1);
    EXPECT_FALSE(queued.Inserted);
    EXPECT_TRUE(ApcLog.empty()) << "a run-down APC's routines are not called";
    KAPC late;
    KeInitializeApc(&late, t, ApcKernel, nullptr, ApcNormal, UserMode, (PVOID) "late");
    EXPECT_FALSE(KeInsertQueueApc(&late, nullptr, nullptr, 0));
    Join(t);
}

// An alert ends an alertable wait.
TEST(Apc, AlertEndsWait) {
    std::atomic<NTSTATUS> result{-1};
    KEVENT e;
    KeInitializeEvent(&e, NotificationEvent, FALSE);
    PKTHREAD t = Spawn([&] { result = KeWaitForSingleObject(&e, Executive, KernelMode, TRUE, nullptr); });
    SleepMs(1);
    EXPECT_FALSE(KeAlertThread(t, KernelMode));
    Join(t);
    EXPECT_EQ(result, STATUS_ALERTED);
    // An alert to a thread that is not waiting is kept for its next alertable wait.
    EXPECT_FALSE(KeAlertThread(KeGetCurrentThread(), KernelMode));
    EXPECT_EQ(KeWaitForSingleObject(&e, Executive, KernelMode, TRUE, nullptr), STATUS_ALERTED);
}

// A suspended thread does not run until resumed.
TEST(Suspend, SuspendAndResume) {
    std::atomic<int> count{0};
    std::atomic<bool> stop{false};
    PKTHREAD t = Spawn([&] {
        while (!stop) {
            count++;
            SleepMs(1);
        }
    });
    SleepMs(5);
    EXPECT_EQ(KeSuspendThread(t), 0u);
    EXPECT_EQ(KeSuspendThread(t), 1u);
    SleepMs(2);
    int at = count;
    SleepMs(10);
    EXPECT_EQ(count, at) << "suspended";
    EXPECT_EQ(KeResumeThread(t), 2u);
    SleepMs(5);
    EXPECT_EQ(count, at) << "one suspension left";
    EXPECT_EQ(KeResumeThread(t), 1u);
    SleepMs(5);
    EXPECT_GT(count, at);
    stop = true;
    Join(t);
}

// --- Queues

// Entries come out in order, and waiters are woken.
TEST(Queue, EntriesAndWaiters) {
    KQUEUE q;
    KeInitializeQueue(&q, 0);
    LIST_ENTRY e1, e2, e3;
    EXPECT_EQ(KeInsertQueue(&q, &e1), 0);
    EXPECT_EQ(KeInsertQueue(&q, &e2), 1);
    EXPECT_EQ(KeInsertHeadQueue(&q, &e3), 2);
    EXPECT_EQ(KeRemoveQueue(&q, KernelMode, nullptr), &e3);
    EXPECT_EQ(KeRemoveQueue(&q, KernelMode, nullptr), &e1);
    EXPECT_EQ(KeRemoveQueue(&q, KernelMode, nullptr), &e2);
    LARGE_INTEGER t = RelativeMs(3);
    EXPECT_EQ(KeRemoveQueue(&q, KernelMode, &t), (PLIST_ENTRY)STATUS_TIMEOUT);
    std::atomic<PLIST_ENTRY> got{nullptr};
    PKTHREAD w = Spawn([&] { got = KeRemoveQueue(&q, KernelMode, nullptr); });
    SleepMs(1);
    KeInsertQueue(&q, &e1);
    Join(w);
    EXPECT_EQ(got, &e1);
    EXPECT_EQ(KeRundownQueue(&q), nullptr);
}

// A busy queue keeps its entries in key order.
TEST(DeviceQueue, KeyOrder) {
    KDEVICE_QUEUE dq;
    KeInitializeDeviceQueue(&dq);
    KDEVICE_QUEUE_ENTRY a, b, c;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    EXPECT_FALSE(KeInsertDeviceQueue(&dq, &a)) << "idle queue: start at once";
    EXPECT_TRUE(KeInsertByKeyDeviceQueue(&dq, &b, 20));
    EXPECT_TRUE(KeInsertByKeyDeviceQueue(&dq, &c, 10));
    EXPECT_EQ(KeRemoveDeviceQueue(&dq), &c);
    EXPECT_TRUE(KeRemoveEntryDeviceQueue(&dq, &b));
    EXPECT_EQ(KeRemoveDeviceQueue(&dq), nullptr) << "empty: the queue goes idle";
    EXPECT_FALSE(KeInsertDeviceQueue(&dq, &a));
    KfLowerIrql(old);
}

// --- Interrupt objects

namespace {
std::atomic<int> IsrRuns;
KIRQL IsrIrql;
BOOLEAN NTAPI CountingIsr(PKINTERRUPT, PVOID) {
    IsrRuns++;
    IsrIrql = KeGetCurrentIrql();
    return TRUE;
}

BOOLEAN NTAPI SyncRoutine(PVOID ctx) {
    *(KIRQL *)ctx = KeGetCurrentIrql();
    return TRUE;
}
} // namespace

// The two empty control endpoints the kernel gives the USB driver of a title built with libraries up to 4627, on a console from 1.1 on
// (spec/stock/32 §1.3, §12.2, §12.4): such a driver shares the vector and brings none of its own; a later one does not share it and brings its own.
TEST(Interrupt, UsbControlEndpoints) {
    constexpr ULONG USB0 = 0xFED00000, CONTROL_HEAD = 0x20, RECORD_HEAD = 0x40C / 4;
    auto controlHead = (volatile ULONG *)(USB0 + CONTROL_HEAD);
    // The driver's controller record, in memory the kernel maps (as a title's is): its first word is the controller's registers, +0x40C its control
    // list's head.
    constexpr ULONG RECORD_BYTES = 0x4E0;
    auto record = (ULONG *)MmAllocateSystemMemory(RECORD_BYTES, PAGE_READWRITE);
    ASSERT_NE(record, nullptr);
    KINTERRUPT intr;
    ULONG flags0 = XboxHardwareInfo.Flags;
    auto initialize = [&](PVOID context, ULONG vector, BOOLEAN share, ULONG hardwareFlags) {
        memset(record, 0, RECORD_BYTES);
        record[0] = USB0;
        *controlHead = 0x1234;
        XboxHardwareInfo.Flags = hardwareFlags;
        KeInitializeInterrupt(&intr, CountingIsr, context, vector, 25, LevelSensitive, share);
    };
    initialize(record, 0x31, TRUE, 0x60);
    auto a = (ULONG *)record[RECORD_HEAD];
    ASSERT_NE(a, nullptr) << "the driver's list head";
    auto b = (ULONG *)a[6];
    ASSERT_NE(b, nullptr);
    EXPECT_EQ((ULONG)a & 0xF, 0u) << "an endpoint descriptor lies on a 16-byte boundary";
    EXPECT_EQ(a[0], 0x00080000u) << "address 0, endpoint 0, 8-byte packets, not skipped";
    EXPECT_EQ(b[0], 0x00080000u);
    EXPECT_EQ(a[1] | a[2] | b[1] | b[2] | b[3] | b[6], 0u) << "no transfers on either, and the second ends the list";
    EXPECT_EQ(a[3], MmGetPhysicalAddress(b));
    EXPECT_EQ(a[5], MmGetPhysicalAddress(a));
    EXPECT_EQ(b[5], MmGetPhysicalAddress(b));
    EXPECT_EQ(*controlHead, MmGetPhysicalAddress(a)) << "the controller's control list starts at the first";
    // Not for a driver that does not share the vector, a 1.0 console, another vector, or a context that is not such a record.
    initialize(record, 0x31, FALSE, 0x60);
    EXPECT_EQ(record[RECORD_HEAD], 0u);
    EXPECT_EQ(*controlHead, 0x1234u);
    initialize(record, 0x31, TRUE, 0x61);
    EXPECT_EQ(record[RECORD_HEAD], 0u);
    initialize(record, 0x36, TRUE, 0x60);
    EXPECT_EQ(record[RECORD_HEAD], 0u);
    initialize(nullptr, 0x31, TRUE, 0x60);
    EXPECT_EQ(*controlHead, 0x1234u);
    initialize(record, 0x31, TRUE, 0x60);
    memset(record, 0, RECORD_BYTES); // its first word is not the controller's registers
    *controlHead = 0x1234;
    KeInitializeInterrupt(&intr, CountingIsr, record, 0x31, 25, LevelSensitive, TRUE);
    EXPECT_EQ(record[RECORD_HEAD], 0u);
    EXPECT_EQ(*controlHead, 0x1234u);
    XboxHardwareInfo.Flags = flags0;
    MmFreeSystemMemory(record, RECORD_BYTES);
}

// A connected interrupt's service routine runs at the interrupt's level, and waits while the IRQL is at or above it.
TEST(Interrupt, ServiceRoutine) {
    KINTERRUPT intr;
    KIRQL irql;
    ULONG vector = HalGetInterruptVector(6, &irql);
    EXPECT_EQ(vector, 0x36u);
    KeInitializeInterrupt(&intr, CountingIsr, nullptr, vector, irql, LevelSensitive, FALSE);
    ASSERT_TRUE(KeConnectInterrupt(&intr));
    EXPECT_FALSE(KeConnectInterrupt(&intr)) << "already connected";
    IsrRuns = 0;
    host::RaiseIrq(6);
    host::AdvanceTime(1);
    EXPECT_EQ(IsrRuns, 1);
    EXPECT_EQ(IsrIrql, irql);
    // At or above its level it waits.
    KIRQL old = KfRaiseIrql(irql);
    host::RaiseIrq(6);
    host::AdvanceTime(1);
    EXPECT_EQ(IsrRuns, 1);
    KfLowerIrql(old);
    EXPECT_EQ(IsrRuns, 2);
    KIRQL seen = 0;
    EXPECT_TRUE(KeSynchronizeExecution(&intr, SyncRoutine, &seen));
    EXPECT_EQ(seen, irql);
    EXPECT_TRUE(KeDisconnectInterrupt(&intr));
    host::RaiseIrq(6);
    host::AdvanceTime(1);
    EXPECT_EQ(IsrRuns, 2) << "disconnected: masked";
    EXPECT_FALSE(KeDisconnectInterrupt(&intr));
}
