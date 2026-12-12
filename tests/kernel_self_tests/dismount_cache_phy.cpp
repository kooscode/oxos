// Boot self-tests for dismount, Fsc and PHY (milestone 5d-1).
#include <kernel_self_tests.h>
#include <arch/arch.h>
#include <io/io.h>
#include <runtime/runtime.h>
#include <filesystems/filesystems.h>
#include <hardware/chipset/chipset.h>
#include <hardware/ide/ide.h>
#include <hardware/video/video.h>
#include <hardware/ethernet/ethernet.h>
#include <core/core.h>

using namespace xk; // the kernel's subsystems as storage::, hardware::, ...

volatile ULONG KiTestAvModesTried, KiTestAvModesOk; // TV encoder modes set / programmed and read back correctly
volatile ULONG KiTestAvOptionsOk; // encoder options (spec/stock/17 §5a): bit per check, 0x1F = all passed
volatile ULONG KiTestAvPackOk; // an AV pack pulled and put back: bit per check, 0xF = all passed

static ULONG KiAvRead(UCHAR Register, BOOLEAN Word) {
    ULONG v = 0;
    HalReadSMBusValue(hardware::video::EncoderAddress, Register, Word, &v);
    return v;
}

// Xcalibur options (spec/stock/20 §4): the values the driver wrote (xemu cannot read the 32-bit registers back).
static ULONG KiTestAvXcalibur(ULONG fb) {
    ULONG ok = 0, dummy = 0;
    AvSetDisplayMode((PVOID)0xFD000000, 0, 0x04010101, 0x12, 640 * 4, fb);
    AvSendTVEncoderOption(nullptr, 0x13, 1, &dummy); // widescreen: CGMS-A word 0x60001
    if (hardware::video::XcShadow[0x07] == ((0x60001u | 0x01800000) << 1))
        ok |= 1;
    AvSendTVEncoderOption(nullptr, 0x13, 0, &dummy);
    AvSendTVEncoderOption(nullptr, 0x0B, 0, &dummy); // flicker filter: level 0 and 5 write different entries
    ULONG level0 = hardware::video::XcShadow[0x61];
    AvSendTVEncoderOption(nullptr, 0x0B, 5, &dummy);
    if (hardware::video::XcShadow[0x61] != level0)
        ok |= 2;
    AvSendTVEncoderOption(nullptr, 0x02, 0, &dummy); // captions on, then off
    bool cc = hardware::video::XcShadow[0x09] == 7;
    AvSendTVEncoderOption(nullptr, 0x03, 0, &dummy);
    if (cc && hardware::video::XcShadow[0x09] == 0)
        ok |= 4;
    UCHAR data[4] = {0x41, 0, 0x42, 0}; // caption bytes for field 0
    AvSendTVEncoderOption(nullptr, 0x04, 0, (PULONG)data);
    if (hardware::video::XcShadow[0x0A] == 0x41 && hardware::video::XcShadow[0x0B] == 8)
        ok |= 8;
    ULONG bank = hardware::video::XcShadow[0x20]; // luma filter on: the variant-1 coefficient banks are written
    AvSendTVEncoderOption(nullptr, 0x0E, 1, &dummy);
    if (hardware::video::XcShadow[0x20] != bank)
        ok |= 16;
    AvSendTVEncoderOption(nullptr, 0x0E, 0, &dummy);
    return ok;
}

// Encoder options on NTSC 640x480 composite: WSS/CGMS word, flicker filter, captions on/off and data, luma filter.
static ULONG KiTestAvOptions(ULONG fb) {
    if (hardware::video::EncoderAddress == 0xE0)
        return KiTestAvXcalibur(fb);
    bool focus = hardware::video::EncoderAddress == 0xD4;
    ULONG ok = 0, dummy = 0;
    AvSetDisplayMode((PVOID)0xFD000000, 0, 0x04010101, 0x12, 640 * 4, fb);
    AvSendTVEncoderOption(nullptr, 0x13, 1, &dummy); // widescreen: CGMS-A word 0x60001 (CRC checked against IEC 61880)
    if (focus ? KiAvRead(0x85, FALSE) == 0x01 && KiAvRead(0x84, FALSE) == 0x00 && KiAvRead(0x83, FALSE) == 0x60 && KiAvRead(0x88, FALSE) == 0x01 &&
                    KiAvRead(0x86, FALSE) == 0x60 : KiAvRead(0x60, FALSE) == 0xC1 && KiAvRead(0x62, FALSE) == 0x00 && KiAvRead(0x64, FALSE) == 0x60)
        ok |= 1;
    AvSendTVEncoderOption(nullptr, 0x13, 0, &dummy);
    AvSendTVEncoderOption(nullptr, 0x0B, 2, &dummy); // flicker filter level 2
    bool ff = focus ? KiAvRead(0x26, FALSE) == 0x0D
                    : (KiAvRead(0xC8, FALSE) & 0x7F) == 0x12 && KiAvRead(0x34, FALSE) == 0;
    AvSendTVEncoderOption(nullptr, 0x0B, 5, &dummy);
    ff &= focus ? KiAvRead(0x26, FALSE) == 0x10 : (KiAvRead(0xC8, FALSE) & 0x3F) == 0 && KiAvRead(0x34, FALSE) == 0x80;
    AvSendTVEncoderOption(nullptr, 0x0B, 0, &dummy);
    ff &= focus ? KiAvRead(0x26, FALSE) == 0 : (KiAvRead(0xC8, FALSE) & 0x40) != 0;
    if (ff)
        ok |= 2;
    AvSendTVEncoderOption(nullptr, 0x02, 0, &dummy); // captions on, then off
    bool cc = focus ? (KiAvRead(0xB2, TRUE) & 0xC000) == 0xC000 : (KiAvRead(0xC4, FALSE) & 0x38) == 0x38;
    AvSendTVEncoderOption(nullptr, 0x03, 0, &dummy);
    cc &= focus ? (KiAvRead(0xB2, TRUE) & 0xC000) == 0 : (KiAvRead(0xC4, FALSE) & 0x30) == 0;
    if (cc)
        ok |= 4;
    UCHAR data[4] = {0x41, 0, 0x42, 0}; // caption bytes for field 0
    AvSendTVEncoderOption(nullptr, 0x04, 0, (PULONG)data);
    if (focus ? KiAvRead(0xB0, TRUE) == 0x4241 : KiAvRead(0xBC, FALSE) == 0x42 && KiAvRead(0xBE, FALSE) == 0x41)
        ok |= 8;
    AvSendTVEncoderOption(nullptr, 0x0E, 1, &dummy); // luma filter on
    if (focus ? KiAvRead(0xC2, TRUE) == 0x52 : (KiAvRead(0x96, FALSE) & 0x30) == 0x10)
        ok |= 16;
    return ok;
}

// An AV pack pulled and put back (the SMC's two events, spec/stock/12 §4): the encoder's outputs go off, then on with the DAC bits of the mode word the
// kernel holds (bits 24-27). Also when that word was handed over by the kernel before this one (Kernel From Disk gives it through SetDisplayState) and no
// mode was set since: the DACs of that word, not all four off. And with no mode set a pack put back leaves them off.
// - Conexant: register 0xBA read back: 0x3F off, 0x20 | bits on (0x2F with no mode: all four bits set).
// - Focus: word register 0xA0 read back: 0x020F off, 0x0200 on, and 0x020F again for a mode word whose four bits are all set.
// - Xcalibur (spec/stock/20 §3): register 4 as the driver last wrote it (xemu cannot read its registers back): 0x0F off, the bits on.
static ULONG KiTestAvPack(ULONG fb) {
    UCHAR encoder = hardware::video::EncoderAddress;
    bool focus = encoder == 0xD4, xcalibur = encoder == 0xE0;
    auto readDacs = [&]() -> ULONG {
        return xcalibur ? hardware::video::XcShadow[0x04] : focus ? KiAvRead(0xA0, TRUE) : KiAvRead(0xBA, FALSE);
    };
    // What the register holds with the outputs off, and with them on for a mode word whose DAC bits are 4 or 8.
    ULONG off = xcalibur ? 0x0F : focus ? 0x020F : 0x3F, on4 = xcalibur ? 4 : focus ? 0x0200 : 0x24, on8 = xcalibur ? 8 : focus ? 0x0200 : 0x28;
    ULONG ok = 0, dummy = 0;
    AvSetDisplayMode((PVOID)0xFD000000, 0, 0x04010101, 0x12, 640 * 4, fb);
    hardware::video::SmcSetOutputs(false);
    if (readDacs() == off)
        ok |= 1;
    hardware::video::SmcSetOutputs(true);
    if (readDacs() == on4)
        ok |= 2;
    UCHAR cr25;
    ULONG mode = hardware::video::GetDisplayState(&cr25);
    hardware::video::SetDisplayState(0x0F010101, cr25); // handed over: a word with all four DAC bits set, and no mode set here
    hardware::video::SmcSetOutputs(true);
    bool handedOver = readDacs() == (xcalibur || focus ? off : 0x2F);
    hardware::video::SetDisplayState(0x08010101, cr25); // and one with another DAC
    hardware::video::SmcSetOutputs(true);
    if (handedOver && readDacs() == on8)
        ok |= 4;
    AvSendTVEncoderOption(nullptr, 0x0C, 0, &dummy); // the null mode: no mode is set
    hardware::video::SmcSetOutputs(true);
    if (readDacs() == (xcalibur || focus ? off : 0x2F))
        ok |= 8;
    hardware::video::SetDisplayState(mode, cr25);
    hardware::video::SmcSetOutputs(true);
    return ok;
}

volatile ULONG KiTestMiscTrayCacheOk; // a second read of the tray state made no SMBus transaction
volatile ULONG KiTestMiscDismountOk, KiTestMiscDiscRemountOk, KiTestMiscFscOk, KiTestMiscPhyStatus, KiTestMiscPhyLink, KiTestMiscCmosOk, KiTestMiscSmcOk,
    KiTestMiscScatterOk, KiTestMiscDone;
volatile ULONG KiTestMiscPmTicksPerSecond, KiTestMiscPerfOk;
volatile ULONG KiTestMiscLedOk; // the tray events' LED flash: bit per check, 7 = all passed

static NTSTATUS OpenClose(PCSZ path) {
    OBJECT_STRING s;
    RtlInitAnsiString(&s, path);
    OBJECT_ATTRIBUTES a = {nullptr, &s, OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK iosb;
    HANDLE h;
    NTSTATUS status = NtOpenFile(&h, GENERIC_READ | SYNCHRONIZE, &a, &iosb, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT);
    if (NT_SUCCESS(status))
        NtClose(h);
    return status;
}

static PDEVICE_OBJECT Device(PCSZ path) {
    OBJECT_STRING s;
    RtlInitAnsiString(&s, path);
    PVOID d = nullptr;
    if (NT_SUCCESS(ObReferenceObjectByName(&s, 0, nullptr, nullptr, &d)))
        ObfDereferenceObject(d);
    return (PDEVICE_OBJECT)d;
}

static void NTAPI MiscControllerThread(PVOID) {
    // After the FATX suite too: the scatter/gather test writes in its E:\XkTest, and E:\ must not change while that suite lists it and balances its free
    // clusters.
    while (!KiTestXcDone || !KiTestFATXDone) {
        LARGE_INTEGER t;
        t.QuadPart = -10 * 10000;
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    OBJECT_STRING e, z, cd;
    RtlInitAnsiString(&e, "\\Device\\Harddisk0\\Partition1");
    RtlInitAnsiString(&z, "\\Device\\Harddisk0\\Partition5");
    RtlInitAnsiString(&cd, "\\Device\\CdRom0");
    // Any open mounts the volume; E:'s root exists on every disk.
    bool ok = OpenClose("\\Device\\Harddisk0\\Partition1\\") == 0;
    PDEVICE_OBJECT part = Device("\\Device\\Harddisk0\\Partition1");
    ok &= part && part->MountedOrSelfDevice != nullptr;
    ok &= IoDismountVolumeByName(&e) == 0 && part->MountedOrSelfDevice == nullptr;
    ok &= OpenClose("\\Device\\Harddisk0\\Partition1\\") == 0 && part->MountedOrSelfDevice != nullptr;
    ok &= IoDismountVolumeByName(&z) == (NTSTATUS)0xC000026E; // never mounted
    KiTestMiscDismountOk = ok;

    PDEVICE_OBJECT disc = Device("\\Device\\CdRom0");
    ok = OpenClose("\\Device\\CdRom0\\media\\a.txt") == 0 && IoDismountVolumeByName(&cd) == 0 && disc->MountedOrSelfDevice == nullptr &&
         OpenClose("\\Device\\CdRom0\\media\\a.txt") == 0;
    KiTestMiscDiscRemountOk = ok;

    ULONG before = FscGetCacheSize();
    ok = FscSetCacheSize(0x801) == STATUS_INVALID_PARAMETER && FscSetCacheSize(32) == 0 && FscGetCacheSize() == 32;
    FscSetCacheSize(before);
    KiTestMiscFscOk = ok;

    // CMOS "clock set" signature (spec/stock/05 §1): written, detected, a damaged byte detected, restored.
    hardware::chipset::WriteCmosSignature();
    ok = hardware::chipset::CmosSignatureValid();
    __asm__ volatile("cli; movb $0x90, %%al; outb %%al, $0x72; xorl %%eax, %%eax; outb %%al, $0x71; sti" ::: "eax");
    ok &= !hardware::chipset::CmosSignatureValid();
    hardware::chipset::WriteCmosSignature();
    ok &= hardware::chipset::CmosSignatureValid();
    KiTestMiscCmosOk = ok;

    // SMC tray events (spec/stock/12 §4): "tray opening" caches state 0, "tray state changed" drops the cache (the SMC is read again: 0x60 with the test disc);
    // each one counts a change.
    ULONG tray, count0, count1, count2;
    HalReadSMCTrayState(&tray, &count0);
    hardware::chipset::HandleSmcEvents(0x40);
    ok = NT_SUCCESS(HalReadSMCTrayState(&tray, &count1)) && tray == 0 && count1 == count0 + 1;
    hardware::chipset::HandleSmcEvents(0x02);
    ok &= NT_SUCCESS(HalReadSMCTrayState(&tray, &count2)) && tray == 0x60 && count2 == count1 + 1;
    KiTestMiscSmcOk = ok;
    // The state read from the SMC is kept, as the stock kernel keeps it (GAP-HAL-03): a second call makes no SMBus transaction and answers the same.
    ULONG transactions = hardware::chipset::SMBusTransactionCount, count3;
    KiTestMiscTrayCacheOk = NT_SUCCESS(HalReadSMCTrayState(&tray, &count3)) && tray == 0x60 && count3 == count2 &&
                            hardware::chipset::SMBusTransactionCount == transactions;

    // The front LED on those two events (spec/oxos_internal/36 §2): it flashes green fast from "tray opening" until the next "tray state changed", and
    // not at all on a console without a DVD drive, whose SMC reports the first event after each power-on and never a result. Seen as the kernel's own
    // record of the flash (xemu's SMC does not give the LED sequence back): bit 0 flashing, bit 1 ended by the result, bit 2 no flash without a drive.
    {
        ULONG leds = 0, absent = hardware::ide::DvdAbsentReason;
        hardware::chipset::HandleSmcEvents(0x40);
        if (hardware::chipset::TrayClosing)
            leds |= 1;
        hardware::chipset::HandleSmcEvents(0x02);
        if (!hardware::chipset::TrayClosing)
            leds |= 2;
        hardware::ide::DvdAbsentReason = 1;
        hardware::chipset::HandleSmcEvents(0x40);
        if (!hardware::chipset::TrayClosing)
            leds |= 4;
        hardware::chipset::HandleSmcEvents(0x02);
        hardware::ide::DvdAbsentReason = absent;
        KiTestMiscLedOk = leds;
    }

    // FATX scatter/gather: three pages written with NtWriteFileGather, read back into pages in reverse order with NtReadFileScatter, then the file is deleted.
    {
        auto pages = (PUCHAR)MmAllocateContiguousMemory(6 * PAGE_SIZE);
        ok = pages != nullptr;
        if (ok) {
            FILE_SEGMENT_ELEMENT out[4] = {}, in[4] = {};
            for (ULONG i = 0; i < 3; i++) {
                memset(pages + i * PAGE_SIZE, (UCHAR)(0xA0 + i), PAGE_SIZE);
                out[i].Buffer = pages + i * PAGE_SIZE;
                in[i].Buffer = pages + (5 - i) * PAGE_SIZE;
            }
            OBJECT_STRING name;
            RtlInitAnsiString(&name, "\\Device\\Harddisk0\\Partition1\\XkTest\\sg.bin");
            OBJECT_ATTRIBUTES a = {nullptr, &name, OBJ_CASE_INSENSITIVE};
            IO_STATUS_BLOCK iosb;
            HANDLE h;
            ok = NT_SUCCESS(NtCreateFile(&h, GENERIC_READ | GENERIC_WRITE | DELETE | SYNCHRONIZE, &a, &iosb, nullptr, 0x80 /*FILE_ATTRIBUTE_NORMAL*/, 0,
                                         FILE_OVERWRITE_IF, FILE_NO_INTERMEDIATE_BUFFERING | FILE_SYNCHRONOUS_IO_NONALERT));
            if (ok) {
                LARGE_INTEGER zero;
                zero.QuadPart = 0;
                ok &= NtWriteFileGather(h, nullptr, nullptr, nullptr, &iosb, out, 3 * PAGE_SIZE, &zero) == 0 && iosb.Information == 3 * PAGE_SIZE;
                ok &= NtReadFileScatter(h, nullptr, nullptr, nullptr, &iosb, in, 3 * PAGE_SIZE, &zero) == 0 && iosb.Information == 3 * PAGE_SIZE;
                for (ULONG i = 0; i < 3 && ok; i++) {
                    PUCHAR page = pages + (5 - i) * PAGE_SIZE;
                    ok = page[0] == 0xA0 + i && page[PAGE_SIZE - 1] == 0xA0 + i;
                }
                ok &= NtReadFileScatter(h, nullptr, nullptr, nullptr, &iosb, in, 100, &zero) == STATUS_INVALID_PARAMETER;
                FILE_DISPOSITION_INFORMATION del = {TRUE};
                ok &= NtSetInformationFile(h, &iosb, &del, sizeof(del), FileDispositionInformation) == 0;
                NtClose(h);
            }
            MmFreeContiguousMemory(pages);
        }
        KiTestMiscScatterOk = ok;
    }

    // Performance counter: monotonic, and one KeTickCount second ≈ KeQueryPerformanceFrequency (3.375 MHz). Up to 5 seconds are measured until one is within
    // 2%: an emulator on a busy host delivers clock interrupts late, which makes a second look longer (more counts), so one bad second is the host, while a
    // wrong counter fails all 5.
    {
        LONGLONG f = KeQueryPerformanceFrequency().QuadPart, rate = 0;
        bool monotonic = true, inRange = false;
        for (ULONG attempt = 0; attempt < 5 && !inRange; attempt++) {
            ULONG t0 = KeTickCount;
            while (KeTickCount == t0) {
                // Wait for the next clock tick.
            }
            LARGE_INTEGER start = KeQueryPerformanceCounter(), last = start, now;
            ULONG startTick = KeTickCount;
            while (KeTickCount - startTick < 1000) {
                now = KeQueryPerformanceCounter();
                monotonic &= now.QuadPart >= last.QuadPart;
                last = now;
            }
            rate = last.QuadPart - start.QuadPart;
            inRange = rate > f * 98 / 100 && rate < f * 102 / 100;
        }
        KiTestMiscPmTicksPerSecond = (ULONG)rate;
        KiTestMiscPerfOk = monotonic && f == 3375000 && inRange;
    }

    // TV encoder: every mode word below programs the encoder's rows (spec/stock/18-20), which read back as written on Conexant and Focus (xemu's encoder models
    // store them; on the Xcalibur every 32-bit write must complete); then the previous mode is restored. make test_encoders: 11 SD (composite, SCART,
    // component) and 4 HD mode words.
    static const ULONG cxModes[] = {0x04010101, 0x04020202, 0x04010103, 0x44030307, 0x44040408, 0x0401010B,
                                    0x2001010B, 0x60030307, 0x0801010D, 0x48030314, 0x08010119,
                                    0x88070701, 0x88080801, 0x880B0A02, 0x880E0C03};
    const ULONG *modesBegin = hardware::video::EncoderAddress ? cxModes : nullptr;
    if (modesBegin) {
        const ULONG *modesEnd = cxModes + sizeof(cxModes) / sizeof(cxModes[0]);
        ULONG previous = 0;
        AvSendTVEncoderOption(nullptr, 0x0D, 0, &previous);
        ULONG fb = *(volatile ULONG *)0xFD600800, ok = 0;
        for (const ULONG *mode = modesBegin; mode < modesEnd; mode++) {
            AvSetDisplayMode((PVOID)0xFD000000, 0, *mode, 0x12, 640 * 4, fb);
            if (hardware::video::EncoderProgrammed == *mode && hardware::video::EncoderMismatches == 0)
                ok++;
        }
        KiTestAvModesTried = (ULONG)(modesEnd - modesBegin);
        KiTestAvModesOk = ok;
        KiTestAvOptionsOk = KiTestAvOptions(fb);
        KiTestAvPackOk = KiTestAvPack(fb);
        if (previous)
            AvSetDisplayMode((PVOID)0xFD000000, 0, previous, 0x12, 640 * 4, fb);
    }

    KiTestMiscPhyStatus = PhyInitialize(TRUE, nullptr);
    KiTestMiscPhyLink = PhyGetLinkState(TRUE);
    KiTestMiscDone = 1;
}

void KiStartMiscSelfTests() {
    core::CreateSystemThread(MiscControllerThread, nullptr, 0, 9);
}
