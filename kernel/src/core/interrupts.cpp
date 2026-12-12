// IRQL, software interrupts and hardware interrupt dispatch (spec/stock/06 §1-3).
//
// Device interrupts are masked in the PIC as soon as IRQL reaches their level (eager masking), so a hardware interrupt never arrives at or below the current
// IRQL and nothing has to be replayed. APC/DISPATCH software interrupts are pending bits delivered when IRQL drops below them.
#include <core/core.h>
#include <core/scheduler.h>
#include <diagnostics/diagnostics.h>
#include <arch/arch.h>
#include <hardware/chipset/chipset.h>
#include <io/io.h>
#include <memory/memory.h>
#include <hardware/usb/pad_reports.h>
#include <debugger/debug_port.h>

namespace xk::core {

constexpr ULONG SWI_APC = 1u << APC_LEVEL, SWI_DISPATCH = 1u << DISPATCH_LEVEL;

static volatile ULONG PendingSoftwareInterrupts;
static PKINTERRUPT InterruptObjects[16];
volatile ULONG IrqCounts[16]; // diagnostics: interrupts taken per IRQ line (the interrupt-storm detector; a debugger reads them)

// Interrupts are disabled on entry and exit; enabled while a handler runs.
void DeliverSoftwareInterrupts() {
    for (;;) {
        KIRQL current = KiPcr.Irql;
        if ((PendingSoftwareInterrupts & SWI_DISPATCH) && current < DISPATCH_LEVEL) {
            PendingSoftwareInterrupts &= ~SWI_DISPATCH;
            KiPcr.Irql = DISPATCH_LEVEL;
            sti();
            DispatchInterrupt();
            cli();
            KiPcr.Irql = current;
            continue;
        }
        if ((PendingSoftwareInterrupts & SWI_APC) && current < APC_LEVEL) {
            PendingSoftwareInterrupts &= ~SWI_APC;
            KiPcr.Irql = APC_LEVEL;
            sti();
            DeliverApc();
            cli();
            KiPcr.Irql = current;
            continue;
        }
        return;
    }
}

XBAPI KIRQL NTAPI KeGetCurrentIrql() {
    return KiPcr.Irql;
}

XBAPI KIRQL FASTCALL KfRaiseIrql(KIRQL NewIrql) {
    KIRQL old = KiPcr.Irql;
    // Never lower (NT's rule; checked builds bug-check): the boot runs at HIGH_LEVEL, and the IDE driver's "raise to the channel IRQL" would otherwise drop to
    // 12 for a whole device probe, with the PIC mask and the IRQL apart.
    if (NewIrql < old)
        return old;
    if (NewIrql > DISPATCH_LEVEL) {
        ULONG flags = save_flags_cli();
        KiPcr.Irql = NewIrql;
        hardware::chipset::SetIrqlMask(NewIrql);
        restore_flags(flags);
    } else {
        KiPcr.Irql = NewIrql;
    }
    return old;
}

XBAPI void FASTCALL KfLowerIrql(KIRQL NewIrql) {
    ULONG flags = save_flags_cli();
    KIRQL old = KiPcr.Irql;
    KiPcr.Irql = NewIrql;
    if (old > DISPATCH_LEVEL)
        hardware::chipset::SetIrqlMask(NewIrql);
    if (PendingSoftwareInterrupts)
        DeliverSoftwareInterrupts();
    restore_flags(flags);
}

XBAPI KIRQL NTAPI KeRaiseIrqlToDpcLevel() {
    return KfRaiseIrql(DISPATCH_LEVEL);
}

XBAPI KIRQL NTAPI KeRaiseIrqlToSynchLevel() {
    return KfRaiseIrql(SYNCH_LEVEL);
}

XBAPI void FASTCALL HalRequestSoftwareInterrupt(KIRQL RequestIrql) {
    ULONG flags = save_flags_cli();
    PendingSoftwareInterrupts |= 1u << RequestIrql;
    if (RequestIrql > KiPcr.Irql)
        DeliverSoftwareInterrupts();
    restore_flags(flags);
}

XBAPI void FASTCALL HalClearSoftwareInterrupt(KIRQL RequestIrql) {
    ULONG flags = save_flags_cli();
    PendingSoftwareInterrupts &= ~(1u << RequestIrql);
    restore_flags(flags);
}

#if XK_DEBUG_SERIAL
// Hang dump (serial builds): when the sampler finds a stall three times in a row (15 s, CheckForStall), every thread's state, what it waits on, and the
// first return addresses into the title's image found on its stack, so a title that waits for ever names its call site and the object.
static void DumpThreads() {
    PLIST_ENTRY head = &SystemProcess.ThreadListHead;
    ULONG count = 0;
    for (PLIST_ENTRY e = head->Flink; e != head && count < 64; e = e->Flink, count++) {
        PKTHREAD t = CONTAINING_RECORD(e, KTHREAD, ThreadListEntry);
        XK_SERIAL("hang: thread %p timeout timer %p inserted %u\n", t, &t->Timer, (unsigned)t->Timer.Header.Inserted);
        XK_SERIAL("hang: thread %p state %u reason %u priority %d wait status %08lx alertable %u\n", t, (unsigned)t->State, (unsigned)t->WaitReason,
                  (int)t->Priority, (ULONG)t->WaitStatus, (unsigned)t->Alertable);
        if (t->State == Waiting) {
            PKWAIT_BLOCK first = t->WaitBlockList, b = first;
            for (ULONG i = 0; b && i < 8; i++) {
                auto object = (DISPATCHER_HEADER *)b->Object;
                XK_SERIAL("hang:   waits on %p type %u signal %ld (wait type %d)\n", object, object ? (unsigned)object->Type : 0u,
                          object ? (long)object->SignalState : 0L, (int)b->WaitType);
                b = b->NextWaitBlock;
                if (b == first)
                    break;
            }
        }
        // The thread's I/O requests that have not completed: operation, the device and driver now holding it.
        PLIST_ENTRY irps = &((PETHREAD)t)->IrpList;
        ULONG n = 0;
        for (PLIST_ENTRY i = irps->Flink; i && i != irps && n < 8; i = i->Flink, n++) {
            PIRP irp = CONTAINING_RECORD(i, IRP, ThreadListEntry);
            PFILE_OBJECT file = irp->Tail.Overlay.OriginalFileObject;
            PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(irp);
            PDEVICE_OBJECT device = stack->DeviceObject;
            XK_SERIAL("hang:   irp %p location %d major %u device %p type %u dispatch %p file %p (device %p event "
                      "%p) length %lx offset %lx:%08lx status %08lx\n", irp, (int)irp->CurrentLocation,
                      (unsigned)stack->MajorFunction, device, device ? (unsigned)device->DeviceType : 0u,
                      device && device->DriverObject ? (PVOID)device->DriverObject->MajorFunction[stack->MajorFunction]
                                                     : nullptr,
                      file, file ? file->DeviceObject : nullptr, file ? (PVOID)&file->Event : nullptr,
                      stack->Parameters.Read.Length, (ULONG)(stack->Parameters.Read.ByteOffset.QuadPart >> 32),
                      (ULONG)stack->Parameters.Read.ByteOffset.QuadPart, (ULONG)irp->IoStatus.Status);
        }
        auto sp = (PULONG)t->KernelStack, top = (PULONG)t->StackBase;
        if (sp < (PULONG)t->StackLimit || sp >= top)
            continue;
        ULONG found = 0;
        XK_SERIAL("hang:   title return addresses:");
        // Only values that follow a call instruction in a mapped page: call rel32 (E8), call [abs] (FF 15), or a register / memory call (FF /2, 2 to 7 bytes
        // long).
        for (; sp < top && found < 24; sp++) {
            ULONG r = *sp;
            if (r < 0x11000 || r >= 0x800000 || !MmIsAddressValid((PVOID)(r - 7)) || !MmIsAddressValid((PVOID)r))
                continue;
            auto c = (const UCHAR *)r;
            bool call = c[-5] == 0xE8 || (c[-6] == 0xFF && c[-5] == 0x15);
            for (int size = 2; !call && size <= 7; size++)
                call = c[-size] == 0xFF && ((c[-size + 1] >> 3) & 7) == 2;
            if (call) {
                XK_SERIAL(" %08lx", r);
                found++;
            }
        }
        XK_SERIAL("\n");
    }
    XK_SERIAL("hang: DPC list %s, software interrupts pending %#lx, IRQL %u\n", IsListEmpty(&KiPcr.PrcbData.DpcListHead) ? "empty" : "not empty",
              (ULONG)PendingSoftwareInterrupts, (unsigned)KiPcr.Irql);
    DumpTimers();
}

// The hang dump runs on its own thread at priority 1: printed from the clock interrupt, it held up every thread for as long as the serial port took (a
// title that only looked idle lost its sound). The sampler queues HangCheckDpc, which wakes the thread on a stall; the thread takes the snapshot at
// DISPATCH_LEVEL into HangDumpText, where nothing changes meanwhile, and prints it at PASSIVE_LEVEL, where every other thread comes first.
static KDPC HangCheckDpc;        // queued by the sampler at each sample
static KEVENT HangDumpEvent;     // set by HangCheckDpc on a stall, waited for by the thread
static bool HangDumpThreadReady; // StartHangDumps has run (before it, the sampler dumps in place)
static char HangDumpText[16384]; // the snapshot
PKTHREAD TitleMainThread;        // the thread that entered the running title (titles::TitleThread)

// Context switches to the title's threads so far: those started in title code (below 0x80000000; an XODK title's entry thread starts its main thread
// there and ends) and the thread that entered the title. DISPATCH_LEVEL, where the thread list does not change.
static ULONG CountTitleThreadSwitches() {
    ULONG switches = 0, count = 0;
    for (PLIST_ENTRY e = SystemProcess.ThreadListHead.Flink; e != &SystemProcess.ThreadListHead && count < 64; e = e->Flink, count++) {
        PKTHREAD t = CONTAINING_RECORD(e, KTHREAD, ThreadListEntry);
        if ((ULONG)((PETHREAD)t)->StartAddress < 0x80000000 || t == TitleMainThread)
            switches += t->ContextSwitches;
    }
    return switches;
}

// A stall: nothing to run at the sample (Idle), and none of the title's threads has run since the last one; three in a row (15 s) wake the dump thread,
// and twelve once more. Idle alone was not enough: a title that sleeps until the next frame is idle at most samples, and got a dump every 15 s while it
// held 60 frames a second. Kernel threads (an extension's run loop) do not count: they run on while a title waits for ever.
static void NTAPI CheckForStall(PKDPC, PVOID, PVOID Idle, PVOID) {
    static ULONG stalledSamples, titleSwitches;
    ULONG switches = CountTitleThreadSwitches();
    bool stalled = Idle && switches == titleSwitches;
    titleSwitches = switches;
    stalledSamples = stalled ? stalledSamples + 1 : 0;
    if (stalledSamples == 3 || stalledSamples == 12)
        core::SignalEvent(&HangDumpEvent);
}

static void NTAPI RunHangDumps(PVOID) {
    for (;;) {
        core::WaitForObject(&HangDumpEvent);
        KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
        diagnostics::StartLogCapture(HangDumpText, sizeof(HangDumpText));
        DumpThreads();
        ULONG length = diagnostics::StopLogCapture();
        KfLowerIrql(old);
        diagnostics::PrintLogText(HangDumpText, length);
    }
}

void StartHangDumps() {
    KeInitializeDpc(&HangCheckDpc, CheckForStall, nullptr);
    KeInitializeEvent(&HangDumpEvent, SynchronizationEvent, FALSE);
    HangDumpThreadReady = CreateSystemThread(RunHangDumps, nullptr, 0, 1) != nullptr;
}
#endif

// Called from the IRQ entry stubs with interrupts disabled.
extern "C" void KiDispatchHardwareInterrupt(ULONG irq) {
    if (hardware::chipset::IsSpuriousIrq(irq))
        return;
    // The start-up watchdog (diagnostics/boot_marks.cpp) gets the interrupted eip: in the IRQ stub's frame, past this function's frame and the registers the
    // stub saved.
    if (irq == 0)
        diagnostics::BootMarkWatchdog(((PULONG)__builtin_frame_address(0) + 3)[9], KiPcr.Irql);
#if XK_DEBUG_SERIAL
    // Sampler (serial builds): every 5 s, where the processor was interrupted, so a hang names its code.
    if (irq == 0 && KeTickCount % 5000 == 0) {
        XK_SERIAL("sample: eip %08lx irql %u thread %p\n", ((PULONG)__builtin_frame_address(0) + 3)[9], (unsigned)KiPcr.Irql, KiPcr.PrcbData.CurrentThread);
        bool idle = KiPcr.PrcbData.CurrentThread == &IdleThreadObject;
        if (HangDumpThreadReady) {
            KeInsertQueueDpc(&HangCheckDpc, (PVOID)(ULONG)idle, nullptr);
        } else {
            static ULONG idleSamples; // before the first title: idle at three samples in a row is the stall
            idleSamples = idle ? idleSamples + 1 : 0;
            if (idleSamples == 3 || idleSamples == 12)
                DumpThreads();
        }
    }
#endif
    if (irq == 0)
        debugger::PollBreakIn((PULONG)__builtin_frame_address(0) + 3 + 9); // the interrupted eip, cs, eflags
    KIRQL old = KiPcr.Irql;
    KIRQL level = hardware::chipset::GetIrqLevel(irq);
    KiPcr.Irql = level;
    hardware::chipset::SetIrqlMask(level);
    hardware::chipset::SendEoi(irq);
    KiPcr.PrcbData.InterruptCount++;
    if (irq < 16)
        IrqCounts[irq] = IrqCounts[irq] + 1;
#if XK_DEBUG_SERIAL
    // Interrupt-storm detector (serial builds): more than 5000 interrupts of one line within one clock tick (1 ms) freezes the console; log it once and mask
    // the line, so the system and its log keep running.
    if (irq) {
        static ULONG stormTick[16], stormCount[16];
        if (stormTick[irq] != KeTickCount) {
            stormTick[irq] = KeTickCount;
            stormCount[irq] = 0;
        }
        if (++stormCount[irq] == 5000) {
            XK_SERIAL("*** interrupt storm on IRQ %lu (%lu taken in all): masked\n", irq, IrqCounts[irq]);
            HalDisableSystemInterrupt(irq);
            KiPcr.Irql = old;
            hardware::chipset::SetIrqlMask(old);
            return;
        }
    }
#endif

    sti();
    if (irq == 0) {
        ClockInterrupt(old);
        if (KeTickCount % 100 == 0)
            hardware::usb::CheckPadLastResort(); // spec/oxos_internal/48 §5
    } else if (PKINTERRUPT obj = InterruptObjects[irq]) {
        obj->ServiceCount++;
        if (irq == 1 || irq == 9) // the USB host controllers: the pads' reports, before the title's routine takes the done list
            hardware::usb::ReadPadReports(irq);
        CallTitleRoutine((PVOID)obj->ServiceRoutine, obj, obj->ServiceContext);
    }
    cli();

    KiPcr.Irql = old;
    hardware::chipset::SetIrqlMask(old);
    if (PendingSoftwareInterrupts)
        DeliverSoftwareInterrupts();
}

// --- Interrupt objects (spec/stock/06 §3). The IDT keeps fixed per-IRQ stubs that look up the
// connected object, so DispatchCode is only filled with a recognisable marker.

// --- The control endpoints of a title with an early USB library (spec/stock/32 §1.3, §12.2, §12.4)

// Two empty endpoint descriptors for the head of the USB controller's control list, 32 bytes each. On a console from 1.1 on the control list starts
// with two of them: a title's libraries from 4831 on put their own there, and for the libraries up to 4627, which put none, the stock kernels from 5530
// on supply them here. What the controller needs them for is not established (spec/stock/32 §11).
alignas(32) static ULONG UsbControlEndpoints[2][8];

// The record is the title's USB driver's controller record: its first word is the controller's register base, its word at 0x40C the head of its
// control list. Only for such a record, and only while the registers are the controller's own: an extension that stands in for the controller takes
// their page away, and the title's driver then runs as it does on a 1.0 console.
static void GiveUsbControlEndpoints(PULONG record) {
    constexpr ULONG USB0_REGISTERS = 0xFED00000, CONTROL_HEAD_REGISTER = 0x20, RECORD_CONTROL_HEAD = 0x40C / 4;
    if (!MmIsAddressValid(record) || !MmIsAddressValid(&record[RECORD_CONTROL_HEAD]) || record[0] != USB0_REGISTERS ||
        !MmIsAddressValid((PVOID)(USB0_REGISTERS + CONTROL_HEAD_REGISTER)))
        return;
    ULONG *first = UsbControlEndpoints[0], *second = UsbControlEndpoints[1];
    ULONG firstPhysical = MmGetPhysicalAddress(first), secondPhysical = MmGetPhysicalAddress(second);
    // Device address 0, endpoint 0, direction from the transfer, full speed, not skipped, 8-byte packets; no transfers (head and tail stay 0).
    first[0] = (first[0] & 0xF808FFFF) | 0x00080000;
    second[0] = (second[0] & 0xF808FFFF) | 0x00080000;
    first[3] = secondPhysical; // the next endpoint; the second's stays 0: the list's end
    first[5] = firstPhysical;  // the library's own two words in each: its physical address, and the next one's address as a pointer
    first[6] = (ULONG)second;
    second[5] = secondPhysical;
    record[RECORD_CONTROL_HEAD] = (ULONG)first;
    *(volatile ULONG *)(USB0_REGISTERS + CONTROL_HEAD_REGISTER) = firstPhysical;
    XK_SERIAL_NO_MARK("usb: a title's early USB driver gets the kernel's two empty control endpoints\n");
}

XBAPI void NTAPI KeInitializeInterrupt(PKINTERRUPT Interrupt, PKSERVICE_ROUTINE ServiceRoutine, PVOID ServiceContext, ULONG Vector, KIRQL Irql,
                                       KINTERRUPT_MODE InterruptMode, BOOLEAN ShareVector) {
    // The first USB controller's interrupt, shared, on a console from 1.1 on (no flag 1; flag 8 as the stock kernel tests it): the driver of a title's
    // libraries up to 4627.
    if (Vector == HAL_IRQ_BASE_VECTOR + 1 && ShareVector == 1 && !(XboxHardwareInfo.Flags & 0x09) && ServiceContext)
        GiveUsbControlEndpoints((PULONG)ServiceContext);
    Interrupt->ServiceRoutine = ServiceRoutine;
    Interrupt->ServiceContext = ServiceContext;
    Interrupt->BusInterruptLevel = Vector - HAL_IRQ_BASE_VECTOR;
    Interrupt->Irql = Irql;
    Interrupt->ShareVector = ShareVector;
    Interrupt->Mode = (UCHAR)InterruptMode;
    Interrupt->Connected = FALSE;
    for (ULONG &w : Interrupt->DispatchCode)
        w = 0xCCCCCCCC; // int3: never executed
}

XBAPI BOOLEAN NTAPI KeConnectInterrupt(PKINTERRUPT Interrupt) {
    ULONG level = Interrupt->BusInterruptLevel;
    BOOLEAN connected = FALSE;
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    if (!Interrupt->Connected && level > 0 && level < 16 && !InterruptObjects[level]) {
        InterruptObjects[level] = Interrupt;
        Interrupt->Connected = TRUE;
        hardware::chipset::SetIrqLevel(level, (KIRQL)Interrupt->Irql);
        HalEnableSystemInterrupt(level, (KINTERRUPT_MODE)Interrupt->Mode);
        connected = TRUE;
    }
    KfLowerIrql(old);
    return connected;
}

XBAPI BOOLEAN NTAPI KeDisconnectInterrupt(PKINTERRUPT Interrupt) {
    BOOLEAN wasConnected = Interrupt->Connected;
    KIRQL old = KfRaiseIrql(DISPATCH_LEVEL);
    if (wasConnected) {
        ULONG level = Interrupt->BusInterruptLevel;
        HalDisableSystemInterrupt(level);
        InterruptObjects[level] = nullptr;
        hardware::chipset::ResetIrqLevel(level);
        Interrupt->Connected = FALSE;
    }
    KfLowerIrql(old);
    return wasConnected;
}

} // namespace xk::core
