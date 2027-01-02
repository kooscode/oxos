// The kernel modules' image (spec/oxos_internal/43): its entry point gives the kernel the table of the modules' functions. The kernel calls it once per
// launch, when it maps the image (kernel_modules/kernel_module_loader.cpp).
#include <kernel_modules/kernel_modules.h>
#include <extensions/extensions.h>
#include <storage/disk_format.h>
#include "modules.h"

namespace {

const XK_KERNEL_MODULES Table = {
    xk::extensions::LoadListedExtensions,
    xk::extensions::UnloadRunOnceExtensions,
    xk::modules::ReadColdBootSwitches,
    xk::modules::FindLaunchRedirect,
    xk::modules::LoadListedDashboard,
    xk::modules::BuildTitlePatches,
    xk::modules::CheckSoundAtQuickReboot,
    xk::modules::RestoreSoundRecoveryLaunch,
    xk::modules::ReadKernelFromDiskSettings,
    xk::modules::WriteBootInfo,
    xk::modules::ApplyReportedKernelVersion,
    xk::modules::SetDiskTransferMode,
    xk::modules::FormatDisk,
    xk::storage::DeleteAllPartitions,
    xk::modules::FindStatusError,
    xk::modules::CheckDisk,
    xk::filesystems::UdfMountVolume,
    &xk::filesystems::UdfDriverObject,
};

} // namespace

extern "C" const XK_KERNEL_MODULES *XkKernelModulesEntry() {
    return &Table;
}
