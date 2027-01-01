// The kernel settings module (spec/oxos_internal/43): OXOS's own options from C:\OXOS\oxos_settings.ini, read with the shared ini reader
// (shared/ini_file/settings_ini.cpp): the switches the kernel reads at a cold boot and keeps, the boot video's (spec/oxos_internal/38 §2) and the toasts'
// (spec/oxos_internal/36 §2), the kernel version titles read ([compatibility], spec/oxos_internal/56) and [kernel_from_disk] (spec/oxos_internal/54 §2).
#include "modules.h"
#include <diagnostics/diagnostics.h>
#include <ini_file/settings_ini.h>
#include <io/io.h>
#include <memory/memory.h>
#include <titles/titles.h>
#include <toasts/toasts.h>

namespace xk::modules {

namespace {

constexpr char SETTINGS_FILE[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\oxos_settings.ini";
// The Boot Manager's "Boot once" (spec/oxos_internal/54 §12.2): read and deleted at the cold boot it is for.
constexpr char BOOT_ONCE_FILE[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_boot_once.txt";
constexpr ULONG MAX_SETTINGS_FILE = 0x10000;
constexpr ULONG POOL_TAG = 'sSeX';

} // namespace

ULONG ReadColdBootSwitches() {
    ULONG got;
    NTSTATUS status;
    char *text = titles::ReadOXOSFile(SETTINGS_FILE, MAX_SETTINGS_FILE, POOL_TAG, &got, &status);
    if (!text) {
        XK_SERIAL("settings: oxos_settings.ini not read (%#lx)\n", status);
        return XK_LAUNCH_DVD_AT_BOOT | XK_FORCE_480P; // the defaults: a disc in the tray starts (spec/oxos_internal/36 §2), 480i runs as 480p
    }
    BOOT_VIDEO_SETTINGS settings;
    uint32_t errors;
    oxos::ini_file::ReadBootVideoSettings(text, got, &settings, &errors);
    bool toasts = oxos::ini_file::ReadToastsEnabled(text, got), videoMode = oxos::ini_file::ReadShowVideoMode(text, got);
    bool exfatAsFatx = oxos::ini_file::ReadShowExfatAsFatx(text, got), launchDvd = oxos::ini_file::ReadLaunchDvdAtBoot(text, got);
    bool allowBroken = oxos::ini_file::ReadAllowBrokenXbe(text, got), skipDiskCheck = oxos::ini_file::ReadSkipDiskCheck(text, got);
    // Where toasts show and their colours (spec/oxos_internal/36 §2.2): over what the kernel starts a cold boot with, straight into its variable.
    oxos::ini_file::TOAST_LOOK_SETTINGS look = {(uint32_t)toasts::ToastLook.Place, toasts::ToastLook.TextColor, toasts::ToastLook.BackgroundColor,
                                                toasts::ToastLook.FrameColor};
    oxos::ini_file::ReadToastLook(text, got, &look);
    toasts::ToastLook = {(OXOS_TOAST_PLACE)look.Place, look.TextColor, look.BackgroundColor, look.BorderColor};
    bool force480p = oxos::ini_file::ReadForce480p(text, got);
    uint32_t upscale = oxos::ini_file::ReadUpscale480p(text, got);
    ExFreePool(text);
    if (errors)
        XK_SERIAL("settings: oxos_settings.ini: %u lines not understood\n", errors);
    XK_SERIAL("settings: oxos_settings.ini (%lu bytes): boot video %s, always %s; toasts %s, video mode %s; exFAT shown as %s; disc at boot %s; "
              "broken XBE %s; disk check %s\n",
              got, settings.Enabled ? "on" : "off", settings.Always ? "yes" : "no", toasts ? "on" : "off", videoMode ? "on" : "off",
              exfatAsFatx ? "FATX" : "exFAT", launchDvd ? "yes" : "no", allowBroken ? "allowed" : "refused", skipDiskCheck ? "skipped" : "on");
    XK_SERIAL("settings: 480i forced to 480p: %s\n", force480p ? "yes" : "no");
    XK_SERIAL("settings: 480p shown as 720p: %u\n", upscale);
    XK_SERIAL("settings: toasts at place %u, text %06x, background %06x, frame %06x\n", look.Place, look.TextColor, look.BackgroundColor,
              look.BorderColor);
    ULONG switches = (toasts ? 0 : XK_TOASTS_OFF) | (videoMode ? 0 : XK_VIDEO_MODE_TOAST_OFF) | (exfatAsFatx ? XK_EXFAT_AS_FATX : 0) |
                     (launchDvd ? XK_LAUNCH_DVD_AT_BOOT : 0) | (allowBroken ? XK_ALLOW_BROKEN_XBE : 0) | (skipDiskCheck ? XK_SKIP_DISK_CHECK : 0) |
                     (force480p ? XK_FORCE_480P : 0) | upscale << XK_UPSCALE_480P_SHIFT;
    if (settings.Enabled)
        switches |= XK_BOOT_VIDEO_ENABLED | (settings.Always ? XK_BOOT_VIDEO_ALWAYS : 0);
    return switches;
}

void ApplyReportedKernelVersion() {
    ULONG got;
    NTSTATUS status;
    char *text = titles::ReadOXOSFile(SETTINGS_FILE, MAX_SETTINGS_FILE, POOL_TAG, &got, &status);
    if (!text)
        return;
    KERNEL_VERSION_NUMBERS version;
    KERNEL_VERSION_SETTING setting = oxos::ini_file::ReadReportedKernelVersion(text, got, &version);
    ExFreePool(text);
    if (setting == KERNEL_VERSION_SETTING::READ)
        XboxKrnlVersion = {version.Major, version.Minor, version.Build, version.Qfe};
    else if (setting == KERNEL_VERSION_SETTING::NOT_UNDERSTOOD)
        XK_SERIAL("settings: reported_kernel_version not understood: the kernel's own version kept\n");
    XK_SERIAL("settings: reported kernel version %u.%u.%u.%u\n", XboxKrnlVersion.Major, XboxKrnlVersion.Minor, XboxKrnlVersion.Build, XboxKrnlVersion.Qfe);
}

void ReadKernelFromDiskSettings(KERNEL_FROM_DISK_SETTINGS *Settings) {
    memset(Settings, 0, sizeof(*Settings));
    ULONG got;
    NTSTATUS status;
    char *text = titles::ReadOXOSFile(SETTINGS_FILE, MAX_SETTINGS_FILE, POOL_TAG, &got, &status);
    if (text) {
        oxos::ini_file::ReadKernelFromDiskSettings(text, got, Settings);
        ExFreePool(text);
    }
    // Boot once: the file goes first, so a kernel that hangs is not booted again at the next power-on.
    char *once = titles::ReadOXOSFile(BOOT_ONCE_FILE, 0x400, POOL_TAG, &got, &status);
    if (once) {
        NTSTATUS deleted = io::DeleteFile(BOOT_ONCE_FILE);
        if (NT_SUCCESS(deleted))
            oxos::ini_file::ReadBootOnce(once, got, Settings);
        else
            XK_SERIAL("settings: oxos_boot_once.txt not deleted (%#lx): not used\n", deleted);
        ExFreePool(once);
    }
    XK_SERIAL("settings: kernel from disk %s%s, file %s\n", Settings->Enabled ? "on" : "off", Settings->BootOnce ? " (boot once)" : "",
              Settings->File[0] ? Settings->File : "(none)");
}

} // namespace xk::modules
