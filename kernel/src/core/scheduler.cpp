// Scheduler (spec/stock/07 "Scheduling"). Uniprocessor: the dispatcher database is protected by running at DISPATCH_LEVEL; KiUnlockDispatcherDatabase performs
// any pending switch when IRQL drops.
#include <core/core.h>
#include <core/scheduler.h>
#include <arch/arch.h>
#include <hardware/chipset/chipset.h>
#include <memory/memory.h>
#include <debugger/debug_port.h>

namespace xk::core {

#define Prcb (KiPcr.PrcbData)

// The context switch and the switch to another stack (arch/context_switch.S).
extern "C" void FASTCALL KiSwapContext(PKTHREAD Old, PKTHREAD New);
extern "C" void KiCallOnStack(void (*fn)(), PVOID stackTop);

static LIST_ENTRY DispatcherReadyListHead[32]; // ready threads by priority
static ULONG ReadySummary;                     // bit n: the priority-n list is not empty
LIST_ENTRY WaitInListHead;                     // waiting threads (core/wait.cpp)

static void InsertReady(PKTHREAD t, bool atHead) {
    PLIST_ENTRY head = &DispatcherReadyListHead[(UCHAR)t->Priority];
    if (atHead)
        InsertHeadList(head, &t->WaitListEntry);
    else
        InsertTailList(head, &t->WaitListEntry);
    ReadySummary |= 1u << t->Priority;
}

static void RemoveReady(PKTHREAD t) {
    RemoveEntryList(&t->WaitListEntry);
    if (IsListEmpty(&DispatcherReadyListHead[(UCHAR)t->Priority]))
        ReadySummary &= ~(1u << t->Priority);
}

// Highest-priority ready thread with priority >= MinPriority, removed from its list.
static PKTHREAD FindReadyThread(LONG MinPriority) {
    ULONG mask = ReadySummary & ~((1u << MinPriority) - 1);
    if (!mask)
        return nullptr;
    ULONG priority = 31 - __builtin_clz(mask);
    PKTHREAD t = CONTAINING_RECORD(DispatcherReadyListHead[priority].Flink, KTHREAD, WaitListEntry);
    RemoveReady(t);
    return t;
}

void ReadyThread(PKTHREAD Thread) {
    bool preempted = Thread->Preempted;
    Thread->Preempted = FALSE;
    Thread->WaitTime = KeTickCount;
    for (;;) {
        PKTHREAD next = Prcb.NextThread;
        if (!next) {
            if (Thread->Priority > Prcb.CurrentThread->Priority) {
                Prcb.CurrentThread->Preempted = TRUE;
                Prcb.NextThread = Thread;
                Thread->State = Standby;
                return;
            }
        } else if (Thread->Priority > next->Priority) {
            // Thread displaces the standby thread, which goes back to the head of its ready list.
            next->Preempted = TRUE;
            Prcb.NextThread = Thread;
            Thread->State = Standby;
            Thread = next;
            preempted = true;
            Thread->Preempted = FALSE;
            continue;
        }
        Thread->State = Ready;
        InsertReady(Thread, preempted);
        return;
    }
}

void SetPriorityThread(PKTHREAD Thread, SCHAR Priority) {
    SCHAR old = Thread->Priority;
    if (old == Priority)
        return;
    switch (Thread->State) {
    case Ready:
        RemoveReady(Thread);
        Thread->Priority = Priority;
        ReadyThread(Thread);
        break;
    case Running:
        Thread->Priority = Priority;
        if (Priority < old && !Prcb.NextThread) {
            if (PKTHREAD t = FindReadyThread(Priority + 1)) {
                t->State = Standby;
                Prcb.NextThread = t;
            }
        }
        break;
    default:
        Thread->Priority = Priority;
        break;
    }
}

// Make a ready thread of equal or higher priority the next thread (yield). TRUE if one exists.
bool SelectYieldThread(PKTHREAD Current) {
    if (!Prcb.NextThread) {
        if (PKTHREAD t = FindReadyThread(Current->Priority)) {
            t->State = Standby;
            Prcb.NextThread = t;
        }
    }
    return Prcb.NextThread != nullptr;
}

// Switch from the current thread to Next. Caller is at DISPATCH_LEVEL, not in a DPC, and has already set the old thread's state (Ready/Waiting/Terminated).
static void SwapToThread(PKTHREAD Old, PKTHREAD Next) {
    if (Prcb.DpcRoutineActive)
        KeBugCheck(0xB8); // ATTEMPTED_SWITCH_FROM_DPC
    Prcb.CurrentThread = Next;
    Next->State = Running;
    Next->ContextSwitches++;
    Prcb.KeContextSwitches++;
    NpxPrepareSwitch(Next);
    // Like the reference KiSwapContext: an incoming thread with kernel APCs queued (including a new thread created suspended) gets the APC interrupt as soon as
    // it drops below APC_LEVEL.
    if (Next->ApcState.KernelApcPending)
        HalRequestSoftwareInterrupt(APC_LEVEL);
    if (debugger::ThreadSwitchHook)
        debugger::ThreadSwitchHook(Old, Next);
    KiSwapContext(Old, Next);
    // Back on Old's stack. Free stacks of threads that terminated (we're no longer running on them).
    ReapDeadThreads();
    // A kernel APC queued while it was switched out is delivered when its IRQL drops.
    if (Old->ApcState.KernelApcPending)
        HalRequestSoftwareInterrupt(APC_LEVEL);
}

// Block the current thread (its wait state is already set). Returns its WaitStatus when resumed; the caller then lowers IRQL to WaitIrql.
LONG SwapThread() {
    PKTHREAD old = Prcb.CurrentThread;
    PKTHREAD next = Prcb.NextThread;
    if (next)
        Prcb.NextThread = nullptr;
    else if (!(next = FindReadyThread(0)))
        next = Prcb.IdleThread;
    // The idle thread (the boot thread during start-up) must never block: with nothing else to run it would "switch" to itself and return at once with the wait
    // still linked (its wait block on this stack), and with another thread ready the scheduler would later resume it as the idle thread in the middle of its
    // wait. Either way the wait and timer lists get corrupted: stop with a report instead.
    if (old == Prcb.IdleThread) {
        KeBugCheckEx(0x000000E3 /*our code: wait on the idle thread*/, (ULONG)old, old->WaitReason, (ULONG)__builtin_return_address(0), 0);
    }
    SwapToThread(old, next);
    return old->WaitStatus;
}

XBAPI void FASTCALL KiUnlockDispatcherDatabase(KIRQL OldIrql) {
    if (Prcb.NextThread) {
        if (OldIrql < DISPATCH_LEVEL && !Prcb.DpcRoutineActive) {
            PKTHREAD old = Prcb.CurrentThread, next = Prcb.NextThread;
            Prcb.NextThread = nullptr;
            old->WaitIrql = OldIrql;
            if (old != Prcb.IdleThread)
                ReadyThread(old);
            SwapToThread(old, next);
            KfLowerIrql(old->WaitIrql);
            return;
        }
        if (!Prcb.DpcRoutineActive)
            HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
    }
    KfLowerIrql(OldIrql);
}

// NtYieldExecution (spec/stock/07): give the processor to any ready thread above the idle priority, lower ones included; STATUS_NO_YIELD_PERFORMED when there
// is none.
NTSTATUS YieldExecution() {
    constexpr NTSTATUS STATUS_NO_YIELD_PERFORMED = 0x40000024;
    if (!ReadySummary)
        return STATUS_NO_YIELD_PERFORMED;
    PKTHREAD t = Prcb.CurrentThread;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    t->WaitIrql = old;
    if (!Prcb.NextThread) {
        PKTHREAD next = FindReadyThread(1);
        if (!next) {
            KfLowerIrql(old);
            return STATUS_NO_YIELD_PERFORMED;
        }
        next->State = Standby;
        Prcb.NextThread = next;
    }
    t->Quantum = t->ApcState.Process->ThreadQuantum;
    t->State = Ready;
    if (t->Priority < 16) {
        SCHAR p = (SCHAR)(t->Priority - 1 - t->PriorityDecrement);
        t->Priority = p < t->BasePriority ? t->BasePriority : p;
        t->PriorityDecrement = 0;
    }
    InsertReady(t, false);
    SwapThread();
    KfLowerIrql(t->WaitIrql);
    return STATUS_SUCCESS;
}

// Quantum expired (spec/stock/07 EndQuantum): refill, decay priority, pick a same-or-higher thread.
static void EndQuantum() {
    PKTHREAD t = Prcb.CurrentThread;
    if (t == Prcb.IdleThread || t->Quantum > 0)
        return;
    PKPROCESS p = t->ApcState.Process;
    if (p->DisableQuantum && t->Priority >= 16) {
        t->Quantum = 0x7FFFFFFF;
        return;
    }
    t->Quantum = p->ThreadQuantum;
    SCHAR priority = t->Priority, newPriority = priority;
    if (priority < 16) {
        newPriority = (SCHAR)(priority - t->PriorityDecrement - 1);
        if (newPriority < t->BasePriority)
            newPriority = t->BasePriority;
        t->PriorityDecrement = 0;
    }
    if (newPriority != priority) {
        SetPriorityThread(t, newPriority);
    } else if (!Prcb.NextThread) {
        if (PKTHREAD r = FindReadyThread(priority)) {
            r->State = Standby;
            Prcb.NextThread = r;
        }
    } else {
        t->Preempted = FALSE;
    }
}

static void RetireDpcListOnDpcStack() {
    PVOID exceptionList = KiPcr.NtTib.ExceptionList;
    KiPcr.NtTib.ExceptionList = (PVOID)0xFFFFFFFF;
    KiCallOnStack(RetireDpcList, Prcb.DpcStack);
    KiPcr.NtTib.ExceptionList = exceptionList;
}

// DISPATCH_LEVEL software interrupt: drain DPCs on the DPC stack, then reschedule if needed.
void DispatchInterrupt() {
    if (!IsListEmpty(&Prcb.DpcListHead)) {
        RetireDpcListOnDpcStack();
    } else {
        // The DPC that requested this interrupt was removed again (KeRemoveQueueDpc): clear the request, or every later KeInsertQueueDpc would skip requesting
        // the DISPATCH interrupt and its DPC wait for the idle loop.
        ULONG flags = save_flags_cli();
        if (IsListEmpty(&Prcb.DpcListHead))
            Prcb.DpcInterruptRequested = FALSE;
        restore_flags(flags);
    }
    if (Prcb.QuantumEnd) {
        Prcb.QuantumEnd = 0;
        EndQuantum();
    }
    PKTHREAD next = Prcb.NextThread;
    if (!next)
        return;
    PKTHREAD old = Prcb.CurrentThread;
    Prcb.NextThread = nullptr;
    if (old != Prcb.IdleThread)
        ReadyThread(old);
    SwapToThread(old, next);
}

// Clock tick bookkeeping (spec/stock/07 "Clock tick"), at CLOCK_LEVEL.
void UpdateRunTime(KIRQL interruptedIrql) {
    PKTHREAD t = Prcb.CurrentThread;
    if (interruptedIrql > DISPATCH_LEVEL)
        Prcb.InterruptTime++;
    else if (interruptedIrql == DISPATCH_LEVEL && Prcb.DpcRoutineActive)
        Prcb.DpcTime++;
    else
        t->KernelTime++;
    t->Quantum -= 3;
    if (t->Quantum <= 0 && t != Prcb.IdleThread) {
        Prcb.QuantumEnd = 1;
        HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
    }
}

// The idle thread runs at DISPATCH_LEVEL: it drains DPCs and switches to ready threads itself.
void IdleLoop() {
    PKTHREAD idle = Prcb.IdleThread;
    for (;;) {
        cli();
        if (!IsListEmpty(&Prcb.DpcListHead)) {
            HalClearSoftwareInterrupt(DISPATCH_LEVEL);
            sti();
            RetireDpcListOnDpcStack();
            continue;
        }
        if (PKTHREAD next = Prcb.NextThread) {
            Prcb.NextThread = nullptr;
            sti();
            SwapToThread(idle, next);
            continue;
        }
        Prcb.QuantumEnd = 0;
        // Spin, as the reference does (spec/stock/01 §3: no hlt); interrupts are taken between sti and the next cli.
#ifdef XK_HOST_TEST
        __asm__ volatile("sti\n\thlt" ::: "memory"); // the host harness advances its fake clock at hlt
#else
        __asm__ volatile("sti\n\tnop" ::: "memory");
#endif
    }
}

// The boot thread becomes the idle thread (priority 0, idle process).
void InitializeScheduler(PVOID bootStackTop, PVOID bootStackLimit) {
    for (auto &head : DispatcherReadyListHead)
        InitializeListHead(&head);
    InitializeListHead(&WaitInListHead);

    InitializeProcesses();

    PKTHREAD idle = &IdleThreadObject;
    InitializeThread(idle, bootStackTop, (UCHAR *)bootStackTop - (UCHAR *)bootStackLimit, 0, nullptr, nullptr, nullptr, &IdleProcess);
    InitializeNpxArea(idle);
    idle->Priority = idle->BasePriority = 0;
    idle->State = Running;
    idle->WaitIrql = DISPATCH_LEVEL;
    Prcb.CurrentThread = Prcb.IdleThread = idle;
    Prcb.NpxThread = nullptr;
    InitializeNpx();

    Prcb.DpcStack = MmCreateKernelStack(0x3000, FALSE);
}

} // namespace xk::core
