// The hard disk's UDMA mode (disk_udma.h, spec/oxos_internal/57): IDENTIFY, SET FEATURES, the controller's timing byte and the check read's own DMA, on
// the IDE ports while the channel is held. The controller's timing bytes are those Linux's drivers/ata/pata_amd.c (GPL-2.0-only) gives the nForce IDE
// controllers (spec 57 §2). Built into the kernel (OXOS_KERNEL: the kernel's own declarations) and into apps (the SDK's oxos_kernel.h).
// The kernel's headers come first in the kernel: its types.h defines NULL, which the standard stddef.h (through c_library.h) then leaves alone.
#if defined(OXOS_KERNEL)
#include <arch/arch.h>
#include <core/core.h>
#include <crypto/crypto.h>
#include <hardware/chipset/chipset.h>
#include <hardware/ide/ide.h>
#include <memory/memory.h>
#else
#include <oxos_kernel.h>
#endif
#include <disk_udma/disk_udma.h>

namespace oxos::disk_udma {

namespace {

#if !defined(OXOS_KERNEL)
// The kernel's IDE channel (export 357), as far as the switch reads it: the stock layout, which OXOS keeps (kernel/src/hardware/ide/ide.h).
struct IDE_CHANNEL_STATE {
    UCHAR Unused[0x18];
    KIRQL InterruptIrql;                 // 0x18: the IRQL of the channel's interrupt
    BOOLEAN ExpectingBusMasterInterrupt; // 0x19: a DMA transfer is under way
    UCHAR Unused2[6];
    PVOID CurrentIrp;                    // 0x20: the request being carried out
    UCHAR Unused3[0xC];
    ULONG PhysicalRegionDescriptorTablePhysical; // 0x30: the driver's own bus master table
};
static_assert(sizeof(IDE_CHANNEL_STATE) == 0x34, "the kernel's layout");
extern "C" __declspec(dllimport) IDE_CHANNEL_STATE IdexChannelObject;

inline void outb(USHORT Port, UCHAR Value) {
    __asm__ volatile("outb %0, %1" ::"a"(Value), "Nd"(Port));
}

inline void outl(USHORT Port, ULONG Value) {
    __asm__ volatile("outl %0, %1" ::"a"(Value), "Nd"(Port));
}

inline UCHAR inb(USHORT Port) {
    UCHAR value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(Port));
    return value;
}

inline USHORT inw(USHORT Port) {
    USHORT value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(Port));
    return value;
}
#endif

// The primary channel's ports (the disk is its master) and its bus master's (BAR4 0xFF60, spec/stock/23 §3.1).
constexpr USHORT ATA_DATA = 0x1F0, ATA_FEATURES = 0x1F1, ATA_COUNT = 0x1F2, ATA_LBA0 = 0x1F3, ATA_LBA1 = 0x1F4, ATA_LBA2 = 0x1F5, ATA_DRIVE = 0x1F6,
                 ATA_COMMAND = 0x1F7, ATA_ALT_STATUS = 0x3F6, ATA_CONTROL = 0x3F6, BM_COMMAND = 0xFF60, BM_STATUS = 0xFF62, BM_PRDT = 0xFF64;
constexpr UCHAR STATUS_ERR = 0x01, STATUS_DRQ = 0x08, STATUS_DF = 0x20, STATUS_DRDY = 0x40, STATUS_BSY = 0x80;
constexpr UCHAR ATA_IDENTIFY_DEVICE = 0xEC, ATA_SET_FEATURES = 0xEF, ATA_READ_DMA = 0xC8;
constexpr UCHAR FEATURE_TRANSFER_MODE = 0x03, FEATURE_KEEP_SETTINGS_OVER_RESET = 0x66, TRANSFER_MODE_UDMA = 0x40;
constexpr UCHAR BM_START = 0x01, BM_TO_MEMORY = 0x08, BM_ERROR = 0x02, BM_INTERRUPT = 0x04; // bus master command and status bits
constexpr ULONG PCI_DEVICE_IDE = 9;      // bus 0, device 9: the IDE function
constexpr ULONG UDMA_TIMING_DISK = 0x63; // the primary master's UDMA timing byte (the DVD drive's is 0x62)
// The UDMA timing byte of each mode from 2 to 6: UDMA on (bits 7-6) and the cycle code (pata_amd.c timing_setup and nv_mode_filter). UDMA 6 keeps the
// controller at its fastest documented timing, UDMA 5's: Linux gives 0xC7 only to the ATA/133 parts, and neither byte ran UDMA 6 on the consoles (spec 57 §9).
constexpr UCHAR UDMA_TIMING[HIGHEST_MODE + 1] = {0, 0, 0xC0, 0xC4, 0xC5, 0xC6, 0xC6};
constexpr ULONG CHECK_CHUNK = 0x10000, CHUNK_TIMEOUT_US = 200000; // 64 KB per command, each given 200 ms

// --- The channel

// Polls the alternate status until (status & Mask) == Value, for at most TimeoutUs microseconds.
bool WaitForStatus(UCHAR Mask, UCHAR Value, ULONG TimeoutUs) {
    for (ULONG waited = 0; waited < TimeoutUs; waited += 10) {
        if ((inb(ATA_ALT_STATUS) & Mask) == Value)
            return true;
        KeStallExecutionProcessor(10);
    }
    return (inb(ATA_ALT_STATUS) & Mask) == Value;
}

// Software reset of both devices (SRST), then a wait for the disk, as the kernel's own reset (kernel/src/hardware/ide/ide_channel.cpp).
void ResetChannel() {
    outb(ATA_CONTROL, 0);
    KeStallExecutionProcessor(50);
    outb(ATA_CONTROL, 4);
    KeStallExecutionProcessor(100);
    outb(ATA_CONTROL, 0);
    KeStallExecutionProcessor(50);
    WaitForStatus(STATUS_BSY, 0, 25000000);
}

// Raises to the IDE channel's interrupt IRQL with no transfer in flight: none can start until the caller lowers it again. False (IRQL unchanged) when the
// channel stayed busy for a second.
bool HoldIdeChannel(KIRQL *Old) {
    for (ULONG tries = 0; tries < 100; tries++) {
        *Old = KfRaiseIrql(IdexChannelObject.InterruptIrql);
        if (!IdexChannelObject.CurrentIrp && !IdexChannelObject.ExpectingBusMasterInterrupt)
            return true;
        KfLowerIrql(*Old);
        LARGE_INTEGER wait;
        wait.QuadPart = -100000; // 10 ms
        KeDelayExecutionThread(KernelMode, FALSE, &wait);
    }
    return false;
}

// --- The disk's commands, with the channel held

// IDENTIFY DEVICE into Words; false when the disk does not answer.
bool IdentifyDisk(USHORT (&Words)[256]) {
    outb(ATA_DRIVE, 0xE0);
    if (!WaitForStatus(STATUS_BSY, 0, 1000000))
        return false;
    outb(ATA_COMMAND, ATA_IDENTIFY_DEVICE);
    KeStallExecutionProcessor(1);
    if (!WaitForStatus(STATUS_BSY | STATUS_DRQ, STATUS_DRQ, 5000000))
        return false;
    for (auto &word : Words)
        word = inw(ATA_DATA);
    inb(ATA_COMMAND); // the status register: the command's interrupt acknowledged
    return true;
}

// SET FEATURES Feature with Count; false when the disk reports an error.
bool SetDiskFeature(UCHAR Feature, UCHAR Count) {
    outb(ATA_DRIVE, 0xE0);
    if (!WaitForStatus(STATUS_BSY, 0, 1000000))
        return false;
    outb(ATA_FEATURES, Feature);
    outb(ATA_COUNT, Count);
    outb(ATA_COMMAND, ATA_SET_FEATURES);
    KeStallExecutionProcessor(1);
    bool done = WaitForStatus(STATUS_BSY, 0, 5000000) && !(inb(ATA_ALT_STATUS) & STATUS_ERR);
    inb(ATA_COMMAND); // the status register: the command's interrupt acknowledged
    return done;
}

// UDMA Mode in the controller (its timing byte first, as Linux's libata) and in the disk; true when the disk took it and IDENTIFY word 88 shows it selected.
bool SelectUdmaMode(ULONG Mode) {
    UCHAR timing = UDMA_TIMING[Mode];
    HalReadWritePCISpace(0, PCI_DEVICE_IDE, UDMA_TIMING_DISK, &timing, 1, TRUE);
    USHORT words[256];
    return SetDiskFeature(FEATURE_TRANSFER_MODE, (UCHAR)(TRANSFER_MODE_UDMA | Mode)) && IdentifyDisk(words) && (words[88] & (0x100u << Mode));
}

// An IDENTIFY string (bytes swapped in each word) into Out, the padding spaces at both ends removed: disks often right-justify the serial number
// ("     WD-WMC1T0123456"), and the Boot Manager keeps it in an ini file, which takes no value with spaces at its ends.
void CopyIdentifyString(const USHORT *Words, ULONG WordCount, char *Out) {
    ULONG length = 0;
    for (ULONG i = 0; i < WordCount * 2; i++) {
        char c = (char)(i % 2 ? Words[i / 2] & 0xFF : Words[i / 2] >> 8);
        if (length || (c != ' ' && c != 0))
            Out[length++] = c;
    }
    while (length && (Out[length - 1] == ' ' || Out[length - 1] == 0))
        length--;
    Out[length] = 0;
}

// --- The check read

// Reads CHECK_CHUNK bytes at Lba by DMA into Memory's buffer, with the channel held; false when the disk or the bus master reports an error, or the transfer
// has not finished within CHUNK_TIMEOUT_US (the channel is then reset).
bool ReadCheckChunk(const CHECK_MEMORY &Memory, ULONG Lba) {
    if (!WaitForStatus(STATUS_BSY | STATUS_DRDY, STATUS_DRDY, 100000))
        return false;
    outb(BM_COMMAND, 0);
    outb(BM_STATUS, inb(BM_STATUS) | BM_ERROR | BM_INTERRUPT);
    outl(BM_PRDT, Memory.PrdPhysical);
    outb(ATA_DRIVE, 0xE0 | ((Lba >> 24) & 0x0F));
    outb(ATA_LBA0, (UCHAR)Lba);
    outb(ATA_LBA1, (UCHAR)(Lba >> 8));
    outb(ATA_LBA2, (UCHAR)(Lba >> 16));
    outb(ATA_COUNT, (UCHAR)(CHECK_CHUNK >> 9));
    outb(ATA_COMMAND, ATA_READ_DMA);
    outb(BM_COMMAND, BM_START | BM_TO_MEMORY);
    UCHAR bm = inb(BM_STATUS);
    for (ULONG waited = 0; !(bm & BM_INTERRUPT) && waited < CHUNK_TIMEOUT_US; waited += 10) {
        KeStallExecutionProcessor(10);
        bm = inb(BM_STATUS);
    }
    outb(BM_COMMAND, 0);
    outb(BM_STATUS, bm | BM_ERROR | BM_INTERRUPT);
    outl(BM_PRDT, IdexChannelObject.PhysicalRegionDescriptorTablePhysical);
    if (!(bm & BM_INTERRUPT)) {
        ResetChannel();
        return false;
    }
    bool idle = WaitForStatus(STATUS_BSY, 0, 100000);
    UCHAR ata = inb(ATA_COMMAND); // the status register: the command's interrupt acknowledged
    return idle && !(bm & BM_ERROR) && !(ata & (STATUS_ERR | STATUS_DF));
}

} // namespace

bool ReadDiskIdentity(DISK_IDENTITY *Identity) {
    KIRQL old;
    if (!HoldIdeChannel(&old))
        return false;
    USHORT words[256];
    bool answered = IdentifyDisk(words);
    KfLowerIrql(old);
    if (!answered)
        return false;
    CopyIdentifyString(&words[27], 20, Identity->Model);
    CopyIdentifyString(&words[10], 10, Identity->Serial);
    bool valid = words[53] & 4; // word 53 bit 2: word 88 is valid
    Identity->OfferedModes = valid ? words[88] & 0x7F : 0;
    Identity->SelectedMode = 0xFF;
    for (uint32_t mode = 0; valid && mode < 7; mode++) {
        if (words[88] & (0x100u << mode))
            Identity->SelectedMode = mode;
    }
    return true;
}

uint8_t ReadControllerTiming() {
    UCHAR timing = 0;
    HalReadWritePCISpace(0, PCI_DEVICE_IDE, UDMA_TIMING_DISK, &timing, 1, FALSE);
    return timing;
}

SWITCH_RESULT SwitchUdmaMode(uint32_t Mode, bool EvenUnlisted) {
    if (Mode < STOCK_MODE || Mode > HIGHEST_MODE)
        return SWITCH_RESULT::NOT_OFFERED;
    KIRQL old;
    if (!HoldIdeChannel(&old))
        return SWITCH_RESULT::BUSY;
    USHORT words[256];
    if (!IdentifyDisk(words) || (!EvenUnlisted && (!(words[53] & 4) || !(words[88] & (1u << Mode))))) {
        KfLowerIrql(old);
        return SWITCH_RESULT::NOT_OFFERED;
    }
    bool selected = SelectUdmaMode(Mode);
    if (selected && Mode > STOCK_MODE)
        SetDiskFeature(FEATURE_KEEP_SETTINGS_OVER_RESET, 0); // refused: a software reset may put the disk back to its own mode
    if (!selected)
        SelectUdmaMode(STOCK_MODE);
    KfLowerIrql(old);
    return selected ? SWITCH_RESULT::SWITCHED : SWITCH_RESULT::NOT_TAKEN;
}

bool AllocateCheckMemory(CHECK_MEMORY *Memory) {
    // One 64 KB run on a 64 KB boundary, so the bus master's single entry never crosses one, and a page for the entry.
    auto buffer = (uint8_t *)MmAllocateContiguousMemoryEx(CHECK_CHUNK + 0x1000, 0, 0xFFFFFFFF, CHECK_CHUNK, PAGE_READWRITE);
    if (!buffer)
        return false;
    Memory->Buffer = buffer;
    Memory->Prd = (uint32_t *)(buffer + CHECK_CHUNK);
    Memory->PrdPhysical = MmGetPhysicalAddress(buffer + CHECK_CHUNK);
    Memory->Prd[0] = MmGetPhysicalAddress(buffer);
    Memory->Prd[1] = 0x80000000; // the last entry; byte count 0: 64 KB
    return true;
}

void FreeCheckMemory(CHECK_MEMORY *Memory) {
    if (Memory->Buffer)
        MmFreeContiguousMemory(Memory->Buffer);
    Memory->Buffer = nullptr;
}

bool ReadCheckBytes(const CHECK_MEMORY &Memory, CHECK_READ *Result) {
    UCHAR sha[116];
    XcSHAInit(sha);
    uint64_t ticks = 0;
    for (ULONG lba = 0; lba < CHECK_BYTES >> 9; lba += CHECK_CHUNK >> 9) {
        KIRQL old;
        if (!HoldIdeChannel(&old)) {
            Result->FailedSector = lba;
            return false;
        }
        LARGE_INTEGER start = KeQueryPerformanceCounter();
        bool read = ReadCheckChunk(Memory, lba);
        ticks += (uint64_t)(KeQueryPerformanceCounter().QuadPart - start.QuadPart);
        KfLowerIrql(old);
        if (!read) {
            Result->FailedSector = lba;
            return false;
        }
        XcSHAUpdate(sha, Memory.Buffer, CHECK_CHUNK);
    }
    Result->Microseconds = (uint32_t)(ticks * 1000000 / (uint64_t)KeQueryPerformanceFrequency().QuadPart);
    Result->FailedSector = 0;
    XcSHAFinal(sha, Result->Digest);
    return true;
}

uint32_t RateTenths(uint64_t Bytes, uint32_t Microseconds) {
    return (uint32_t)(Bytes * 10 / (Microseconds ? Microseconds : 1));
}

} // namespace oxos::disk_udma
