// Objects behind handles: events, mutants, semaphores, timers, and the Nt wait calls (spec/stock/10 §5).
#include <objects/objects.h>
#include <runtime/runtime.h>
#include <core/core.h>
#include <core/scheduler.h>

namespace xk::objects {

constexpr NTSTATUS STATUS_INVALID_PARAMETER = (NTSTATUS)0xC000000D, STATUS_MUTANT_NOT_OWNED = (NTSTATUS)0xC0000046,
                   STATUS_SEMAPHORE_LIMIT_EXCEEDED = (NTSTATUS)0xC0000047;
constexpr LONG EVENT_INCREMENT = 1, MUTANT_INCREMENT = 1, SEMAPHORE_INCREMENT = 1;

// A timer object. Set with an APC routine (NtSetTimerEx) it is associated with the thread that set it (TimerApc.Thread) until it is cancelled, set again,
// delivered (a timer without a period) or that thread ends. The association holds a reference to the object, and so does its APC while it is queued, so
// closing the handle frees nothing a queue still points at.
struct ETIMER {
    KTIMER KeTimer;
    KAPC TimerApc;
    KDPC TimerDpc;
    ETIMER *NextAssociated; // the next timer of AssociatedTimers, while ApcAssociated
    BOOLEAN ApcAssociated;
};

// The timers that are associated with a thread, linked through NextAssociated; changed at DISPATCH_LEVEL.
static ETIMER *AssociatedTimers;

static void NTAPI DeleteMutant(PVOID Object) {
    auto m = (PKMUTANT)Object;
    if (m->OwnerThread)
        KeReleaseMutant(m, MUTANT_INCREMENT, TRUE, FALSE);
}

static void NTAPI DeleteTimer(PVOID Object) {
    auto t = (ETIMER *)Object;
    KeCancelTimer(&t->KeTimer);
    KeRemoveQueueDpc(&t->TimerDpc);
}

XBAPI OBJECT_TYPE ExEventObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, nullptr, nullptr, (PVOID)0, 'vevE'};
XBAPI OBJECT_TYPE ExMutantObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, DeleteMutant, nullptr, (PVOID)0, 'atuM'};
XBAPI OBJECT_TYPE ExSemaphoreObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, nullptr, nullptr, (PVOID)0, 'ameS'};
XBAPI OBJECT_TYPE ExTimerObjectType = {ExAllocatePoolWithTag, ExFreePool, nullptr, DeleteTimer, nullptr, (PVOID)0, 'emiT'};

template <typename T>
static NTSTATUS CreateNamedObject(POBJECT_TYPE type, POBJECT_ATTRIBUTES attrs, PHANDLE handle, T init) {
    PVOID o;
    NTSTATUS status = ObCreateObject(type, attrs, sizeof(*init(nullptr)), &o);
    if (!NT_SUCCESS(status)) {
        *handle = nullptr;
        return status;
    }
    init(o);
    return ObInsertObject(o, attrs, 0, handle);
}

// --- Events

XBAPI NTSTATUS NTAPI NtCreateEvent(PHANDLE EventHandle, POBJECT_ATTRIBUTES ObjectAttributes, EVENT_TYPE EventType, BOOLEAN InitialState) {
    if (EventType != NotificationEvent && EventType != SynchronizationEvent)
        return STATUS_INVALID_PARAMETER;
    return CreateNamedObject(&ExEventObjectType, ObjectAttributes, EventHandle, [&](PVOID o) {
                             if (o)
                             KeInitializeEvent((PKEVENT)o, EventType, InitialState);
        return (PKEVENT)o;
    });
}

template <typename F> static NTSTATUS WithReferencedObject(HANDLE h, POBJECT_TYPE type, F f) {
    PVOID o;
    NTSTATUS status = ObReferenceObjectByHandle(h, type, &o);
    if (!NT_SUCCESS(status))
        return status;
    status = f(o);
    ObfDereferenceObject(o);
    return status;
}

XBAPI NTSTATUS NTAPI NtSetEvent(HANDLE EventHandle, PLONG PreviousState) {
    return WithReferencedObject(EventHandle, &ExEventObjectType, [&](PVOID o) {
                                LONG prev = KeSetEvent((PKEVENT)o, EVENT_INCREMENT, FALSE);
        if (PreviousState)
            *PreviousState = prev;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtClearEvent(HANDLE EventHandle) {
    return WithReferencedObject(EventHandle, &ExEventObjectType, [](PVOID o) {
                                ((PKEVENT)o)->Header.SignalState = 0;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtPulseEvent(HANDLE EventHandle, PLONG PreviousState) {
    return WithReferencedObject(EventHandle, &ExEventObjectType, [&](PVOID o) {
                                LONG prev = KePulseEvent((PKEVENT)o, EVENT_INCREMENT, FALSE);
        if (PreviousState)
            *PreviousState = prev;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtQueryEvent(HANDLE EventHandle, EVENT_BASIC_INFORMATION *EventInformation) {
    return WithReferencedObject(EventHandle, &ExEventObjectType, [&](PVOID o) {
                                auto e = (PKEVENT)o;
        EventInformation->EventType = (EVENT_TYPE)e->Header.Type;
        EventInformation->EventState = e->Header.SignalState;
        return STATUS_SUCCESS;
    });
}

// --- Mutants

XBAPI NTSTATUS NTAPI NtCreateMutant(PHANDLE MutantHandle, POBJECT_ATTRIBUTES ObjectAttributes, BOOLEAN InitialOwner) {
    return CreateNamedObject(&ExMutantObjectType, ObjectAttributes, MutantHandle, [&](PVOID o) {
                             if (o)
                             KeInitializeMutant((PKMUTANT)o, InitialOwner);
        return (PKMUTANT)o;
    });
}

XBAPI NTSTATUS NTAPI NtReleaseMutant(HANDLE MutantHandle, PLONG PreviousCount) {
    return WithReferencedObject(MutantHandle, &ExMutantObjectType, [&](PVOID o) {
                                auto m = (PKMUTANT)o;
        LONG prev;
        if (!core::ReleaseMutant(m, MUTANT_INCREMENT, FALSE, FALSE, &prev))
            return STATUS_MUTANT_NOT_OWNED;
        if (PreviousCount)
            *PreviousCount = prev;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtQueryMutant(HANDLE MutantHandle, MUTANT_BASIC_INFORMATION *MutantInformation) {
    return WithReferencedObject(MutantHandle, &ExMutantObjectType, [&](PVOID o) {
                                auto m = (PKMUTANT)o;
        MutantInformation->CurrentCount = m->Header.SignalState;
        MutantInformation->OwnedByCaller = m->OwnerThread == KeGetCurrentThread();
        MutantInformation->AbandonedState = m->Abandoned;
        return STATUS_SUCCESS;
    });
}

// --- Semaphores

XBAPI NTSTATUS NTAPI NtCreateSemaphore(PHANDLE SemaphoreHandle, POBJECT_ATTRIBUTES ObjectAttributes, LONG InitialCount, LONG MaximumCount) {
    if (MaximumCount <= 0 || InitialCount < 0 || InitialCount > MaximumCount)
        return STATUS_INVALID_PARAMETER;
    return CreateNamedObject(&ExSemaphoreObjectType, ObjectAttributes, SemaphoreHandle, [&](PVOID o) {
                             if (o)
                             KeInitializeSemaphore((PKSEMAPHORE)o, InitialCount, MaximumCount);
        return (PKSEMAPHORE)o;
    });
}

XBAPI NTSTATUS NTAPI NtReleaseSemaphore(HANDLE SemaphoreHandle, LONG ReleaseCount, PLONG PreviousCount) {
    if (ReleaseCount <= 0)
        return STATUS_INVALID_PARAMETER;
    return WithReferencedObject(SemaphoreHandle, &ExSemaphoreObjectType, [&](PVOID o) {
                                auto s = (PKSEMAPHORE)o;
        LONG prev;
        if (!core::ReleaseSemaphore(s, SEMAPHORE_INCREMENT, ReleaseCount, FALSE, &prev))
            return STATUS_SEMAPHORE_LIMIT_EXCEEDED;
        if (PreviousCount)
            *PreviousCount = prev;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtQuerySemaphore(HANDLE SemaphoreHandle, SEMAPHORE_BASIC_INFORMATION *SemaphoreInformation) {
    return WithReferencedObject(SemaphoreHandle, &ExSemaphoreObjectType, [&](PVOID o) {
                                auto s = (PKSEMAPHORE)o;
        SemaphoreInformation->CurrentCount = s->Header.SignalState;
        SemaphoreInformation->MaximumCount = s->Limit;
        return STATUS_SUCCESS;
    });
}

// --- Timers (optional APC to the thread that set the timer)

// At DISPATCH_LEVEL: ends the timer's association with its thread: the timer and its DPC cancelled, its APC taken off the thread's queue. Returns the
// references that go with it (the association's, and the queued APC's), which the caller drops once the IRQL is lowered; 0 when there was no association.
static ULONG EndTimerAssociation(ETIMER *Timer) {
    if (!Timer->ApcAssociated)
        return 0;
    KeCancelTimer(&Timer->KeTimer);
    KeRemoveQueueDpc(&Timer->TimerDpc);
    ETIMER **link = &AssociatedTimers;
    while (*link != Timer)
        link = &(*link)->NextAssociated;
    *link = Timer->NextAssociated;
    Timer->ApcAssociated = FALSE;
    return core::RemoveQueueApc(&Timer->TimerApc) ? 2 : 1;
}

static void DropTimerReferences(ETIMER *Timer, ULONG Count) {
    while (Count--)
        ObfDereferenceObject(Timer);
}

// The APC's kernel routine, in the thread the APC was queued to, before the timer's own routine (the APC's normal routine). The queued APC's reference is
// dropped here. An association that ended, or was made anew by another thread, since the APC left the queue: the routine is not called. A timer without a
// period: this delivery ends the association.
static void NTAPI TimerApcKernelRoutine(PKAPC Apc, PKNORMAL_ROUTINE *NormalRoutine, PVOID *, PVOID *, PVOID *) {
    auto t = CONTAINING_RECORD(Apc, ETIMER, TimerApc);
    ULONG references = 1;
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (!t->ApcAssociated || t->TimerApc.Thread != KeGetCurrentThread())
        *NormalRoutine = nullptr;
    else if (!t->KeTimer.Period)
        references += EndTimerAssociation(t);
    KfLowerIrql(old);
    DropTimerReferences(t, references);
}

static void NTAPI TimerDpcRoutine(PKDPC, PVOID Context, PVOID SystemArgument1, PVOID SystemArgument2) {
    auto t = (ETIMER *)Context;
    if (t->ApcAssociated && KeInsertQueueApc(&t->TimerApc, SystemArgument1, SystemArgument2, 0))
        ObfReferenceObject(t); // the queued APC's
}

// A thread ends (PsTerminateSystemThread): the timers associated with it are cancelled and their APCs taken off its queue.
void RundownThreadTimers(PKTHREAD Thread) {
    for (;;) {
        KIRQL old = KeRaiseIrqlToDpcLevel();
        ETIMER *timer = AssociatedTimers;
        while (timer && timer->TimerApc.Thread != Thread)
            timer = timer->NextAssociated;
        ULONG references = timer ? EndTimerAssociation(timer) : 0;
        KfLowerIrql(old);
        if (!timer)
            return;
        DropTimerReferences(timer, references);
    }
}

XBAPI NTSTATUS NTAPI NtCreateTimer(PHANDLE TimerHandle, POBJECT_ATTRIBUTES ObjectAttributes, TIMER_TYPE TimerType) {
    if (TimerType != NotificationTimer && TimerType != SynchronizationTimer)
        return STATUS_INVALID_PARAMETER;
    return CreateNamedObject(&ExTimerObjectType, ObjectAttributes, TimerHandle, [&](PVOID o) {
                             auto t = (ETIMER *)o;
        if (t) {
            KeInitializeTimerEx(&t->KeTimer, TimerType);
            KeInitializeDpc(&t->TimerDpc, TimerDpcRoutine, t);
            t->ApcAssociated = FALSE;
        }
        return t;
    });
}

XBAPI NTSTATUS NTAPI NtSetTimerEx(HANDLE TimerHandle, PLARGE_INTEGER DueTime, PTIMER_APC_ROUTINE TimerApcRoutine, KPROCESSOR_MODE ApcMode, PVOID TimerContext,
                                  BOOLEAN ResumeTimer, LONG Period, PBOOLEAN PreviousState) {
    if (Period < 0)
        return STATUS_INVALID_PARAMETER;
    return WithReferencedObject(TimerHandle, &ExTimerObjectType, [&](PVOID o) {
                                auto t = (ETIMER *)o;
        KIRQL old = KeRaiseIrqlToDpcLevel();
        BOOLEAN state = t->KeTimer.Header.SignalState != 0;
        ULONG references = EndTimerAssociation(t); // an APC still queued from the last setting goes with it
        KeCancelTimer(&t->KeTimer);
        KeRemoveQueueDpc(&t->TimerDpc);
        if (TimerApcRoutine) {
            // Called as the APC's normal routine (three 32-bit arguments, stdcall); cast through void (*)() for clang 19+ (as in io_requests.cpp).
            KeInitializeApc(&t->TimerApc, KeGetCurrentThread(), TimerApcKernelRoutine, nullptr, (PKNORMAL_ROUTINE)(void (*)())TimerApcRoutine, ApcMode,
                            TimerContext);
            t->NextAssociated = AssociatedTimers;
            AssociatedTimers = t;
            t->ApcAssociated = TRUE;
            ObfReferenceObject(t); // the association's
        }
        KeSetTimerEx(&t->KeTimer, *DueTime, Period, TimerApcRoutine ? &t->TimerDpc : nullptr);
        KfLowerIrql(old);
        DropTimerReferences(t, references);
        if (PreviousState)
            *PreviousState = state;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtCancelTimer(HANDLE TimerHandle, PBOOLEAN CurrentState) {
    return WithReferencedObject(TimerHandle, &ExTimerObjectType, [&](PVOID o) {
                                auto t = (ETIMER *)o;
        KIRQL old = KeRaiseIrqlToDpcLevel();
        ULONG references = EndTimerAssociation(t); // its APC routine is not called any more, queued or not
        KeCancelTimer(&t->KeTimer);
        KeRemoveQueueDpc(&t->TimerDpc);
        KfLowerIrql(old);
        DropTimerReferences(t, references);
        if (CurrentState)
            *CurrentState = t->KeTimer.Header.SignalState != 0;
        return STATUS_SUCCESS;
    });
}

XBAPI NTSTATUS NTAPI NtQueryTimer(HANDLE TimerHandle, TIMER_BASIC_INFORMATION *TimerInformation) {
    return WithReferencedObject(TimerHandle, &ExTimerObjectType, [&](PVOID o) {
                                auto t = (ETIMER *)o;
        LONGLONG remaining = 0;
        if (t->KeTimer.Header.Inserted)
            remaining = (LONGLONG)t->KeTimer.DueTime - (LONGLONG)KeQueryInterruptTime();
        TimerInformation->RemainingTime.QuadPart = remaining > 0 ? remaining : 0;
        TimerInformation->TimerState = t->KeTimer.Header.SignalState != 0;
        return STATUS_SUCCESS;
    });
}

// --- Waits through handles (WaitReason UserRequest)

XBAPI NTSTATUS NTAPI NtWaitForSingleObjectEx(HANDLE Handle, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout) {
    PVOID o;
    NTSTATUS status = ObReferenceObjectByHandle(Handle, nullptr, &o);
    if (!NT_SUCCESS(status))
        return status;
    status = KeWaitForSingleObject(GetWaitableObject(o), UserRequest, WaitMode, Alertable, Timeout);
    ObfDereferenceObject(o);
    return status;
}

XBAPI NTSTATUS NTAPI NtWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout) {
    return NtWaitForSingleObjectEx(Handle, UserMode, Alertable, Timeout);
}

XBAPI NTSTATUS NTAPI NtWaitForMultipleObjectsEx(ULONG Count, HANDLE Handles[], WAIT_TYPE WaitType, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable,
                                                PLARGE_INTEGER Timeout) {
    if (Count == 0 || Count > 64 || (WaitType != WaitAll && WaitType != WaitAny))
        return STATUS_INVALID_PARAMETER;
    PVOID objects[64], waitables[64];
    KWAIT_BLOCK blocks[64];
    NTSTATUS status = STATUS_SUCCESS;
    ULONG n = 0;
    for (; n < Count; n++) {
        // As the stock kernel answers (the conformance title's ob.wait.multiple): the calling thread's own pseudo handle is not taken in this call,
        // and a wait for all of them cannot name the same object twice (a wait for any may).
        status = Handles[n] == NtCurrentThread() ? STATUS_INVALID_HANDLE : ObReferenceObjectByHandle(Handles[n], nullptr, &objects[n]);
        if (!NT_SUCCESS(status))
            break;
        waitables[n] = GetWaitableObject(objects[n]);
        for (ULONG i = 0; i < n; i++) {
            if (WaitType == WaitAll && objects[i] == objects[n])
                status = STATUS_INVALID_PARAMETER_MIX;
        }
        if (!NT_SUCCESS(status)) {
            n++; // this one is referenced too
            break;
        }
    }
    if (NT_SUCCESS(status)) {
        status = KeWaitForMultipleObjects(Count, waitables, WaitType, UserRequest, WaitMode, Alertable, Timeout, blocks);
    }
    while (n)
        ObfDereferenceObject(objects[--n]);
    return status;
}

XBAPI NTSTATUS NTAPI NtSignalAndWaitForSingleObjectEx(HANDLE SignalHandle, HANDLE WaitHandle, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable,
                                                      PLARGE_INTEGER Timeout) {
    PVOID signal, wait;
    NTSTATUS status = ObReferenceObjectByHandle(SignalHandle, nullptr, &signal);
    if (!NT_SUCCESS(status))
        return status;
    status = ObReferenceObjectByHandle(WaitHandle, nullptr, &wait);
    if (!NT_SUCCESS(status)) {
        ObfDereferenceObject(signal);
        return status;
    }
    POBJECT_TYPE type = OBJECT_TO_OBJECT_HEADER(signal)->Type;
    // Signal with Wait=TRUE so the wait starts atomically at DISPATCH_LEVEL. A signal that cannot be made (a semaphore at its limit, a mutant the caller
    // does not own) is the call's status, and nothing is waited for.
    LONG previous;
    if (type == &ExEventObjectType)
        KeSetEvent((PKEVENT)signal, EVENT_INCREMENT, TRUE);
    else if (type == &ExSemaphoreObjectType)
        status = core::ReleaseSemaphore((PKSEMAPHORE)signal, SEMAPHORE_INCREMENT, 1, TRUE, &previous) ? STATUS_SUCCESS : STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    else if (type == &ExMutantObjectType)
        status = core::ReleaseMutant((PKMUTANT)signal, MUTANT_INCREMENT, FALSE, TRUE, &previous) ? STATUS_SUCCESS : STATUS_MUTANT_NOT_OWNED;
    else
        status = STATUS_OBJECT_TYPE_MISMATCH;
    if (NT_SUCCESS(status))
        status = KeWaitForSingleObject(GetWaitableObject(wait), UserRequest, WaitMode, Alertable, Timeout);
    ObfDereferenceObject(wait);
    ObfDereferenceObject(signal);
    return status;
}

// Any ready thread gets the processor, lower priorities included (spec/stock/07); not a zero-length delay, which only yields to equal or higher priorities.
XBAPI NTSTATUS NTAPI NtYieldExecution() {
    return core::YieldExecution();
}

} // namespace xk::objects
