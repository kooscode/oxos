// Deferred procedure calls (spec/stock/06 §4).
#include <core/core.h>
#include <core/scheduler.h>
#include <arch/arch.h>
#include <hardware/chipset/chipset.h>

namespace xk::core {

#define Prcb (KiPcr.PrcbData)

XBAPI void NTAPI KeInitializeDpc(PKDPC Dpc, PKDEFERRED_ROUTINE DeferredRoutine, PVOID DeferredContext) {
    Dpc->Type = DpcObject;
    Dpc->Inserted = FALSE;
    Dpc->DeferredRoutine = DeferredRoutine;
    Dpc->DeferredContext = DeferredContext;
}

XBAPI BOOLEAN NTAPI KeInsertQueueDpc(PKDPC Dpc, PVOID SystemArgument1, PVOID SystemArgument2) {
    ULONG flags = save_flags_cli(); // HIGH_LEVEL for the list update
    BOOLEAN queued = !Dpc->Inserted;
    if (queued) {
        Dpc->SystemArgument1 = SystemArgument1;
        Dpc->SystemArgument2 = SystemArgument2;
        Dpc->Inserted = TRUE;
        InsertTailList(&Prcb.DpcListHead, &Dpc->DpcListEntry);
        if (!Prcb.DpcRoutineActive && !Prcb.DpcInterruptRequested) {
            Prcb.DpcInterruptRequested = TRUE;
            HalRequestSoftwareInterrupt(DISPATCH_LEVEL);
        }
    }
    restore_flags(flags);
    return queued;
}

XBAPI BOOLEAN NTAPI KeRemoveQueueDpc(PKDPC Dpc) {
    ULONG flags = save_flags_cli();
    BOOLEAN wasInserted = Dpc->Inserted;
    if (wasInserted) {
        RemoveEntryList(&Dpc->DpcListEntry);
        Dpc->Inserted = FALSE;
    }
    restore_flags(flags);
    return wasInserted;
}

// The whole 32-bit answer, as the stock kernel gives it: 0 at thread level, DPC_ROUTINE_ACTIVE inside a DPC (a caller may test the low byte or all of
// EAX; a one-byte answer left the other 24 bits as the caller had them).
XBAPI ULONG NTAPI KeIsExecutingDpc() {
    return Prcb.DpcRoutineActive;
}

// Runs at DISPATCH_LEVEL with interrupts enabled.
void RetireDpcList() {
    Prcb.DpcRoutineActive = DPC_ROUTINE_ACTIVE;
    for (;;) {
        cli();
        if (IsListEmpty(&Prcb.DpcListHead)) {
            Prcb.DpcInterruptRequested = FALSE;
            Prcb.DpcRoutineActive = FALSE;
            sti();
            return;
        }
        PKDPC dpc = CONTAINING_RECORD(RemoveHeadList(&Prcb.DpcListHead), KDPC, DpcListEntry);
        dpc->Inserted = FALSE;
        PKDEFERRED_ROUTINE routine = dpc->DeferredRoutine;
        PVOID ctx = dpc->DeferredContext, a1 = dpc->SystemArgument1, a2 = dpc->SystemArgument2;
        sti();
        CallTitleRoutine((PVOID)routine, dpc, ctx, a1, a2);
    }
}

void InitializeDpcs() {
    InitializeListHead(&Prcb.DpcListHead);
}

} // namespace xk::core
