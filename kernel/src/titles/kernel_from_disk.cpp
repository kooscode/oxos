// Kernel From Disk (OXOS addition, spec/oxos_internal/54): the kernel in flash boots the OXOS BIOS image that oxos_settings.ini's [kernel_from_disk] names
// (kernel_from_disk_enabled = yes, kernel_from_disk_file = C:\OXOS\bios\...). Only the image's payload is used, as netboot does (spec/oxos_internal/09 §4):
// the kernel stream, the key block and the splash. The flashed kernel unpacks the kernel into staging memory after its splash, quiesces the devices as a
// quick reboot does, and the trampoline copies it to 0x10000 and calls its KernelEntry as the 2BL would, with a third argument: the hand-over record, which
// tells the disk kernel it was handed the console. The image's checks, the staging and the trampoline are shared with oxos_loader.xbe
// (shared/kernel_handover, spec/oxos_internal/55). How BIOS loaders hand a console to another image was learnt from The PhoeniX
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
#include <filesystems/filesystems.h>
#include <graphics/graphics.h>
#include <extensions/extension_state.h>
#include <kernel_modules/kernel_modules.h>
#include <ini_file/settings_ini.h>

extern "C" void KiQuickRebootQuiesce();

namespace xk::titles {

// How this kernel was started (spec 54 §5): KERNEL_FROM_DISK_HANDED_OVER and the record's flags when a flashed kernel handed it the console. Survives quick
// reboots, for the version label's -D.
XK_PERSIST volatile ULONG KernelFromDiskFlags;
// Where this kernel came from at its cold boot: BOOTED_FROM_*.
ULONG BootedFrom;

namespace {

// The 2BL's boot source record (boot/bl.cpp BlMain): physical 0x2390, 'OXBS', then 1 flash or 2 netboot. A 2BL older than Kernel From Disk writes none: a
// flash boot.
constexpr ULONG BOOT_SOURCE_RECORD = 0x80002390, BOOT_SOURCE_MAGIC = 0x5342584F;

} // namespace

#pragma code_seg(".xkb")
#pragma const_seg(".xka$y")
} // namespace xk::titles
// The image's checks and staging (shared with oxos_loader.xbe) and the inflater (shared with the 2BL), their code and tables boot-only.
#include <kernel_handover/kernel_handover.h>
namespace xk::titles {

namespace handover = oxos::kernel_handover;
static_assert(KERNEL_FROM_DISK_BUTTONS_CHECKED == handover::RECORD_BUTTONS_CHECKED && KERNEL_FROM_DISK_LOADER == handover::RECORD_LOADER &&
              KERNEL_FROM_DISK_STARTED_BY_LOADER == handover::RECORD_STARTED_BY_LOADER);

// At kernel entry on a cold boot, before the memory manager reuses page 2 or the staging memory: the hand-over record when the third argument is one, else
// the 2BL's boot source record. Anything else in the argument's slot (a 2BL leaves its stack there) is ignored: only an address inside 1-64 MB, which the
// 2BL's page directory maps at its own address, is read at all.
void TakeBootRecords(ULONG Argument) {
    KernelFromDiskFlags = 0;
    auto source = (volatile ULONG *)BOOT_SOURCE_RECORD;
    BootedFrom = source[0] == BOOT_SOURCE_MAGIC && source[1] == 2 ? BOOTED_FROM_NETBOOT : BOOTED_FROM_FLASH;
    source[0] = 0;
    extensions::SetKernelVersionText(false);
    if (Argument < 0x00100000 || Argument > 0x04000000 - sizeof(handover::RECORD) || (Argument & 3))
        return;
    auto record = (const volatile handover::RECORD *)Argument;
    if (record->Magic != handover::RECORD_MAGIC || record->Self != Argument || record->Version != handover::RECORD_VERSION)
        return;
    // Started by the OXOS Loader (spec/oxos_internal/55): this kernel takes the place of the kernel in flash (Kernel From Disk, the boot record).
    BootedFrom = record->Flags & handover::RECORD_LOADER ? BOOTED_FROM_LOADER : BOOTED_FROM_DISK;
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
    XK_SERIAL("kernel from disk: handed over by %s (boot flags %#lx)\n", version, (ULONG)record->BootFlags);
}

namespace {

constexpr ULONG POOL_TAG = 'dFkX';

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
constexpr char FLASH_LINES[] = "version = %s\nkernel_stamp = %#lx\n%s";
constexpr char LOADER_LINE[] = "loader = yes\n";
constexpr char BOOTED_DISK_LINES[] = "version = %s+kfd%s\nkernel_stamp = %#lx\nfrom = disk\nfile = %s\n";
constexpr char BOOTED_LINES[] = "version = %s\nkernel_stamp = %#lx\nfrom = %s\n";
constexpr char PROBLEM_LINE[] = "kernel_from_disk_problem = %s: %s\n";
constexpr char BOOT_ONCE_LINE[] = "boot_once = yes\n";
constexpr char FROM_FLASH[] = "flash", FROM_NETBOOT[] = "netboot", FROM_LOADER[] = "loader", SERIAL_BUILD[] = "s", NOTHING[] = "";
constexpr char PROBLEM_NO_FILE[] = "no file OXOS can open", PROBLEM_NOT_READ[] = "the file cannot be read";
constexpr char PROBLEM_NOT_OXOS[] = "not an OXOS BIOS image", PROBLEM_TOO_OLD[] = "built before Kernel From Disk";
constexpr char PROBLEM_NO_UNPACK[] = "its kernel does not unpack", PROBLEM_NO_MEMORY[] = "no memory to unpack it";

// This kernel's PE TimeDateStamp.
ULONG OwnKernelStamp() {
    auto image = (const UCHAR *)handover::KERNEL_BASE;
    return *(const ULONG *)(image + *(const ULONG *)(image + 0x3C) + 8);
}

// The chosen image's details are no longer needed.
void DropChosenImage() {
    if (Chosen)
        ExFreePool(Chosen);
    Chosen = nullptr;
}

// The image unpacked into staging memory with everything the trampoline needs (shared/kernel_handover, spec 54 §3). Null when it is not an OXOS BIOS image
// with a version record whose kernel unpacks; Image is freed either way.
UCHAR *StageImage(UCHAR *Image, ULONG Got) {
    handover::IMAGE image;
    handover::Problem problem = handover::ReadImage(Image, Got, image);
    if (problem == handover::Problem::NOT_OXOS) {
        XK_SERIAL("kernel from disk: %s (%lu bytes) is not an OXOS BIOS image\n", Chosen->Settings.File, Got);
        Chosen->Problem = PROBLEM_NOT_OXOS;
        ExFreePool(Image);
        return nullptr;
    }
    if (problem == handover::Problem::TOO_OLD) {
        XK_SERIAL("kernel from disk: %s has no version record (built before Kernel From Disk)\n", Chosen->Settings.File);
        Chosen->Problem = PROBLEM_TOO_OLD;
        ExFreePool(Image);
        return nullptr;
    }
    memcpy(Chosen->Version, image.Version, sizeof(Chosen->Version));
    Chosen->Stamp = image.Stamp;
    ULONG stageBytes = handover::GetStageSize(image);
    auto stage = (UCHAR *)MmAllocateContiguousMemoryEx(stageBytes, handover::STAGE_LOW, handover::STAGE_HIGH, 0, PAGE_READWRITE);
    if (!stage) {
        XK_SERIAL("kernel from disk: no %lu bytes of staging memory\n", stageBytes);
        Chosen->Problem = PROBLEM_NO_MEMORY;
        ExFreePool(Image);
        return nullptr;
    }
    ULONG stagePhysical = (ULONG)MmGetPhysicalAddress(stage);
    ULONG codeSize = (ULONG)(OxosHandoverTrampolineEnd - OxosHandoverTrampolineStart);
    if (handover::StageImage(image, stage, stagePhysical, OxosHandoverTrampolineStart, codeSize) != handover::Problem::NONE) {
        XK_SERIAL("kernel from disk: %s's kernel does not unpack to an image at %#lx\n", Chosen->Settings.File, (ULONG)handover::KERNEL_BASE);
        Chosen->Problem = PROBLEM_NO_UNPACK;
        MmFreeContiguousMemory(stage);
        ExFreePool(Image);
        return nullptr;
    }
    ExFreePool(Image);
    handover::RECORD &record = handover::GetStagedRecord(stage);
    // X and B were checked; that the OXOS Loader started OXOS at this power-on goes on to the next kernel (spec/oxos_internal/55 §4).
    record.Flags = handover::RECORD_BUTTONS_CHECKED | (KernelFromDiskFlags & KERNEL_FROM_DISK_STARTED_BY_LOADER);
    record.BootFlags = hardware::chipset::BootFlags;
    graphics::VersionLabel(record.FlashedVersion, sizeof(record.FlashedVersion));
    XK_SERIAL("kernel from disk: %s, OXOS %s (%lu bytes packed, %lu unpacked, entry %#lx, splash %lu bytes) staged at %#lx\n", Chosen->Settings.File,
              Chosen->Version, (ULONG)image.Packed, (ULONG)image.KernelSize, (ULONG)((const handover::TRAMPOLINE_PARAMETERS *)stage)->Entry,
              (ULONG)image.SplashSize, stagePhysical);
    return stage;
}

// The console to the staged kernel: the splash frame and display state into the record, the devices quiesced, then the trampoline (spec 54 §4). Does not
// return.
[[noreturn]] void HandOver(UCHAR *Stage) {
    ULONG stagePhysical = (ULONG)MmGetPhysicalAddress(Stage);
    handover::RECORD &record = handover::GetStagedRecord(Stage);
    // The splash frame stays on screen for the disk kernel, unless a copy would write over it: then the screen goes off (not EndSplash, which frees the
    // boot-only code this runs from).
    ULONG screenBytes;
    ULONG screen = boot_splash::HandOverSplash(&screenBytes);
    if (screen && handover::CopiesWriteInto(Stage, screen, screenBytes))
        screen = 0;
    if (!screen)
        boot_splash::StopSplash();
    record.ScreenPhysical = screen;
    record.ScreenBytes = screen ? screenBytes : 0;
    UCHAR cr25;
    record.DisplayMode = hardware::video::GetDisplayState(&cr25);
    record.DisplayCr25 = cr25;
    // An exFAT volume this kernel marked dirty (its boot records and cache files are changes) is marked clean again: the disk kernel starts as from a
    // cold boot and would take the flag for a power cut's (spec/oxos_internal/07 §2.0g).
    filesystems::MarkEXFATVolumeClean();
    XK_SERIAL("kernel from disk: handing over (screen %#lx)\n", screen);
    diagnostics::BootMarksDone(); // this boot ends here: the disk kernel must not report it as stopped in start-up
    KfRaiseIrql(HIGH_LEVEL);
    __asm__ volatile("cli");
    KiQuickRebootQuiesce();
    handover::EnterTrampoline(stagePhysical);
}

} // namespace

// The flashed kernel, or the OXOS Loader's, once X and B are known and neither was held (title_loader.cpp LaunchAtColdBoot; spec 54 §3): the image
// [kernel_from_disk] names, read, checked and unpacked into staging memory. Null when Kernel From Disk is off, this kernel was netbooted or handed over
// by Kernel From Disk, or the image cannot be used (the boot record says why): this kernel runs the console.
UCHAR *PrepareKernelFromDisk() {
    if ((BootedFrom != BOOTED_FROM_FLASH && BootedFrom != BOOTED_FROM_LOADER) || !kernel_modules::Modules)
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
        auto image = (UCHAR *)ReadOXOSFile(settings.Path, handover::MAX_IMAGE, POOL_TAG, &got, &status);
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

// The boot record (spec 54 §5): [flash] from a kernel in flash or the OXOS Loader's (loader = yes), [booted] for the kernel that runs the console (Stage: the
// disk kernel about to be handed it). Through the boot record module: nothing without the kernel modules.
void WriteBootRecord(const UCHAR *Stage) {
    if (!kernel_modules::Modules || BootedFrom == BOOTED_FROM_DISK) {
        DropChosenImage();
        return;
    }
    char flash[96], booted[192 + 2 * INI_REDIRECT_MAX_PATH];
    bool loader = BootedFrom == BOOTED_FROM_LOADER;
    snprintf(flash, sizeof(flash), FLASH_LINES, extensions::KernelVersionText, OwnKernelStamp(), loader ? LOADER_LINE : NOTHING);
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
                     BootedFrom == BOOTED_FROM_NETBOOT ? FROM_NETBOOT : loader ? FROM_LOADER : FROM_FLASH);
    }
    // Kernel From Disk was on but its image could not be used: why, for the user (and phase 2's Boot Manager).
    if (!Stage && Chosen && Chosen->Problem && n > 0 && n < (int)sizeof(booted))
        n += snprintf(booted + n, sizeof(booted) - n, PROBLEM_LINE, Chosen->Settings.File, Chosen->Problem);
    // The Boot Manager's "Boot once" chose this boot's kernel (spec 54 §12.2).
    if (Chosen && Chosen->Settings.BootOnce && n > 0 && n < (int)sizeof(booted))
        snprintf(booted + n, sizeof(booted) - n, BOOT_ONCE_LINE);
    kernel_modules::Modules->WriteBootInfo(BootedFrom == BOOTED_FROM_FLASH || loader ? flash : nullptr, booted);
    DropChosenImage();
}

// Neither X nor B was held: the prepared kernel gets the console. Does not return.
void BootPreparedKernel(UCHAR *Stage) {
    HandOver(Stage);
}

#pragma const_seg()
#pragma code_seg()

} // namespace xk::titles
