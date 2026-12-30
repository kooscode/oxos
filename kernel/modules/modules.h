// The kernel modules' own functions (spec/oxos_internal/43), which kernel_modules.cpp puts in the table the kernel calls (kernel_modules/kernel_modules.h
// says what each does). The extension loader's is extensions::LoadListedExtensions (extension_loader.cpp).
#pragma once
#include <io/io.h>
#include <kernel_modules/kernel_modules.h>

namespace xk::modules {

// kernel_settings.cpp
ULONG ReadColdBootSwitches();
void ApplyReportedKernelVersion();
// launch_redirect.cpp
bool FindLaunchRedirect(PCSZ Path, char *Target, ULONG TargetSize);
// dashboard_resolver.cpp
bool LoadListedDashboard(bool OnlyCheck);
// sound_recovery.cpp
bool CheckSoundAtQuickReboot();
bool RestoreSoundRecoveryLaunch();
void ReadKernelFromDiskSettings(KERNEL_FROM_DISK_SETTINGS *Settings);
// boot_info.cpp
void WriteBootInfo(const char *Flash, const char *Booted);
// disk_transfer_mode.cpp
void SetDiskTransferMode();
// disk_formatter.cpp
NTSTATUS FormatDisk(ULONGLONG DiskSectors, const DISK_FORMAT_FILE *File, const DISK_FORMAT_IO *Io, PUCHAR Scratch);
ULONG FindStatusError(ULONG Status, ULONG *First, ULONG *Last); // status_errors.cpp
// disk_check.cpp
NTSTATUS CheckDisk(PCSZ Volume, ULONG Options, ::OXOS_DISK_CHECK_REPORT *Report);
// title_patcher.cpp
void BuildTitlePatches(ULONG TitleId, ULONG Version, const titles::XBE_SECTION_HEADER *Sections, ULONG Count, PUCHAR *Records, ULONG *Size);

} // namespace xk::modules

// udf.cpp, in the file systems' namespace
namespace xk::filesystems {

NTSTATUS UdfMountVolume(PDEVICE_OBJECT TargetDevice);
extern DRIVER_OBJECT UdfDriverObject;

} // namespace xk::filesystems
