// oxos_loader.xbe, the OXOS Loader (spec/oxos_internal/55), released as oxos_vX.Y.Z.xbe: OXOS on a console without OXOS in its flash, such as a softmodded
// one (the stock BIOS in flash, an exploit that starts unsigned XBEs), or one whose modchip holds another BIOS. The release's OXOS BIOS image is built into
// the XBE. The loader shows that image's own splash picture at once, in the mode OXOS's splash uses, unpacks its kernel as the kernel in flash does for
// Kernel From Disk (shared/kernel_handover, spec/oxos_internal/54), stops the devices that write into memory and gives the console to that kernel with the
// picture still on screen. The kernel then takes the place of a kernel in flash: its splash continues from the picture, reads X (File Manager) and B (safe
// mode, the Boot Manager), it boots the image [kernel_from_disk] names (so Live Update's releases run on such a console too) and writes the boot record.
// Nothing waits on the way and nothing else is shown; only a problem opens a text screen. Started while OXOS already runs, it starts XODK Dash instead: a
// dashboard that starts the loader would otherwise start it again for ever.
#include <oxos_kernel.h>

#include <boot_display/boot_mode_word.h>
#include <graphics/vector_renderer.h>
#include <kernel_handover/bus_masters.h>
#include <kernel_handover/kernel_handover.h>
#include <xodk/console/system.hpp>
#include <xodk/title/title.hpp>
#include <xodk/ui/ui.hpp>

#include "../oxos_theme/oxos_theme.hpp"
#include "loader_version.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

namespace handover = oxos::kernel_handover;

// The OXOS BIOS image built into the loader: the release's 256 KB image (apps/oxos_loader/Makefile copies it to the build folder as oxos_image.bin).
alignas(4) constexpr uint8_t OXOS_IMAGE[] = {
#embed "oxos_image.bin"
};

constexpr char XODK_DASH[] = "C:\\OXOS\\apps\\xodk_dash.xbe"; // started when OXOS runs already
constexpr uint32_t OXOS_VERSION_ORDINAL = 445;                 // export 445 oxos_version_text: only an OXOS kernel has it

// The splash frame, as the kernel's (boot_splash/splash.cpp, graphics/screen.cpp): 640x480 X8R8G8B8, the scene after its 20-byte "XKSPLASH" header.
constexpr uint32_t SPLASH_WIDTH = 640, SPLASH_HEIGHT = 480, SPLASH_PITCH = SPLASH_WIDTH * 4, SPLASH_BYTES = SPLASH_PITCH * SPLASH_HEIGHT;
constexpr uint32_t SPLASH_HEADER = 20;
constexpr uint32_t SCREEN_FORMAT = 0x1E;
constexpr uint8_t SMC_ADDRESS = 0x20, SMC_AV_PACK = 0x04; // the SMC's AV pack register (7: none)
constexpr uintptr_t NV2A = 0xFD000000;                       // the GPU's registers

// The picture on screen for OXOS to continue from: its frame, and the mode word and CR25 timing bits of the mode set that shows it (spec 54 §4 step 2).
struct SPLASH {
    uint32_t Physical; // 0: none shown
    uint32_t Mode;
    uint8_t Cr25;
};

// A problem: a text screen (XODK's ui::Screen in OXOS's look, opened now) says what, with the file, until A or B; then the dashboard starts. Its text
// is shown as written, in the tall font, where OXOS's other screens are in capitals.
[[noreturn]] void Fail(const char *line, const std::string &detail) {
    namespace ui = xodk::ui;
    namespace gamepad = xodk::input::gamepad;
    ui::Theme theme = oxos_theme::Make();
    theme.font = ui::Font::MODERN_DOS_8X16;
    if (ui::Open(theme)) {
        ui::Screen screen("OXOS LOADER " OXOS_LOADER_VERSION);
        screen.SetTextAsWritten(true);
        screen.Print("%s\n%s\n\nA: back to the dashboard\n", line, detail.c_str());
        static_cast<void>(screen.WaitForButton({gamepad::Button::A, gamepad::Button::B}));
    }
    xodk::title::LaunchDashboard(xodk::title::DashboardPage::MAIN); // stops what the screen started
}

// OXOS's boot mode word for this console (shared/boot_display): its AV pack, its video standard, and for the HDTV pack the user's video flags.
uint32_t ReadBootModeWord() {
    ULONG avPack = 7, type, length, region = 0x00400100;
    if (HalReadSMBusValue(SMC_ADDRESS, SMC_AV_PACK, FALSE, &avPack) < 0)
        avPack = 7;
    static_cast<void>(ExQueryNonVolatileSetting(0x103, &type, &region, sizeof(region), &length));
    return oxos::boot_display::BootModeWord(avPack, (region >> 8) & 0xFF, [] {
        ULONG flags = 0, type, length;
        if (ExQueryNonVolatileSetting(8, &type, &flags, sizeof(flags), &length) < 0 || length != sizeof(flags))
            flags = 0;
        return static_cast<uint32_t>(flags);
    });
}

// CR25's timing bits as the last mode set left them (the kernel keeps them with the mode word, hardware/video/video.cpp); the extended CRTC registers
// unlocked for the read and locked again as they were.
uint8_t ReadCr25TimingBits() {
    auto regs = reinterpret_cast<volatile uint8_t *>(NV2A);
    regs[0x6013D4] = 0x1F;
    uint8_t lock = regs[0x6013D5];
    regs[0x6013D5] = 0x57;
    regs[0x6013D4] = 0x25;
    uint8_t bits = regs[0x6013D5] & 0x1F;
    regs[0x6013D4] = 0x1F;
    regs[0x6013D5] = lock ? 0x57 : 0x99;
    return bits;
}

// The image's own splash picture (its scene's end picture, drawn by the kernel's renderer, shared/graphics) shown as OXOS shows its splash
// (graphics/screen.cpp ShowScreen: OXOS's boot mode word, X8R8G8B8, the screen on). OXOS adds only its X and B hint. Nothing when the image has no scene or
// memory is short: the screen stays as it is and OXOS starts on its own.
SPLASH ShowSplash(const handover::IMAGE &image) {
    namespace renderer = oxos::graphics::vector_renderer;
    if (image.SplashSize <= SPLASH_HEADER)
        return {};
    const uint8_t *scene = image.Data + image.SplashOffset + SPLASH_HEADER;
    unsigned sceneBytes = image.SplashSize - SPLASH_HEADER, scratchBytes;
    if (renderer::Check(scene, sceneBytes, &scratchBytes))
        return {};
    std::vector<uint32_t> scratch((scratchBytes + 3) / 4), picture(SPLASH_WIDTH * SPLASH_HEIGHT);
    renderer::Render(scene, sceneBytes, renderer::END, reinterpret_cast<unsigned *>(picture.data()), scratch.data());
    // Write-combined, as the kernel's frame: drawn into ordinary memory first, then copied in one go.
    auto frame = static_cast<uint32_t *>(MmAllocateContiguousMemoryEx(SPLASH_BYTES, handover::STAGE_LOW, handover::STAGE_HIGH, 0,
                                                                       PAGE_READWRITE | PAGE_WRITECOMBINE));
    if (!frame)
        return {};
    std::memcpy(frame, picture.data(), SPLASH_BYTES);
    SPLASH shown = {MmGetPhysicalAddress(frame), ReadBootModeWord(), 0};
    AvSetDisplayMode(reinterpret_cast<PVOID>(NV2A), 0, shown.Mode, SCREEN_FORMAT, SPLASH_PITCH, shown.Physical);
    AvSendTVEncoderOption(reinterpret_cast<PVOID>(NV2A), 9, 0, nullptr);
    shown.Cr25 = ReadCr25TimingBits();
    return shown;
}

// The console to the staged kernel, the splash still on screen. Interrupts off, then every bus master that writes into memory is stopped
// (shared/kernel_handover/bus_masters.h; their registers at 0xFEC00000-0xFEFFFFFF mapped at their own addresses, a 4 MB uncached page through the page
// directory's self-map) and the trampoline takes over. Does not return.
[[noreturn]] void HandOver(uint32_t stagePhysical) {
    __asm__ volatile("cli");
    ((volatile uint32_t *)0xC0300000)[0xFEC00000 >> 22] = 0xFEC00000 | 0x9B;
    __asm__ volatile("movl %%cr3, %%eax\n\tmovl %%eax, %%cr3" ::: "eax", "memory");
    handover::StopBusMasters([](uint32_t microSeconds) {
        KeStallExecutionProcessor(microSeconds);
    });
    handover::EnterTrampoline(stagePhysical);
}

} // namespace

int main() {
    if (xodk::console::system::FindKernelExport(OXOS_VERSION_ORDINAL)) {
        static_cast<void>(xodk::title::LaunchTitle(XODK_DASH, nullptr));
        Fail("XODK Dash didn't start", XODK_DASH);
    }
    handover::IMAGE image;
    if (handover::ReadImage(OXOS_IMAGE, sizeof(OXOS_IMAGE), image) != handover::Problem::NONE)
        Fail("Not an OXOS BIOS image", "The one built into this XBE");
    SPLASH splash = ShowSplash(image);

    // The staging memory, above 16 MB and physically contiguous, as the kernel in flash takes it.
    uint32_t stageBytes = handover::GetStageSize(image);
    auto stage = static_cast<uint8_t *>(MmAllocateContiguousMemoryEx(stageBytes, handover::STAGE_LOW, handover::STAGE_HIGH, 0, PAGE_READWRITE));
    if (!stage)
        Fail("Not enough memory", "");
    uint32_t stagePhysical = MmGetPhysicalAddress(stage);
    auto trampolineSize = static_cast<uint32_t>(OxosHandoverTrampolineEnd - OxosHandoverTrampolineStart);
    if (handover::StageImage(image, stage, stagePhysical, OxosHandoverTrampolineStart, trampolineSize) != handover::Problem::NONE)
        Fail("OXOS image damaged", "Its kernel doesn't unpack");

    // The record: the kernel takes the place of a kernel in flash (Kernel From Disk, the boot record) and checks X and B itself; OXOS never starts the stock
    // dashboard (a softmod's exploit in it would run under OXOS); the power-on was a plain one; the splash on screen and its mode, for it to continue from; for
    // its log, the loader and this kernel's version.
    handover::RECORD &record = handover::GetStagedRecord(stage);
    record.Flags = handover::RECORD_LOADER | handover::RECORD_STARTED_BY_LOADER;
    record.BootFlags = 0;
    if (splash.Physical && !handover::CopiesWriteInto(stage, splash.Physical, SPLASH_BYTES)) {
        record.ScreenPhysical = splash.Physical;
        record.ScreenBytes = SPLASH_BYTES;
        record.DisplayMode = splash.Mode;
        record.DisplayCr25 = splash.Cr25;
    }
    std::string from = "loader on " + xodk::console::system::FormatKernelVersion(xodk::console::system::GetKernelVersion());
    std::strncpy(record.FlashedVersion, from.c_str(), sizeof(record.FlashedVersion) - 1);
    HandOver(stagePhysical);
}
