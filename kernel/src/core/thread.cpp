// Thread and process objects (spec/stock/07 "Thread creation").
#include <core/core.h>
#include <core/scheduler.h>
#include <core/priority_floor.h>
#include <arch/arch.h>
#include <hardware/chipset/chipset.h>
#include <memory/memory.h>
#include <objects/objects.h>
#include <runtime/runtime.h>
#include <titles/titles.h>

namespace xk::core {

#define Prcb (KiPcr.PrcbData)

extern "C" void KiThreadStartup();

KPROCESS IdleProcess, SystemProcess;

// Temporary priority floors for holders of the file system lock (priority_floor.h): one slot per concurrent holder (one writer, or shared readers).
// Every call runs at DISPATCH_LEVEL.
constexpr ULONG FLOOR_SLOTS = 6;
static PRIORITY_FLOOR_SET<FLOOR_SLOTS> Floor;

struct FloorSetPriority {
    void operator()(PKTHREAD t, SCHAR p) const {
        SetPriorityThread(t, p);
    }
};

template <class SETPRIORITY>
static inline void PriorityFloorSuspend(PRIORITY_FLOOR_SET<FLOOR_SLOTS> &S, PKTHREAD T, SETPRIORITY SetPriority) {
    if (PRIORITY_FLOOR *f = PriorityFloorFind(S, T))
        PriorityFloorSuspend(*f, T, SetPriority);
}

template <class SETPRIORITY>
static inline void PriorityFloorResume(PRIORITY_FLOOR_SET<FLOOR_SLOTS> &S, PKTHREAD T, SETPRIORITY SetPriority) {
    if (PRIORITY_FLOOR *f = PriorityFloorFind(S, T))
        PriorityFloorResume(*f, T, SetPriority);
}

static inline void PriorityFloorEnded(PRIORITY_FLOOR_SET<FLOOR_SLOTS> &S, PKTHREAD T) {
    if (PRIORITY_FLOOR *f = PriorityFloorFind(S, T))
        PriorityFloorEnded(*f, T);
}

static inline SCHAR PriorityFloorRealBase(PRIORITY_FLOOR_SET<FLOOR_SLOTS> &S, PKTHREAD T) {
    PRIORITY_FLOOR *f = PriorityFloorFind(S, T);
    return f ? PriorityFloorRealBase(*f, T) : T->BasePriority;
}

void FloorEnter(PKTHREAD Thread, SCHAR Level) {
    PRIORITY_FLOOR *f = PriorityFloorTake(Floor, Thread);
    if (f)
        PriorityFloorEnter(*f, Thread, Level, FloorSetPriority());
}

void FloorEnsure(PKTHREAD Thread, SCHAR Level) {
    if (!PriorityFloorFind(Floor, Thread))
        FloorEnter(Thread, Level);
}

void FloorLeave(PKTHREAD Thread) {
    if (PRIORITY_FLOOR *f = PriorityFloorFind(Floor, Thread))
        PriorityFloorLeave(*f, Thread, FloorSetPriority());
}

static void InitializeProcess(PKPROCESS p, SCHAR basePriority, LONG quantum);

// Reference values (spec/stock/01 §2.8): idle process base 0 / quantum 0x7F; system process base 8 / 0x3C.
void InitializeProcesses() {
    InitializeProcess(&IdleProcess, 0, 0x7F);
    InitializeProcess(&SystemProcess, 8, 0x3C);
}

static void InitializeProcess(PKPROCESS p, SCHAR basePriority, LONG quantum) {
    InitializeListHead(&p->ReadyListHead);
    InitializeListHead(&p->ThreadListHead);
    p->StackCount = 0;
    p->ThreadQuantum = quantum;
    p->BasePriority = basePriority;
    p->DisableBoost = FALSE;
    p->DisableQuantum = FALSE;
}

// Stack below StackBase: NPX area, TLS, then the switch frame KiSwapContext pops
// (ExceptionList, EFLAGS, edi, esi, ebx, ebp, return) followed by KiThreadStartup's arguments.
static void KiInitializeContextThread(PKTHREAD t, ULONG tlsDataSize, PKSYSTEM_ROUTINE systemRoutine, PVOID startRoutine, PVOID startContext) {
    InitializeNpxArea(t);
    ULONG tlsSize = (tlsDataSize + 3) & ~3u;
    ULONG *sp = (ULONG *)((UCHAR *)t->StackBase - NPX_FRAME_LENGTH - tlsSize);
    t->TlsData = tlsSize ? sp : nullptr;
    memset(sp, 0, tlsSize);

    *--sp = (ULONG)startContext;
    *--sp = (ULONG)startRoutine;
    *--sp = (ULONG)systemRoutine;
    *--sp = (ULONG)KiThreadStartup;
    *--sp = 0;     // ebp
    *--sp = 0;     // ebx
    *--sp = 0;     // esi
    *--sp = 0;     // edi
    *--sp = 0x202; // EFLAGS: IF set
    *--sp = 0xFFFFFFFF;
    t->KernelStack = sp;
}

void InitializeThread(PKTHREAD Thread, PVOID KernelStack, ULONG KernelStackSize, ULONG TlsDataSize, PKSYSTEM_ROUTINE SystemRoutine, PVOID StartRoutine,
                      PVOID StartContext, PKPROCESS Process) {
    Thread->Header.Type = ThreadObject;
    Thread->Header.Size = sizeof(KTHREAD) / sizeof(ULONG);
    Thread->Header.SignalState = 0;
    InitializeListHead(&Thread->Header.WaitListHead);
    InitializeListHead(&Thread->MutantListHead);
    InitializeListHead(&Thread->ApcState.ApcListHead[0]);
    InitializeListHead(&Thread->ApcState.ApcListHead[1]);
    Thread->ApcState.Process = Process;
    Thread->ApcState.ApcQueueable = TRUE;

    KeInitializeApc(&Thread->SuspendApc, Thread, SuspendNop, nullptr, SuspendThread, KernelMode, nullptr);
    KeInitializeSemaphore(&Thread->SuspendSemaphore, 0, 2);

    KeInitializeTimerEx(&Thread->Timer, NotificationTimer);
    Thread->TimerWaitBlock.Thread = Thread;
    Thread->TimerWaitBlock.Object = &Thread->Timer;
    Thread->TimerWaitBlock.WaitKey = (SHORT)STATUS_TIMEOUT;
    Thread->TimerWaitBlock.WaitType = WaitAny;

    Thread->StackBase = KernelStack;
    Thread->StackLimit = (UCHAR *)KernelStack - KernelStackSize;
    if (SystemRoutine)
        KiInitializeContextThread(Thread, TlsDataSize, SystemRoutine, StartRoutine, StartContext);

    Thread->Priority = Thread->BasePriority = Process->BasePriority;
    Thread->Quantum = Process->ThreadQuantum;
    Thread->DisableBoost = Process->DisableBoost;
    Thread->State = Initialized;

    KIRQL old = KeRaiseIrqlToDpcLevel();
    InsertTailList(&Process->ThreadListHead, &Thread->ThreadListEntry);
    Process->StackCount++;
    KfLowerIrql(old);
}

XBAPI PKTHREAD NTAPI KeGetCurrentThread() {
    return Prcb.CurrentThread;
}

// Terminated threads: the next thread to run frees the stack and drops the thread object's "running" reference (spec/stock/10 §5); the object lives on while
// handles or references remain. The next thread is either one coming back from a switch (scheduler.cpp, SwapToThread) or a new one at its first instruction
// (arch/context_switch.S, KiThreadStartup): a thread that ends by starting another (a title's entry thread starting its main thread) would otherwise keep
// its stack until an older thread runs again, 3 pages titles do not get (2026-11-30, test_memory with an XODK title).
static LIST_ENTRY DeadThreadListHead = {&DeadThreadListHead, &DeadThreadListHead};

void ReapDeadThreads() {
    while (!IsListEmpty(&DeadThreadListHead)) {
        PKTHREAD t = CONTAINING_RECORD(RemoveHeadList(&DeadThreadListHead), KTHREAD, ThreadListEntry);
        MmDeleteKernelStack(t->StackBase, t->StackLimit);
        t->StackBase = t->StackLimit = t->KernelStack = nullptr;
        if (t != &IdleThreadObject)
            ObfDereferenceObject(t);
    }
}

// A new thread's first code, at DISPATCH_LEVEL before it lowers it (arch/context_switch.S): the stacks of the threads that ended before it ran. A thread
// whose creation failed after it was made (PsCreateSystemThreadEx found no handle for it) ends here, before its routine is ever called (spec/stock/07).
extern "C" void KiThreadStarting() {
    ReapDeadThreads();
    if (KiPcr.PrcbData.CurrentThread->HasTerminated)
        PsTerminateSystemThread((NTSTATUS)0xC0000017); // STATUS_NO_MEMORY
}

// Terminate the current thread: signal its object, wake joiners, switch away for good.
void TerminateThread() {
    KeRaiseIrqlToDpcLevel();
    PKTHREAD t = Prcb.CurrentThread;
#if XK_TRACE_IMPORTS
    XkTraceThreadExit(t); // it may have ended inside a traced call that will never return
#endif
    t->HasTerminated = TRUE;
    PriorityFloorEnded(Floor, t);
    // Leave its queue (spec/stock/07): release the concurrency slot, and do not stay on the queue's thread list after the thread object is freed.
    if (PKQUEUE q = t->Queue) {
        RemoveEntryList(&t->QueueListEntry);
        t->Queue = nullptr;
        ActivateWaiterQueue(q);
    }
    t->State = Terminated;
    t->Header.SignalState = 1;
    if (!IsListEmpty(&t->Header.WaitListHead))
        WaitTest(&t->Header, 0);
    RemoveEntryList(&t->ThreadListEntry);
    t->ApcState.Process->StackCount--;
    NpxRelease(t);
    InsertTailList(&DeadThreadListHead, &t->ThreadListEntry);
    SwapThread();
    KeBugCheck(0x12345678); // a terminated thread was resumed
    for (;;) {
        // Not reached: KeBugCheck does not return.
    }
}

XBAPI LONG NTAPI KeSetPriorityThread(PKTHREAD Thread, LONG Priority) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    PriorityFloorSuspend(Floor, Thread, FloorSetPriority());
    LONG previous = Thread->Priority;
    Thread->Saturation = 0;
    Thread->PriorityDecrement = 0;
    Thread->Quantum = Thread->ApcState.Process->ThreadQuantum;
    SetPriorityThread(Thread, (SCHAR)Priority);
    PriorityFloorResume(Floor, Thread, FloorSetPriority());
    KiUnlockDispatcherDatabase(old);
    return previous;
}

// An increment of BASE_PRIORITY_SATURATION or more, up or down, puts a thread at the top or the bottom of its class, and is what its base priority
// reads back as while it stays there (the stock kernel's answers to the conformance title: 16 and -16).
constexpr LONG BASE_PRIORITY_SATURATION = 16;

XBAPI LONG NTAPI KeQueryBasePriorityThread(PKTHREAD Thread) {
    if (Thread->Saturation)
        return BASE_PRIORITY_SATURATION * Thread->Saturation;
    return PriorityFloorRealBase(Floor, Thread) - Thread->ApcState.Process->BasePriority;
}

// Base priority = process base + increment, kept inside the thread's class; +/-16 or beyond saturates to the top/bottom of the class. Returns what
// KeQueryBasePriorityThread gave before.
XBAPI LONG NTAPI KeSetBasePriorityThread(PKTHREAD Thread, LONG Increment) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    PriorityFloorSuspend(Floor, Thread, FloorSetPriority());
    LONG previous = KeQueryBasePriorityThread(Thread);
    LONG processBase = Thread->ApcState.Process->BasePriority;
    LONG base = processBase + Increment;
    Thread->Saturation = 0;
    if (Increment >= BASE_PRIORITY_SATURATION || Increment <= -BASE_PRIORITY_SATURATION) {
        Thread->Saturation = (CHAR)(Increment > 0 ? 1 : -1);
        base = processBase >= 16 ? (Increment > 0 ? 31 : 16) : (Increment > 0 ? 15 : 1);
    } else if (processBase >= 16) {
        base = base < 16 ? 16 : base > 31 ? 31 : base;
    } else {
        base = base < 1 ? 1 : base > 15 ? 15 : base;
    }
    SCHAR oldBase = Thread->BasePriority;
    Thread->BasePriority = (SCHAR)base;
    Thread->Quantum = Thread->ApcState.Process->ThreadQuantum;
    Thread->PriorityDecrement = 0;
    // The priority keeps what it had above the old base (a boost), but not past the top of the class: 16 and above are the real-time priorities.
    LONG priority = base >= 16 ? base : Thread->Priority - oldBase + base;
    if (priority < base)
        priority = base;
    if (base < 16 && priority > 15)
        priority = 15;
    SetPriorityThread(Thread, (SCHAR)priority);
    PriorityFloorResume(Floor, Thread, FloorSetPriority());
    KiUnlockDispatcherDatabase(old);
    return previous;
}

XBAPI BOOLEAN NTAPI KeSetDisableBoostThread(PKTHREAD Thread, BOOLEAN Disable) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    BOOLEAN previous = Thread->DisableBoost;
    Thread->DisableBoost = Disable;
    KiUnlockDispatcherDatabase(old);
    return previous;
}

// Boost a variable-priority thread that has no outstanding decrement (e.g. after I/O completion).
XBAPI void NTAPI KeBoostPriorityThread(PKTHREAD Thread, KPRIORITY Increment) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (Thread->Priority < 16 && !Thread->PriorityDecrement && !Thread->DisableBoost) {
        LONG priority = Thread->BasePriority + Increment;
        if (priority > Thread->Priority) {
            if (priority > 15)
                priority = 15;
            Thread->PriorityDecrement = (SCHAR)(priority - Thread->BasePriority);
            SetPriorityThread(Thread, (SCHAR)priority);
        }
    }
    KiUnlockDispatcherDatabase(old);
}

// Change a process's base priority and shift its threads by the same amount within their class.
XBAPI KPRIORITY NTAPI KeSetPriorityProcess(PKPROCESS Process, KPRIORITY BasePriority) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    KPRIORITY previous = Process->BasePriority;
    LONG delta = BasePriority - previous;
    Process->BasePriority = (SCHAR)BasePriority;
    for (PLIST_ENTRY e = Process->ThreadListHead.Flink; e != &Process->ThreadListHead; e = e->Flink) {
        PKTHREAD t = CONTAINING_RECORD(e, KTHREAD, ThreadListEntry);
        PriorityFloorSuspend(Floor, t, FloorSetPriority());
        LONG low = BasePriority >= 16 ? 16 : 1, high = BasePriority >= 16 ? 31 : 15;
        LONG base = t->BasePriority + delta;
        base = base < low ? low : base > high ? high : base;
        t->BasePriority = (SCHAR)base;
        t->Quantum = Process->ThreadQuantum;
        t->PriorityDecrement = 0;
        SetPriorityThread(t, (SCHAR)base);
        PriorityFloorResume(Floor, t, FloorSetPriority());
    }
    KiUnlockDispatcherDatabase(old);
    return previous;
}

} // namespace xk::core
