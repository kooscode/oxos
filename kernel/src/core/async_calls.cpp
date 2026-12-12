// Asynchronous procedure calls, alerts, suspend/resume (spec/stock/08).
//
// Kernel APCs (ApcListHead[KernelMode]) are delivered by the APC_LEVEL software interrupt. "User" APCs (ApcListHead[UserMode]) only run when an alertable
// user-mode wait returns STATUS_USER_APC: the Xbox has no user mode, so the wait routine itself runs them at PASSIVE_LEVEL before returning.
#include <core/core.h>
#include <arch/arch.h>
#include <core/scheduler.h>
#include <hardware/chipset/chipset.h>
#include <memory/memory.h>

namespace xk::core {

#define Prcb (KiPcr.PrcbData)

XBAPI void NTAPI KeInitializeApc(PKAPC Apc, PKTHREAD Thread, PKKERNEL_ROUTINE KernelRoutine, PKRUNDOWN_ROUTINE RundownRoutine, PKNORMAL_ROUTINE NormalRoutine,
                                 KPROCESSOR_MODE ApcMode, PVOID NormalContext) {
    Apc->Type = ApcObject;
    Apc->Thread = Thread;
    Apc->KernelRoutine = (PVOID)KernelRoutine;
    Apc->RundownRoutine = (PVOID)RundownRoutine;
    Apc->NormalRoutine = (PVOID)NormalRoutine;
    if (NormalRoutine) {
        Apc->ApcMode = ApcMode;
        Apc->NormalContext = NormalContext;
    } else { // special kernel APC
        Apc->ApcMode = KernelMode;
        Apc->NormalContext = nullptr;
    }
    Apc->Inserted = FALSE;
}

// At DISPATCH_LEVEL. Special APCs go after existing special APCs, normal APCs at the tail.
bool InsertQueueApc(PKAPC Apc, LONG Increment) {
    if (Apc->Inserted)
        return false;
    PKTHREAD t = Apc->Thread;
    PLIST_ENTRY head = &t->ApcState.ApcListHead[(UCHAR)Apc->ApcMode];
    if (!Apc->NormalRoutine) {
        PLIST_ENTRY e = head->Flink;
        while (e != head && !CONTAINING_RECORD(e, KAPC, ApcListEntry)->NormalRoutine)
            e = e->Flink;
        InsertTailList(e, &Apc->ApcListEntry); // insert before e
    } else {
        InsertTailList(head, &Apc->ApcListEntry);
    }
    Apc->Inserted = TRUE;

    if (Apc->ApcMode == KernelMode) {
        t->ApcState.KernelApcPending = TRUE;
        if (t->State == Running) {
            HalRequestSoftwareInterrupt(APC_LEVEL);
        } else if (t->State == Waiting && t->WaitIrql == PASSIVE_LEVEL &&
                   (!Apc->NormalRoutine || (!t->KernelApcDisable && !t->ApcState.KernelApcInProgress))) {
            UnwaitThread(t, STATUS_KERNEL_APC, Increment);
        }
    } else if (t->State == Waiting && t->WaitMode == UserMode && t->Alertable) {
        t->ApcState.UserApcPending = TRUE;
        UnwaitThread(t, STATUS_USER_APC, Increment);
    }
    return true;
}

XBAPI BOOLEAN NTAPI KeInsertQueueApc(PKAPC Apc, PVOID SystemArgument1, PVOID SystemArgument2, LONG Increment) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    BOOLEAN inserted = FALSE;
    if (Apc->Thread->ApcState.ApcQueueable) {
        Apc->SystemArgument1 = SystemArgument1;
        Apc->SystemArgument2 = SystemArgument2;
        inserted = InsertQueueApc(Apc, Increment);
    }
    KiUnlockDispatcherDatabase(old);
    return inserted;
}

// At DISPATCH_LEVEL: takes a queued APC off its thread's list; false when it was not queued (never queued, delivered, or being delivered).
bool RemoveQueueApc(PKAPC Apc) {
    if (!Apc->Inserted)
        return false;
    RemoveEntryList(&Apc->ApcListEntry);
    Apc->Inserted = FALSE;
    KAPC_STATE &state = Apc->Thread->ApcState;
    if (IsListEmpty(&state.ApcListHead[(UCHAR)Apc->ApcMode])) {
        if (Apc->ApcMode == KernelMode)
            state.KernelApcPending = FALSE;
        else
            state.UserApcPending = FALSE;
    }
    return true;
}

static PKAPC DequeueApc(PLIST_ENTRY head) {
    PKAPC apc = CONTAINING_RECORD(head->Flink, KAPC, ApcListEntry);
    RemoveEntryList(&apc->ApcListEntry);
    apc->Inserted = FALSE;
    return apc;
}

// APC_LEVEL software interrupt: deliver kernel-mode APCs of the current thread.
void DeliverApc() {
    PKTHREAD t = Prcb.CurrentThread;
    KIRQL old = KeRaiseIrqlToSynchLevel();
    t->ApcState.KernelApcPending = FALSE;
    PLIST_ENTRY head = &t->ApcState.ApcListHead[KernelMode];
    while (!IsListEmpty(head)) {
        PKAPC apc = CONTAINING_RECORD(head->Flink, KAPC, ApcListEntry);
        auto kernelRoutine = (PKKERNEL_ROUTINE)apc->KernelRoutine;
        auto normalRoutine = (PKNORMAL_ROUTINE)apc->NormalRoutine;
        PVOID ctx = apc->NormalContext, a1 = apc->SystemArgument1, a2 = apc->SystemArgument2;
        bool normalRan = false;
        if (!normalRoutine) { // special APC: kernel routine only, at APC_LEVEL
            DequeueApc(head);
            KfLowerIrql(old);
            CallTitleRoutine((PVOID)kernelRoutine, apc, &normalRoutine, &ctx, &a1, &a2);
        } else {
            if (t->ApcState.KernelApcInProgress || t->KernelApcDisable)
                break;
            DequeueApc(head);
            KfLowerIrql(old);
            CallTitleRoutine((PVOID)kernelRoutine, apc, &normalRoutine, &ctx, &a1, &a2);
            if (normalRoutine) {
                t->ApcState.KernelApcInProgress = TRUE;
                KfLowerIrql(PASSIVE_LEVEL);
                CallTitleRoutine((PVOID)normalRoutine, ctx, a1, a2);
                KfRaiseIrql(APC_LEVEL);
                normalRan = true;
            }
        }
        KeRaiseIrqlToSynchLevel();
        // Only the normal routine that has just returned ends "in progress": a special APC delivered while one runs (an I/O completion) must not, or the
        // next normal APC would start inside it (spec/stock/08, Delivery: normal kernel APCs never nest).
        if (normalRan)
            t->ApcState.KernelApcInProgress = FALSE;
    }
    KfLowerIrql(old);
}

// Run queued user-mode APCs after an alertable wait returned STATUS_USER_APC (PASSIVE_LEVEL).
void ExecuteUserApcs() {
    PKTHREAD t = Prcb.CurrentThread;
    KIRQL old = KeRaiseIrqlToSynchLevel();
    t->ApcState.UserApcPending = FALSE;
    PLIST_ENTRY head = &t->ApcState.ApcListHead[UserMode];
    while (!IsListEmpty(head)) {
        PKAPC apc = DequeueApc(head);
        auto kernelRoutine = (PKKERNEL_ROUTINE)apc->KernelRoutine;
        auto normalRoutine = (PKNORMAL_ROUTINE)apc->NormalRoutine;
        PVOID ctx = apc->NormalContext, a1 = apc->SystemArgument1, a2 = apc->SystemArgument2;
        KfLowerIrql(old);
        CallTitleRoutine((PVOID)kernelRoutine, apc, &normalRoutine, &ctx, &a1, &a2);
        if (normalRoutine)
            CallTitleRoutine((PVOID)normalRoutine, ctx, a1, a2);
        KeRaiseIrqlToSynchLevel();
    }
    KfLowerIrql(old);
}

XBAPI void NTAPI KeEnterCriticalRegion() {
    Prcb.CurrentThread->KernelApcDisable--;
}

XBAPI void NTAPI KeLeaveCriticalRegion() {
    PKTHREAD t = Prcb.CurrentThread;
    if (++t->KernelApcDisable == 0 && !IsListEmpty(&t->ApcState.ApcListHead[KernelMode])) {
        t->ApcState.KernelApcPending = TRUE;
        HalRequestSoftwareInterrupt(APC_LEVEL);
    }
}

// --- Alerts

XBAPI BOOLEAN NTAPI KeTestAlertThread(KPROCESSOR_MODE AlertMode) {
    PKTHREAD t = Prcb.CurrentThread;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    BOOLEAN alerted = t->Alerted[(UCHAR)AlertMode];
    if (alerted)
        t->Alerted[(UCHAR)AlertMode] = FALSE;
    else if (AlertMode == UserMode && !IsListEmpty(&t->ApcState.ApcListHead[UserMode]))
        t->ApcState.UserApcPending = TRUE;
    KiUnlockDispatcherDatabase(old);
    return alerted;
}

static void AlertThread(PKTHREAD Thread, KPROCESSOR_MODE AlertMode) {
    if (Thread->Alerted[(UCHAR)AlertMode])
        return;
    if (Thread->State == Waiting && Thread->Alertable && AlertMode <= Thread->WaitMode)
        UnwaitThread(Thread, STATUS_ALERTED, 2);
    else
        Thread->Alerted[(UCHAR)AlertMode] = TRUE;
}

XBAPI BOOLEAN NTAPI KeAlertThread(PKTHREAD Thread, KPROCESSOR_MODE AlertMode) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    BOOLEAN previous = Thread->Alerted[(UCHAR)AlertMode];
    AlertThread(Thread, AlertMode);
    KiUnlockDispatcherDatabase(old);
    return previous;
}

// --- Suspend / resume: the suspend APC's normal routine waits on the thread's suspend semaphore.

constexpr CHAR MAXIMUM_SUSPEND_COUNT = 0x7F;

void NTAPI SuspendNop(PKAPC, PKNORMAL_ROUTINE *, PVOID *, PVOID *, PVOID *) {
    // The suspend APC's kernel routine has nothing to do: its normal routine, SuspendThread, waits.
}

void NTAPI SuspendThread(PVOID, PVOID, PVOID) {
    PKTHREAD t = Prcb.CurrentThread;
    KeWaitForSingleObject(&t->SuspendSemaphore, Suspended, KernelMode, FALSE, nullptr);
}

static void Resume(PKTHREAD Thread) {
    if (Thread->SuspendCount && --Thread->SuspendCount == 0) {
        Thread->SuspendSemaphore.Header.SignalState++;
        WaitTest(&Thread->SuspendSemaphore.Header, 0);
    }
}

// The current thread is ending (PsTerminateSystemThread, at PASSIVE_LEVEL): what it owns and what is queued to it is given up, so that nothing refers to
// the thread object once it is freed.
// - Its mutants are handed on as abandoned: the next owner's wait returns STATUS_ABANDONED.
// - It takes no more APCs and cannot stay suspended; the kernel-mode APCs queued before run as the IRQL drops.
// - The user-mode APCs it never ran are run down: their rundown routine is called, or the block freed when they have none (NtQueueApcThread's).
// - A kernel-mode APC still queued after that (the thread ends with its kernel APCs disabled) is bug check 0x20, KERNEL_APC_PENDING_DURING_EXIT.
void RundownThread() {
    PKTHREAD t = Prcb.CurrentThread;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    while (!IsListEmpty(&t->MutantListHead))
        KeReleaseMutant(CONTAINING_RECORD(t->MutantListHead.Flink, KMUTANT, MutantListEntry), 1, TRUE, FALSE);
    t->ApcState.ApcQueueable = FALSE;
    if (t->SuspendCount) {
        t->SuspendCount = 0;
        t->SuspendSemaphore.Header.SignalState++;
    }
    KfLowerIrql(old);
    old = KeRaiseIrqlToDpcLevel();
    PLIST_ENTRY user = &t->ApcState.ApcListHead[UserMode];
    while (!IsListEmpty(user)) {
        PKAPC apc = DequeueApc(user);
        KfLowerIrql(old);
        if (apc->RundownRoutine)
            CallTitleRoutine(apc->RundownRoutine, apc);
        else
            ExFreePool(apc);
        old = KeRaiseIrqlToDpcLevel();
    }
    t->ApcState.UserApcPending = FALSE;
    PLIST_ENTRY kernel = &t->ApcState.ApcListHead[KernelMode];
    if (!IsListEmpty(kernel))
        KeBugCheckEx(0x20, (ULONG_PTR)CONTAINING_RECORD(kernel->Flink, KAPC, ApcListEntry), (ULONG_PTR)t->KernelApcDisable, old, 0);
    KfLowerIrql(old);
}

// The suspension behind KeSuspendThread and NtSuspendThread. False: the thread is suspended MAXIMUM_SUSPEND_COUNT times already, and nothing changed.
bool SuspendOnce(PKTHREAD Thread, ULONG *Previous) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    CHAR previous = Thread->SuspendCount;
    bool counted = previous != MAXIMUM_SUSPEND_COUNT;
    if (counted && Thread->ApcState.ApcQueueable) {
        Thread->SuspendCount++;
        if (previous == 0 && !InsertQueueApc(&Thread->SuspendApc, 0))
            Thread->SuspendSemaphore.Header.SignalState--;
    }
    KiUnlockDispatcherDatabase(old);
    *Previous = (ULONG)previous;
    return counted;
}

XBAPI ULONG NTAPI KeSuspendThread(PKTHREAD Thread) {
    ULONG previous;
    if (!SuspendOnce(Thread, &previous))
        KeBugCheckEx(0x1E, 0xC000004A /*STATUS_SUSPEND_COUNT_EXCEEDED*/, (ULONG)Thread, 0, 0);
    return previous;
}

XBAPI ULONG NTAPI KeResumeThread(PKTHREAD Thread) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    CHAR previous = Thread->SuspendCount;
    Resume(Thread);
    KiUnlockDispatcherDatabase(old);
    return (ULONG)previous;
}

XBAPI ULONG NTAPI KeAlertResumeThread(PKTHREAD Thread) {
    KIRQL old = KeRaiseIrqlToDpcLevel();
    AlertThread(Thread, KernelMode);
    CHAR previous = Thread->SuspendCount;
    Resume(Thread);
    KiUnlockDispatcherDatabase(old);
    return (ULONG)previous;
}

} // namespace xk::core
