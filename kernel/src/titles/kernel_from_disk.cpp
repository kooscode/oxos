// Kernel From Disk (OXOS addition, spec/oxos_internal/54): the kernel in flash boots the OXOS BIOS image that oxos_settings.ini's [kernel_from_disk] names
// (kernel_from_disk_enabled = yes, kernel_from_disk_file = C:\OXOS\bios\...). Only the image's payload is used, as netboot does (spec/oxos_internal/09 §4):
// the kernel stream, the key block and the splash. The flashed kernel unpacks the kernel into staging memory while its splash shows, quiesces the devices as a
// quick reboot does, and the trampoline (arch/kernel_from_disk.S) copies it to 0x10000 and calls its KernelEntry as the 2BL would, with a third argument:
// this file's record, which tells the disk kernel it was handed the console. How BIOS loaders hand a console to another image was learnt from The PhoeniX
// Project's Phoenix Bios Loader, rmenhal's PBL Metoo Edition, Xbox-Linux's xbeboot and Cromwell's Xromwell (spec 54 §11, THIRD_PARTY_NOTICES.md); none of
// their code is here.
#include <titles/titles.h>
#include <boot_splash/boot_splash.h>
#include <core/core.h>
#include <hardware/chipset/chipset.h>
#include <hardware/video/video.h>
#include <io/io.h>
#include <memory/memory.h>
#include <runtime/runtime.h>
#include <diagnostics/diagnostics.h>
#include <graphics/graphics.h>
#include <extensions/extension_state.h>
#include <kernel_modules/kernel_modules.h>
#include <ini_file/settings_ini.h>

extern "C" void KiQuickRebootQuiesce();
extern "C" UCHAR KfdTrampolineStart[], KfdTrampolineEnd[];

namespace xk::titles {

// How this kernel was started (spec 54 §5): KERNEL_FROM_DISK_HANDED_OVER and the record's flags when a flashed kernel handed it the console. Survives quick
// reboots, for the version label's -D.
XK_PERSIST volatile ULONG KernelFromDiskFlags;
// Where this kernel came from at its cold boot: BOOTED_FROM_*.
ULONG BootedFrom;

namespace {

constexpr ULONG RECORD_MAGIC = 0x464B584F; // 'OXKF'
constexpr ULONG RECORD_VERSION = 1;

// The record the flashed kernel hands over, at a physical address in its staging memory (the third argument of KernelEntry; spec 54 §4).
struct KERNEL_FROM_DISK_RECORD {
    ULONG Magic;             // 'OXKF'
    ULONG Self;              // its own physical address (a check against a stray third argument)
    ULONG Version;           // RECORD_VERSION
    ULONG Flags;             // KERNEL_FROM_DISK_*
    ULONG BootFlags;         // the flashed kernel's hardware::chipset::BootFlags (the SMC's power-on reason)
    char FlashedVersion[24]; // the flashed kernel's version label, for the disk kernel's log
    ULONG ScreenPhysical;    // the flashed kernel's splash frame, still on screen (0: none; the screen is off)
    ULONG ScreenBytes;
    ULONG DisplayMode;       // with the frame: the flashed kernel's last full mode change and its CR25 bits (hardware::video::GetDisplayState)
    ULONG DisplayCr25;
};

// The 2BL's boot source record (boot/bl.cpp BlMain): physical 0x2390, 'OXBS', then 1 flash or 2 netboot. A 2BL older than Kernel From Disk writes none: a
// flash boot.
constexpr ULONG BOOT_SOURCE_RECORD = 0x80002390, BOOT_SOURCE_MAGIC = 0x5342584F;

} // namespace

#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")
} // namespace xk::titles
// The inflater (shared with the 2BL), its code and tables boot-only.
#include "../../boot/inflate.h"
namespace xk::titles {

// At kernel entry on a cold boot, before the memory manager reuses page 2 or the staging memory: the hand-over record when the third argument is one, else
// the 2BL's boot source record. Anything else in the argument's slot (a 2BL leaves its stack there) is ignored: only an address inside 1-64 MB, which the
// 2BL's page directory maps at its own address, is read at all.
void TakeBootRecords(ULONG Argument) {
    KernelFromDiskFlags = 0;
    auto source = (volatile ULONG *)BOOT_SOURCE_RECORD;
    BootedFrom = source[0] == BOOT_SOURCE_MAGIC && source[1] == 2 ? BOOTED_FROM_NETBOOT : BOOTED_FROM_FLASH;
    source[0] = 0;
    extensions::SetKernelVersionText(false);
    if (Argument < 0x00100000 || Argument > 0x04000000 - sizeof(KERNEL_FROM_DISK_RECORD) || (Argument & 3))
        return;
    auto record = (const volatile KERNEL_FROM_DISK_RECORD *)Argument;
    if (record->Magic != RECORD_MAGIC || record->Self != Argument || record->Version != RECORD_VERSION)
        return;
    BootedFrom = BOOTED_FROM_DISK;
    KernelFromDiskFlags = record->Flags | KERNEL_FROM_DISK_HANDED_OVER;
    // The SMC's power-on reason as the flashed kernel read it (hardware::chipset::InitSmcColdBoot takes it as it is); its fatal-error screen was shown.
    hardware::chipset::BootFlags = record->BootFlags & ~0x20UL;
    extensions::SetKernelVersionText(true);
    boot_splash::TakeHandedScreen(record->ScreenPhysical, record->ScreenBytes);
    if (record->ScreenPhysical)
        hardware::video::SetDisplayState(record->DisplayMode, (UCHAR)record->DisplayCr25);
    char version[24];
    for (ULONG i = 0; i < sizeof(version); i++)
        version[i] = record->FlashedVersion[i];
    version[sizeof(version) - 1] = 0;
    XK_SERIAL("kernel from disk: handed over by the flashed kernel %s (boot flags %#lx)\n", version, record->BootFlags);
}

namespace {

constexpr ULONG POOL_TAG = 'dFkX';
constexpr ULONG MAX_IMAGE = 0x100000;
constexpr ULONG PAYLOAD_OFFSET = 0x6000, PAYLOAD_MAGIC = 0x504B584F; // 'OXKP' (tools/mkbios.py)
constexpr ULONG VERSION_OFFSET = 0x6020, VERSION_MAGIC = 0x564B584F; // 'OXKV' (tools/mkbios.py)
constexpr ULONG KERNEL_PHYSICAL = 0x10000, KERNEL_BASE = 0x80010000, KERNEL_MAX = 0x200000;
constexpr ULONG SPLASH_RAM = 0x00C00000, SPLASH_RAM_MAX = 0x40000, SPLASH_RECORD = 0x380, SPLASH_RECORD_MAGIC = 0x5053584F; // boot/bl.cpp
constexpr ULONG TRAMPOLINE_CODE = 0x100;

// The staging memory's layout: page 0 the trampoline's parameters, code and stack; page 1 the new page 2 (physical 0x2000: the 2BL's records); then the key
// block, the record, the kernel image and the splash.
constexpr ULONG STAGE_PAGE2 = 0x1000, STAGE_KEYS = 0x2000, STAGE_RECORD = 0x2400, STAGE_KERNEL = 0x3000;

// Page 0 of the staging memory, read by the trampoline (arch/kernel_from_disk.S lists the offsets).
struct TRAMPOLINE_PARAMETERS {
    ULONG Entry, Keys, Record, CopyCount;
    struct {
        ULONG Source, Destination, Bytes;
    } Copies[4];
    ULONG Pad[(0x80 - 0x10 - 4 * 12) / 4];
    ULONGLONG Gdt[3];
    USHORT GdtLimit;
    ULONG GdtBase;
} __attribute__((packed));
static_assert(__builtin_offsetof(TRAMPOLINE_PARAMETERS, Gdt) == 0x80 && __builtin_offsetof(TRAMPOLINE_PARAMETERS, GdtLimit) == 0x98);

// The image's version record (tools/mkbios.py).
struct IMAGE_VERSION_RECORD {
    ULONG Magic;     // 'OXKV'
    char Text[16];   // "0.6.7", "0.6.7+s", "DEV", NUL-padded
    ULONG Stamp;     // its kernel's PE TimeDateStamp
    ULONG Reserved[2];
};

// The image chosen at this cold boot (pool memory, freed once the boot record is written, so nothing of it stays resident): the settings read, the
// image's version text and kernel stamp, and why it cannot be used (null: it can, or Kernel From Disk is off).
struct CHOSEN_IMAGE {
    KERNEL_FROM_DISK_SETTINGS Settings;
    char Version[17];
    ULONG Stamp;
    const char *Problem;
};
CHOSEN_IMAGE *Chosen;

// The boot record's lines and the problems it names (spec 54 §5). Named arrays, so they stay in the boot-only data with the code that uses them.
constexpr char FLASH_LINES[] = "version = %s\nkernel_stamp = %#lx\n";
constexpr char BOOTED_DISK_LINES[] = "version = %s+kfd%s\nkernel_stamp = %#lx\nfrom = disk\nfile = %s\n";
constexpr char BOOTED_LINES[] = "version = %s\nkernel_stamp = %#lx\nfrom = %s\n";
constexpr char PROBLEM_LINE[] = "kernel_from_disk_problem = %s: %s\n";
constexpr char BOOT_ONCE_LINE[] = "boot_once = yes\n";
constexpr char FROM_FLASH[] = "flash", FROM_NETBOOT[] = "netboot", SERIAL_BUILD[] = "s", NOTHING[] = "";
constexpr char PROBLEM_NO_FILE[] = "no file OXOS can open", PROBLEM_NOT_READ[] = "the file cannot be read";
constexpr char PROBLEM_NOT_OXOS[] = "not an OXOS BIOS image", PROBLEM_TOO_OLD[] = "built before Kernel From Disk";
constexpr char SPLASH_MAGIC[] = "XKSPLASH";
constexpr char PROBLEM_NO_UNPACK[] = "its kernel does not unpack", PROBLEM_NO_MEMORY[] = "no memory to unpack it";

ULONG RoundUp(ULONG Value, ULONG To) {
    return (Value + To - 1) & ~(To - 1);
}

// This kernel's PE TimeDateStamp.
ULONG OwnKernelStamp() {
    auto image = (const UCHAR *)KERNEL_BASE;
    return *(const ULONG *)(image + *(const ULONG *)(image + 0x3C) + 8);
}

// The chosen image's details are no longer needed.
void DropChosenImage() {
    if (Chosen)
        ExFreePool(Chosen);
    Chosen = nullptr;
}

// The splash in the image's boot bank (payload words 6 and 7), as boot/bl.cpp BlSplashSize accepts it: "XKSPLASH", version 2, the scene's length.
ULONG ImageSplashSize(const UCHAR *Image, ULONG ImageSize, ULONG &Offset) {
    auto payload = (const ULONG *)(Image + PAYLOAD_OFFSET);
    Offset = payload[6];
    ULONG room = payload[7];
    if (!Offset || Offset < PAYLOAD_OFFSET + 0x40 || Offset >= ImageSize || room > ImageSize - Offset || room < 20)
        return 0;
    if (memcmp(Image + Offset, SPLASH_MAGIC, 8) || *(const ULONG *)(Image + Offset + 8) != 2)
        return 0;
    ULONG size = 20 + *(const ULONG *)(Image + Offset + 12);
    return size <= room && size <= SPLASH_RAM_MAX ? size : 0;
}

// The image unpacked into staging memory with everything the trampoline needs (TRAMPOLINE_PARAMETERS, the record, the copies); spec 54 §3. Null when it is
// not an OXOS BIOS image with a version record whose kernel unpacks; Image is freed either way.
UCHAR *StageImage(UCHAR *Image, ULONG Got) {
    auto payload = (const ULONG *)(Image + PAYLOAD_OFFSET);
    auto version = (const IMAGE_VERSION_RECORD *)(Image + VERSION_OFFSET);
    ULONG kernelOffset = payload[1], packed = payload[2], kernelSize = payload[3], keysOffset = payload[4], keysSize = payload[5];
    if (Got < 0x40000 || payload[0] != PAYLOAD_MAGIC || kernelOffset >= Got || packed > Got - kernelOffset || !kernelSize || kernelSize > KERNEL_MAX ||
        keysOffset >= Got || keysSize > 0x400 || keysSize > Got - keysOffset) {
        XK_SERIAL("kernel from disk: %s (%lu bytes) is not an OXOS BIOS image\n", Chosen->Settings.File, Got);
        Chosen->Problem = PROBLEM_NOT_OXOS;
        ExFreePool(Image);
        return nullptr;
    }
    // Images from before Kernel From Disk have no version record: their kernels cannot take the hand-over record.
    if (version->Magic != VERSION_MAGIC) {
        XK_SERIAL("kernel from disk: %s has no version record (built before Kernel From Disk)\n", Chosen->Settings.File);
        Chosen->Problem = PROBLEM_TOO_OLD;
        ExFreePool(Image);
        return nullptr;
    }
    memcpy(Chosen->Version, version->Text, sizeof(version->Text));
    Chosen->Version[sizeof(version->Text)] = 0;
    Chosen->Stamp = version->Stamp;
    ULONG splashOffset;
    ULONG splashSize = ImageSplashSize(Image, Got, splashOffset);
    ULONG stageBytes = STAGE_KERNEL + RoundUp(kernelSize, 0x1000) + RoundUp(splashSize, 0x1000);
    // Staging above 16 MB: away from everything the copies write (0x2000, 0xF000, 0x10000 + the kernel, 0xC00000 + the splash) and from the 2BL's area at
    // 0x400000 that the disk kernel erases at its entry.
    auto stage = (UCHAR *)MmAllocateContiguousMemoryEx(stageBytes, 0x01000000, 0x03FFFFFF, 0, PAGE_READWRITE);
    if (!stage) {
        XK_SERIAL("kernel from disk: no %lu bytes of staging memory\n", stageBytes);
        Chosen->Problem = PROBLEM_NO_MEMORY;
        ExFreePool(Image);
        return nullptr;
    }
    ULONG stagePhysical = (ULONG)MmGetPhysicalAddress(stage);
    memset(stage, 0, STAGE_KERNEL);
    xk_inflate::Inflater s = {Image + kernelOffset, packed, 0, 0, 0, stage + STAGE_KERNEL, kernelSize, 0, false};
    bool inflated = xk_inflate::Inflate(s) && s.OutPos == kernelSize;
    const UCHAR *kernel = stage + STAGE_KERNEL;
    ULONG nt = inflated ? *(const ULONG *)(kernel + 0x3C) : 0;
    if (!inflated || nt > kernelSize - 0x60 || *(const ULONG *)(kernel + nt) != 0x4550 || *(const ULONG *)(kernel + nt + 0x34) != KERNEL_BASE) {
        XK_SERIAL("kernel from disk: %s's kernel does not unpack to an image at %#lx\n", Chosen->Settings.File, KERNEL_BASE);
        Chosen->Problem = PROBLEM_NO_UNPACK;
        MmFreeContiguousMemory(stage);
        ExFreePool(Image);
        return nullptr;
    }
    ULONG entry = KERNEL_BASE + *(const ULONG *)(kernel + nt + 0x28);
    memcpy(stage + STAGE_KEYS, Image + keysOffset, keysSize);
    if (splashSize)
        memcpy(stage + STAGE_KERNEL + RoundUp(kernelSize, 0x1000), Image + splashOffset, splashSize);
    ExFreePool(Image);

    // Page 2 for the disk kernel: the 2BL's records are diagnostics (zero: none), the splash record points at the splash copy (boot/bl.cpp BlCopySplash).
    auto page2 = (ULONG *)(stage + STAGE_PAGE2 + SPLASH_RECORD);
    page2[0] = SPLASH_RECORD_MAGIC;
    page2[1] = SPLASH_RAM;
    page2[2] = splashSize;

    auto record = (KERNEL_FROM_DISK_RECORD *)(stage + STAGE_RECORD);
    record->Magic = RECORD_MAGIC;
    record->Self = stagePhysical + STAGE_RECORD;
    record->Version = RECORD_VERSION;
    record->Flags = KERNEL_FROM_DISK_BUTTONS_CHECKED;
    record->BootFlags = hardware::chipset::BootFlags;
    graphics::VersionLabel(record->FlashedVersion, sizeof(record->FlashedVersion));

    auto p = (TRAMPOLINE_PARAMETERS *)stage;
    p->Entry = entry;
    p->Keys = stagePhysical + STAGE_KEYS;
    p->Record = stagePhysical + STAGE_RECORD;
    p->Copies[0] = {stagePhysical + STAGE_KERNEL, KERNEL_PHYSICAL, kernelSize};
    p->Copies[1] = {stagePhysical + STAGE_PAGE2, 0x2000, 0x1000};
    p->CopyCount = 2;
    if (splashSize)
        p->Copies[p->CopyCount++] = {stagePhysical + STAGE_KERNEL + RoundUp(kernelSize, 0x1000), SPLASH_RAM, splashSize};
    p->Gdt[0] = 0;
    p->Gdt[1] = 0x00CF9A000000FFFFULL; // 0x08: flat 32-bit code
    p->Gdt[2] = 0x00CF92000000FFFFULL; // 0x10: flat data
    p->GdtLimit = sizeof(p->Gdt) - 1;
    p->GdtBase = stagePhysical + 0x80;
    ULONG codeSize = (ULONG)(KfdTrampolineEnd - KfdTrampolineStart);
    memcpy(stage + TRAMPOLINE_CODE, KfdTrampolineStart, codeSize);
    XK_SERIAL("kernel from disk: %s, OXOS %s (%lu bytes packed, %lu unpacked, entry %#lx, splash %lu bytes) staged at %#lx\n", Chosen->Settings.File,
              Chosen->Version, packed, kernelSize, entry, splashSize, stagePhysical);
    return stage;
}

// The console to the staged kernel: the splash frame and display state into the record, the devices quiesced, then the trampoline (spec 54 §4). Does not
// return.
[[noreturn]] void HandOver(UCHAR *Stage) {
    ULONG stagePhysical = (ULONG)MmGetPhysicalAddress(Stage);
    auto p = (TRAMPOLINE_PARAMETERS *)Stage;
    auto record = (KERNEL_FROM_DISK_RECORD *)(Stage + STAGE_RECORD);
    // The splash frame stays on screen for the disk kernel, unless a copy would write over it: then the screen goes off (not EndSplash, which frees the
    // boot-only code this runs from).
    ULONG screenBytes;
    ULONG screen = boot_splash::HandOverSplash(&screenBytes);
    for (ULONG i = 0; screen && i < p->CopyCount; i++) {
        if (p->Copies[i].Destination < screen + screenBytes && screen < p->Copies[i].Destination + p->Copies[i].Bytes)
            screen = 0;
    }
    if (!screen)
        boot_splash::StopSplash();
    record->ScreenPhysical = screen;
    record->ScreenBytes = screen ? screenBytes : 0;
    UCHAR cr25;
    record->DisplayMode = hardware::video::GetDisplayState(&cr25);
    record->DisplayCr25 = cr25;
    XK_SERIAL("kernel from disk: handing over (screen %#lx)\n", screen);
    diagnostics::BootMarksDone(); // this boot ends here: the disk kernel must not report it as stopped in start-up
    KfRaiseIrql(HIGH_LEVEL);
    __asm__ volatile("cli");
    KiQuickRebootQuiesce();
    // The staging's first 4 MB region mapped at its own address (a 4 MB page in the current page directory, through its self-map at 0xC0300000), so the
    // trampoline keeps running when paging goes off.
    ((volatile ULONG *)0xC0300000)[stagePhysical >> 22] = (stagePhysical & 0xFFC00000) | 0xE3;
    __asm__ volatile("movl %%cr3, %%eax\n\tmovl %%eax, %%cr3" ::: "eax", "memory");
    auto trampoline = (void (*)(ULONG))(stagePhysical + TRAMPOLINE_CODE);
    trampoline(stagePhysical);
    for (;;) {
        // Not reached: the trampoline enters the disk kernel.
    }
}

} // namespace

// The flashed kernel, while its splash shows (title_loader.cpp LaunchAtColdBoot; spec 54 §3): the image [kernel_from_disk] names, read, checked and unpacked
// into staging memory. Null when Kernel From Disk is off, this kernel was netbooted or handed over itself, or the image cannot be used (the boot record says
// why): this kernel runs the console.
UCHAR *PrepareKernelFromDisk() {
    if (BootedFrom != BOOTED_FROM_FLASH || !kernel_modules::Modules)
        return nullptr;
    Chosen = (CHOSEN_IMAGE *)ExAllocatePoolWithTag(sizeof(CHOSEN_IMAGE), POOL_TAG);
    if (!Chosen)
        return nullptr;
    memset(Chosen, 0, sizeof(*Chosen));
    auto &settings = Chosen->Settings;
    kernel_modules::Modules->ReadKernelFromDiskSettings(&settings);
    if (!settings.Enabled)
        return nullptr;
    UCHAR *stage = nullptr;
    ULONG got;
    NTSTATUS status = STATUS_OBJECT_NAME_INVALID;
    if (settings.Path[0]) {
        auto image = (UCHAR *)ReadOXOSFile(settings.Path, MAX_IMAGE, POOL_TAG, &got, &status);
        if (image)
            stage = StageImage(image, got);
        else
            Chosen->Problem = PROBLEM_NOT_READ;
        if (!image)
            XK_SERIAL("kernel from disk: %s not read (%#lx)\n", settings.Path, status);
    } else {
        Chosen->Problem = PROBLEM_NO_FILE;
        XK_SERIAL("kernel from disk: kernel_from_disk_file names no file OXOS can open\n");
    }
    if (stage && Chosen->Stamp == OwnKernelStamp()) {
        XK_SERIAL("kernel from disk: %s is this kernel: no hand-over\n", Chosen->Settings.File);
        MmFreeContiguousMemory(stage);
        return nullptr;
    }
    return stage;
}

// The boot record (spec 54 §5): [flash] from a kernel in flash, [booted] for the kernel that runs the console (Stage: the disk kernel about to be handed
// it). Through the boot record module: nothing without the kernel modules.
void WriteBootRecord(const UCHAR *Stage) {
    if (!kernel_modules::Modules || BootedFrom == BOOTED_FROM_DISK) {
        DropChosenImage();
        return;
    }
    char flash[96], booted[192 + 2 * INI_REDIRECT_MAX_PATH];
    snprintf(flash, sizeof(flash), FLASH_LINES, extensions::KernelVersionText, OwnKernelStamp());
    int n;
    if (Stage) {
        // The image's "0.6.7" becomes "0.6.7+kfd", its "0.6.7+s" "0.6.7+kfds" (s always last).
        auto plus = (char *)memchr(Chosen->Version, '+', strlen(Chosen->Version));
        bool serial = plus && plus[1] == 's';
        if (plus)
            *plus = 0;
        n = snprintf(booted, sizeof(booted), BOOTED_DISK_LINES, Chosen->Version, serial ? SERIAL_BUILD : NOTHING, Chosen->Stamp, Chosen->Settings.File);
    } else {
        n = snprintf(booted, sizeof(booted), BOOTED_LINES, extensions::KernelVersionText, OwnKernelStamp(),
                     BootedFrom == BOOTED_FROM_NETBOOT ? FROM_NETBOOT : FROM_FLASH);
    }
    // Kernel From Disk was on but its image could not be used: why, for the user (and phase 2's Boot Manager).
    if (!Stage && Chosen && Chosen->Problem && n > 0 && n < (int)sizeof(booted))
        n += snprintf(booted + n, sizeof(booted) - n, PROBLEM_LINE, Chosen->Settings.File, Chosen->Problem);
    // The Boot Manager's "Boot once" chose this boot's kernel (spec 54 §12.2).
    if (Chosen && Chosen->Settings.BootOnce && n > 0 && n < (int)sizeof(booted))
        snprintf(booted + n, sizeof(booted) - n, BOOT_ONCE_LINE);
    kernel_modules::Modules->WriteBootInfo(BootedFrom == BOOTED_FROM_FLASH ? flash : nullptr, booted);
    DropChosenImage();
}

// Neither X nor B was held: the prepared kernel gets the console. Does not return.
void BootPreparedKernel(UCHAR *Stage) {
    HandOver(Stage);
}

// X or B was held: this kernel keeps the console.
void DiscardPreparedKernel(UCHAR *Stage) {
    MmFreeContiguousMemory(Stage);
}

#pragma const_seg()
#pragma code_seg()

} // namespace xk::titles
