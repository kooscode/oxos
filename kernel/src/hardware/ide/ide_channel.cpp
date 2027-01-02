// IDE channel: interrupt, completion DPC, timeout timer, packet serialisation, bus-master DMA (spec/stock/04 §1, §5).
#include <storage/storage.h>
#include <diagnostics/diagnostics.h>
#include <arch/arch.h>
#include <hardware/chipset/chipset.h>
#include <memory/memory.h>

IDE_CHANNEL_OBJECT IdexChannelObject; // exported (ordinal 357), outside the namespace

namespace xk::hardware::ide {

static volatile UCHAR LastAtaStatus, LastBusMasterStatus; // at the last interrupt (diagnostics)

// Poll the alternate status until (status & mask) == value, for at most timeoutUs microseconds.
bool WaitForIdeStatus(UCHAR mask, UCHAR value, ULONG timeoutUs) {
    for (ULONG i = 0; i < timeoutUs; i += 10) {
        if ((inb(IDE_ALT_STATUS) & mask) == value)
            return true;
        KeStallExecutionProcessor(10);
    }
    return (inb(IDE_ALT_STATUS) & mask) == value;
}

// --- Bus-master DMA

// Physical region descriptor table: 33 entries cover 128 KB starting at any page offset. The bus master wants it in one 64 KB region: the link checks that
// (tools/check_kernel_layout.py), so it needs no 512-byte alignment, whose padding in the resident data moved with every change before it. It is kept across
// quick reboots, as the reference keeps its table in a section of its own (spec/stock/29 §2): the bus master finishes a transfer that is in flight, reading
// its next entries from here meanwhile; zeroed with the rest of the BSS, the table sent the rest of a read to physical address 0, over the page directory
// (2026-11-25).
struct IDE_PRD {
    ULONG Physical;
    ULONG Count; // bytes in bits 0-15 (0 = 64 KB), bit 31 = end of table
};
// The last thing in the persisted data (.persist$z sorts after everything in .persist): the kernel's growth moved the 64 KB boundary 0x80040000 into
// the persisted data, and a table at its end stays on the far side of that boundary as the kernel grows further.
// The alignment is only padding that takes it past the boundary: the linker aligns the section itself to 32 bytes, so the address is not a multiple of 512
// and the layout check still has to catch a crossing.
alignas(512) __attribute__((section(".persist$z"))) static IDE_PRD PrdTable[33];

volatile ULONG BadDmaPages; // diagnostics: transfers refused because a page was not valid RAM

// The pages of the chunk being transferred stay where they are until it is over: an unlocked page can be moved by a contiguous allocation
// (memory::RelocatePage), and the bus master would then write into its old frame, which by then belongs to someone else (a hardware transfer takes
// milliseconds; xemu finishes it at once).
static PVOID LockedDmaBuffer;
static ULONG LockedDmaLength;

// The pages of the last transfer back to the memory manager.
void UnlockDmaBuffer() {
    if (LockedDmaBuffer) {
        MmLockUnlockBufferPages(LockedDmaBuffer, LockedDmaLength, TRUE);
        LockedDmaBuffer = nullptr;
    }
}

// Describe Buffer to the bus master; merges physically contiguous pages, never crosses a 64 KB boundary.
static bool ProgramDmaPages(PVOID Buffer, ULONG Length) {
    ULONG va = (ULONG)Buffer, n = 0;
    while (Length) {
        // Real hardware hangs the bus on a transfer to an address that is not RAM (xemu ignores it): check each page is mapped and inside the RAM (64 or 128
        // MB) before the engine sees it.
        if (!MmIsAddressValid((PVOID)va)) {
            BadDmaPages = BadDmaPages + 1;
            XK_SERIAL("*** ide: DMA buffer %p (%lu bytes left) is not mapped; transfer refused\n", (PVOID)va, Length);
            return false;
        }
        ULONG phys = MmGetPhysicalAddress((PVOID)va);
        if ((phys >> PAGE_SHIFT) > memory::HighestPhysicalPage || (phys & 1)) {
            BadDmaPages = BadDmaPages + 1;
            XK_SERIAL("*** ide: DMA buffer %p -> physical %08lx is not RAM; transfer refused\n", (PVOID)va, phys);
            return false;
        }
        ULONG piece = 0x1000 - (va & 0xFFF);
        if (piece > Length)
            piece = Length;
        if (n && PrdTable[n - 1].Physical + (PrdTable[n - 1].Count & 0x1FFFF) == phys && ((phys ^ PrdTable[n - 1].Physical) & 0xFFFF0000) == 0 &&
            (PrdTable[n - 1].Count & 0x1FFFF) + piece <= 0x10000) {
            PrdTable[n - 1].Count += piece;
        } else {
            if (n == 33)
                return false;
            PrdTable[n].Physical = phys;
            PrdTable[n].Count = piece;
            n++;
        }
        va += piece;
        Length -= piece;
    }
    for (ULONG i = 0; i < n; i++)
        PrdTable[i].Count &= 0xFFFF; // 0x10000 encodes as 0
    PrdTable[n - 1].Count |= 0x80000000;
    outb(IDE_BM_COMMAND, 0);
    outb(IDE_BM_STATUS, inb(IDE_BM_STATUS) | 6); // clear interrupt and error
    outl(IDE_BM_PRDT, IdexChannelObject.PhysicalRegionDescriptorTablePhysical);
    return true;
}

// Lock Buffer's pages and describe them to the bus master; false (nothing left locked) when a page is not RAM.
bool ProgramIdeDma(PVOID Buffer, ULONG Length) {
    UnlockDmaBuffer();
    MmLockUnlockBufferPages(Buffer, Length, FALSE);
    LockedDmaBuffer = Buffer;
    LockedDmaLength = Length;
    if (ProgramDmaPages(Buffer, Length))
        return true;
    UnlockDmaBuffer();
    return false;
}

static BOOLEAN NTAPI IdeInterruptService(PKINTERRUPT, PVOID) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    XK_MARK("mark: IDE interrupt");
    if (!ch->ExpectingBusMasterInterrupt) {
        inb(IDE_STATUS); // acknowledge anything unexpected (PIO commands are polled)
        return FALSE;
    }
    UCHAR bm = inb(IDE_BM_STATUS);
    if (!(bm & 4))
        return FALSE;
    outb(IDE_BM_COMMAND, 0);
    outb(IDE_BM_STATUS, bm | 6);
    LastBusMasterStatus = bm;
    LastAtaStatus = inb(IDE_STATUS);
    ch->ExpectingBusMasterInterrupt = FALSE;
    KeInsertQueueDpc(&ch->FinishDpc, nullptr, nullptr);
    return TRUE;
}

static void NTAPI IdeFinishDpc(PKDPC, PVOID, PVOID, PVOID) {
    XK_MARK("mark: IDE finish DPC");
    UnlockDmaBuffer(); // the chunk is done (or abandoned)
    if (IdexChannelObject.FinishIoRoutine)
        IdexChannelObject.FinishIoRoutine();
}

// --- Resets (spec/stock/29 §4). The request stays current while the channel timer polls the devices every 100 ms, 250 polls at most; once they are back,
// the request's StartIo runs again while retries are left; otherwise, or when the polls run out, the request ends with STATUS_DISK_RESET_FAILED. Nothing
// waits inline: a failing drive takes up to 25 s with the console's picture and sound going on, where the reset used to spin for that long.

#if XK_BOOT_SELFTEST
volatile ULONG KiTestIdeResets; // resets after which the request ran again, for the self-tests
#endif

// After SRST: the slave not busy (when there is a DVD drive: without one nothing answers for it) and the master not busy and ready.
static BOOLEAN NTAPI PollChannelReset() {
    outb(IDE_DRIVE, 0xB0);
    UCHAR slave = inb(IDE_STATUS);
    outb(IDE_DRIVE, 0xA0);
    UCHAR master = inb(IDE_STATUS);
    return (DvdAbsentReason || !(slave & IDE_STATUS_BSY)) && (master & (IDE_STATUS_BSY | IDE_STATUS_DRDY)) == IDE_STATUS_DRDY;
}

// After ATAPI DEVICE RESET: the DVD drive not busy.
static BOOLEAN NTAPI PollDvdReset() {
    outb(IDE_DRIVE, 0xB0);
    return !(inb(IDE_STATUS) & IDE_STATUS_BSY);
}

static void SetChannelTimer(LONG Milliseconds) {
    LARGE_INTEGER due;
    due.QuadPart = -10000LL * Milliseconds;
    KeSetTimerEx(&IdexChannelObject.Timer, due, Milliseconds, &IdexChannelObject.TimerDpc);
}

void StartIdeReset(bool Dvd) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    KIRQL old = KfRaiseIrql(ch->InterruptIrql);
    ch->ExpectingBusMasterInterrupt = FALSE;
    outb(IDE_BM_COMMAND, 0);
    if (Dvd) {
        outb(IDE_DRIVE, 0xB0);
        outb(IDE_COMMAND, 0x08); // DEVICE RESET
    } else { // SRST through the device control register
        outb(IDE_CONTROL, 0);
        KeStallExecutionProcessor(50);
        outb(IDE_CONTROL, 4);
        KeStallExecutionProcessor(100);
        outb(IDE_CONTROL, 0);
        KeStallExecutionProcessor(50);
    }
    ch->PollResetCompleteRoutine = Dvd ? PollDvdReset : PollChannelReset;
    ch->Timeout = 250;
    KfLowerIrql(old);
    UnlockDmaBuffer(); // a transfer the reset abandoned
    SetChannelTimer(100);
}

static void EndIdeReset(bool Back) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    ch->PollResetCompleteRoutine = nullptr;
    SetChannelTimer(1000);
    PIRP irp = ch->CurrentIrp;
    if (!irp)
        return;
    if (Back && ch->IoRetries++ < ch->MaximumIoRetries) {
#if XK_BOOT_SELFTEST
        KiTestIdeResets = KiTestIdeResets + 1;
#endif
        PDEVICE_OBJECT dev = IoGetCurrentIrpStackLocation(irp)->DeviceObject;
        ch->StartPacketBusy = TRUE;
        dev->DriverObject->DriverStartIo(dev, irp);
        ch->StartPacketBusy = FALSE;
        if (ch->StartPacketRequested)
            StartNextIdePacket();
        return;
    }
    irp->IoStatus.Status = STATUS_DISK_RESET_FAILED;
    irp->IoStatus.Information = 0;
    IofCompleteRequest(irp, 1);
    StartNextIdePacket();
}

// Once a second: a command that has not interrupted within Timeout seconds is abandoned. Every 100 ms while a reset is polled.
static void NTAPI IdeTimerDpc(PKDPC, PVOID, PVOID, PVOID) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    KIRQL old = KfRaiseIrql(ch->InterruptIrql);
    if (ch->PollResetCompleteRoutine) {
        bool back = ch->PollResetCompleteRoutine();
        KfLowerIrql(old);
        if (back || --ch->Timeout == 0)
            EndIdeReset(back);
        return;
    }
    bool expired = ch->ExpectingBusMasterInterrupt && --ch->Timeout == 0;
    if (expired) {
        ch->ExpectingBusMasterInterrupt = FALSE;
        outb(IDE_BM_COMMAND, 0);
        LastBusMasterStatus = 2; // reported as an error
        LastAtaStatus = IDE_STATUS_ERR;
    }
    KfLowerIrql(old);
    if (expired && ch->TimeoutExpiredRoutine)
        ch->TimeoutExpiredRoutine();
}

UCHAR IdeCompletionStatus(PUCHAR BusMasterStatus) {
    *BusMasterStatus = LastBusMasterStatus;
    return LastAtaStatus;
}

static void IdeStartIo(PIRP Irp) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    PDEVICE_OBJECT dev = IoGetCurrentIrpStackLocation(Irp)->DeviceObject;
    ch->CurrentIrp = Irp;
    ch->IoRetries = 0;
    ch->MaximumIoRetries = 4;
    ch->StartPacketBusy = TRUE;
    dev->DriverObject->DriverStartIo(dev, Irp);
    ch->StartPacketBusy = FALSE;
}

// Called at DISPATCH_LEVEL after an IRP finished.
void NTAPI StartNextIdePacket() {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    if (ch->StartPacketBusy) {
        ch->StartPacketRequested = TRUE;
        return;
    }
    do {
        ch->StartPacketRequested = FALSE;
        PKDEVICE_QUEUE_ENTRY e = KeRemoveDeviceQueue(&ch->DeviceQueue);
        if (!e) {
            ch->CurrentIrp = nullptr;
            return;
        }
        IdeStartIo(CONTAINING_RECORD(e, IRP, Tail.Overlay.DeviceQueueEntry));
    } while (ch->StartPacketRequested);
}

// Both drives share one channel: requests from either device are serialised here.
void NTAPI StartIdePacket(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    XK_MARK("mark: IDE start packet");
    KIRQL old = KeRaiseIrqlToDpcLevel();
    if (!KeInsertDeviceQueue(&ch->DeviceQueue, &Irp->Tail.Overlay.DeviceQueueEntry)) {
        IdeStartIo(Irp);
        if (ch->StartPacketRequested)
            StartNextIdePacket();
    }
    KfLowerIrql(old);
}

void InitIdeChannel() {
    PIDE_CHANNEL_OBJECT ch = &IdexChannelObject;
    ch->StartPacketRoutine = StartIdePacket;
    ch->StartNextPacketRoutine = StartNextIdePacket;
    KeInitializeDeviceQueue(&ch->DeviceQueue);
    KeInitializeDpc(&ch->TimerDpc, IdeTimerDpc, nullptr);
    KeInitializeTimerEx(&ch->Timer, SynchronizationTimer);
    LARGE_INTEGER due;
    due.QuadPart = -1000 * 10000LL;
    KeSetTimerEx(&ch->Timer, due, 1000, &ch->TimerDpc);
    KeInitializeDpc(&ch->FinishDpc, IdeFinishDpc, nullptr);
    outb(IDE_CONTROL, 0); // interrupts on
    ULONG vector = HalGetInterruptVector(14, &ch->InterruptIrql);
    KeInitializeInterrupt(&ch->InterruptObject, IdeInterruptService, nullptr, vector, ch->InterruptIrql, Latched, FALSE);
    if (!KeConnectInterrupt(&ch->InterruptObject))
        KeBugCheckEx(0x2066B, (ULONG_PTR)(NTSTATUS)0xC0000001, 0, 0, 0);
    ch->PhysicalRegionDescriptorTablePhysical = MmGetPhysicalAddress(PrdTable);
    InitDisk();
    InitDvdDrive();
    storage::InitVirtualDiscs();
}

} // namespace xk::hardware::ide
