// What the core sources reference outside the files under test: boot-time data from entry.S / interrupt_stubs.S, the serial log, and the HAL and executive
// pieces the tests do not cover. Each stub is the smallest correct behaviour.
#include "host.h"

#include <cstdarg>
#include <cstddef>
#include <cstdio>

#include <arch/arch.h>
#include <core/core.h>
#include <runtime/runtime.h>
#include <runtime/types.h>
#include <boot_splash/boot_splash.h>
#include <hardware/usb/pad_reports.h>
#include <toasts/toasts.h>
#include <extensions/extensions.h>
#include <io/io.h>
#include <hardware/chipset/chipset.h>
#include <hardware/video/video.h>
#include <extensions/extension_state.h>
#include <filesystems/filesystems.h>
#include <kernel_modules/kernel_modules.h>

using namespace xk; // the kernel's subsystems as storage::, core::, ...

// entry.S / interrupt_stubs.S
extern "C" {
alignas(16) unsigned char KiBootStack[KI_BOOT_STACK_SIZE];
void *KiTrapStubs[32];
void *KiIrqStubs[16];
void KiIgnoreInterrupt() {
    // The harness raises only the interrupts it models.
}

void KiDoubleFaultTask() {
    // No task switches on the host.
}

void KiNmiTask() {
    // No task switches on the host.
}

void KiTrap45() {
    // Debug service (int 2Dh): not raised in host tests.
}
}

// hardware/chipset/init.cpp (not built for the host): the console's hardware flags and revisions, which a test sets as it needs them.
XBOX_HARDWARE_INFO XboxHardwareInfo;

// hardware/chipset/serial.cpp: the kernel log goes to the harness (shown for failing tests, or with OXOS_TEST_LOG=1).
namespace xk::hardware::chipset {

volatile BOOLEAN SerialPresent = TRUE;

void InitSerial() {
    // Nothing to set up: WriteSerial hands the text to the harness.
}

void WriteSerial(const char *Text, ULONG Length) {
    HostLogWrite(Text, Length);
}

// The power-off sequence (kernel/src/hardware/chipset/smbus.cpp is not built for the host): never under way, so the file system holds no request.
bool IsPoweringOff() {
    return false;
}

} // namespace xk::hardware::chipset

// The DVD drive (kernel/src/hardware/ide/dvd_drive.cpp is not built for the host): none, and no disc change, for the I/O manager's mount step.
namespace xk::hardware::ide {
PDEVICE_OBJECT DvdDeviceObject;
volatile bool DvdMediaChanged;
} // namespace xk::hardware::ide

// diagnostics/: the start-up marks and last words (CMOS records) are not under test here; the debug log goes to the harness's log.
// The debug port's image list (debugger/debug_port.cpp): no kernel modules mapped and no extension loaded in host tests.
// The kernel modules for the host tests: nothing is mapped at a launch; the on-demand loads of RtlNtStatusToDosError and of a disc's mount get a table that
// holds the status lookup (kernel/modules/status_errors.cpp, built into the tests) and a UDF mount that answers what a test says, and they are counted.
namespace xk::modules {
ULONG FindStatusError(ULONG Status, ULONG *First, ULONG *Last);
}
namespace host {
unsigned long KernelModuleLoads; // times LoadKernelModules mapped the modules
unsigned long KernelModuleUsers; // users that have them mapped now: every load must be paired with an unload
bool KernelModulesMissing;       // LoadKernelModules fails (no cache file)
NTSTATUS UDFMountStatus;         // what the UDF module's mount answers (kernel/modules/udf.cpp is not built for the host)
} // namespace host
namespace xk::kernel_modules {
const XK_KERNEL_MODULES *Modules;
bool LoadLackedMemory;
bool LoadKernelModules() {
    static XK_KERNEL_MODULES table;
    if (host::KernelModulesMissing)
        return false;
    table.FindStatusError = xk::modules::FindStatusError;
    table.MountUDFVolume = [](PDEVICE_OBJECT) {
        return host::UDFMountStatus;
    };
    Modules = &table;
    host::KernelModuleLoads++;
    host::KernelModuleUsers++;
    return true;
}
void UnloadKernelModules() {
    if (!--host::KernelModuleUsers)
        Modules = nullptr;
}
} // namespace xk::kernel_modules

namespace xk::extensions {
XK_EXTENSIONS_STATE *LoadedExtensions;
} // namespace xk::extensions

// The mode shown in place of the title's (hardware/video/video.cpp), for the video mode toast's text: test_toasts.cpp sets it; 0 = the title's own.
ULONG ShownMode, SetMode;
ULONG xk::hardware::video::GetOutputMode() {
    return ShownMode ? ShownMode : SetMode;
}

// The debug port's display question (hardware/video/video.cpp): no mode change in host tests.
namespace xk::hardware::video {
bool IsDisplayModeChanging() {
    return false;
}
} // namespace xk::hardware::video

namespace xk::diagnostics {
void LogLineArgs(const char *Format, va_list Args) {
    char line[256];
    int n = RtlVsnprintf(line, sizeof(line), Format, Args);
    HostLogWrite(line, n < 0 ? 0 : n >= (int)sizeof(line) ? sizeof(line) - 1 : (size_t)n);
}

void LogLine(const char *Format, ...) {
    va_list args;
    va_start(args, Format);
    LogLineArgs(Format, args);
    va_end(args);
}

// The hang dump's capture (interrupts.cpp): not under test; nothing is captured, and printing goes to the harness's log.
void StartLogCapture(char *, ULONG) {
    // Not under test.
}

ULONG StopLogCapture() {
    return 0;
}

void PrintLogText(const char *Text, ULONG Length) {
    HostLogWrite(Text, Length);
}

volatile BOOLEAN BootMarksOn;

// A test's routine, called with each start-up mark's label: it runs the test's code at that point of a kernel call (a commit between its page count and its
// first page, to play another thread that takes memory there).
void (*HostBootMarkHook)(const char *label);

void BootMark(const char *label) {
    if (HostBootMarkHook)
        HostBootMarkHook(label);
}

void BootMarkWatchdog(ULONG, UCHAR) {
    // Not under test.
}

void SaveBugCheckLastWords(ULONG, ULONG, ULONG) {
    // Not under test.
}

void SaveExceptionLastWords(ULONG, ULONG) {
    // Not under test.
}
} // namespace xk::diagnostics

// filesystems/xdvdfs.cpp: no DVD drive in host tests, so no disc it recognises.
namespace xk::filesystems {
NTSTATUS XdvdfsMountVolume(PDEVICE_OBJECT) {
    return STATUS_UNRECOGNIZED_VOLUME;
}
} // namespace xk::filesystems

// hardware/usb/pad_reports.cpp: no USB host controllers on the host.
void xk::hardware::usb::ReadPadReports(ULONG) {
}

void xk::hardware::usb::CheckPadLastResort() {
}

// toasts/toast_overlay.cpp: no GPU on the host (the queue, toast_queue.cpp, is tested).
void xk::toasts::HideToast() {
}

// extensions/extension_runtime.cpp: every call is extension 0's (tests/unit/test_toasts.cpp reads the toasts' owner).
ULONG xk::extensions::FindExtensionAt(PVOID) {
    return 0;
}

// boot_splash/splash.cpp: no splash copy in host tests (no page holds one).
bool xk::boot_splash::IsSplashPage(ULONG) {
    return false;
}

// titles/title_netboot.cpp: no network-delivered title in host tests (no page holds one).
namespace xk::titles {
bool IsNetbootTitlePage(ULONG) {
    return false;
}
} // namespace xk::titles
