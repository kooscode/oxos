// Kernel modules (spec/oxos_internal/43): kernel code that only a launch needs, or few titles, kept out of the resident kernel. The modules
// (kernel/modules/) are linked together into one image at XK_KERNEL_MODULES_BASE against this kernel's addresses (tools/link_kernel_modules.py), appended to
// the kernel image in its boot-only pages (tools/mkbios.py) and written to C:\OXOS\cache\oxos_kernel.cache at every cold boot. At every launch the kernel
// maps the image (from the kernel image at a cold boot, from the cache after a quick reboot), calls the modules through their table, and frees it before the
// title starts (kernel_module_loader.cpp). A title that needs one of them later (a disk format, a DVD-video disc) has it mapped from the cache.
#pragma once
#include <io/io.h>
#include <runtime/types.h>
#include <titles/titles.h>

constexpr ULONG XK_KERNEL_MODULES_BASE = 0xB0000000;   // the image's link address (memory.h's MM_MODULES_WINDOW), mapped only while it has a user
constexpr ULONG XK_KERNEL_MODULES_MAX_BYTES = 0x20000; // its largest size
constexpr ULONG XK_KERNEL_MODULES_MAGIC = 0x4D4B4F58;  // "XOKM"
constexpr ULONG XK_KERNEL_MODULES_HEADER_FIELD = 0x38; // in the kernel's DOS header: the header's RVA (0: none)

// In front of the image, in the kernel image and in the cache file.
struct XK_KERNEL_MODULES_HEADER {
    ULONG Magic;
    ULONG Stamp; // the kernel's PE TimeDateStamp it was linked against
    ULONG Base;  // XK_KERNEL_MODULES_BASE
    ULONG Size;  // bytes of the image after this header (its SizeOfImage)
    ULONG Entry; // the entry point's RVA: XkKernelModulesEntry
};
XK_SIZE(XK_KERNEL_MODULES_HEADER, 20);

// The switches of oxos_settings.ini the kernel reads at a cold boot, as the kernel settings module returns them: the boot video's ([boot_video],
// spec/oxos_internal/38 §2) and the toasts' ([toasts], spec/oxos_internal/36 §2).
constexpr ULONG XK_BOOT_VIDEO_ENABLED = 1; // boot_video_enabled = yes
constexpr ULONG XK_BOOT_VIDEO_ALWAYS = 2;  // boot_video_always = yes (only with boot_video_enabled = yes)
constexpr ULONG XK_TOASTS_OFF = 4;         // [toasts] enabled = no
constexpr ULONG XK_VIDEO_MODE_TOAST_OFF = 8; // [toasts] show_video_mode = no
constexpr ULONG XK_EXFAT_AS_FATX = 16;       // [compatibility] show_exfat_as_fatx = yes (spec/oxos_internal/05 §3.1)
constexpr ULONG XK_LAUNCH_DVD_AT_BOOT = 32;  // [compatibility] launch_dvd_at_boot = yes (spec/oxos_internal/36 §2)
constexpr ULONG XK_ALLOW_BROKEN_XBE = 64;    // [compatibility] allow_broken_xbe = yes (spec/stock/05 §7)
constexpr ULONG XK_SKIP_DISK_CHECK = 128;    // [compatibility] skip_disk_check = yes (spec/oxos_internal/61 §4c)
constexpr ULONG XK_FORCE_480P = 2048;        // [compatibility] force_480p = yes
constexpr ULONG XK_UPSCALE_480P_SHIFT = 8;   // three bits: [compatibility] upscale_480p_to_720p (hardware/video/video.h UPSCALE_...)

struct KERNEL_FROM_DISK_SETTINGS; // shared/ini_file/settings_ini.h
struct OXOS_DISK_CHECK_REPORT;    // oxos_sdk.h
struct DISK_FORMAT_FILE;          // storage/disk_format.h
struct DISK_FORMAT_IO;

// The modules' functions: the table the image's entry point returns.
struct XK_KERNEL_MODULES {
    // extension_loader.cpp: loads the extensions oxos_extensions.ini lists for this launch (spec/oxos_internal/34 §8).
    void (*LoadExtensions)();
    // extension_loader.cpp: frees the images of this launch's run-once extensions, once the title-loaded event is over (spec/oxos_internal/34 §4.3a).
    void (*UnloadRunOnceExtensions)();
    // kernel_settings.cpp: oxos_settings.ini's cold-boot switches, XK_BOOT_VIDEO_*, XK_TOASTS_OFF, XK_VIDEO_MODE_TOAST_OFF and XK_EXFAT_AS_FATX; 0 without
    // the file.
    ULONG (*ReadColdBootSwitches)();
    // launch_redirect.cpp: the target oxos_launch_redirect.ini gives Path (a device path), as a device path in Target (TargetSize bytes); false: none
    // (spec/oxos_internal/33).
    bool (*FindLaunchRedirect)(PCSZ Path, char *Target, ULONG TargetSize);
    // dashboard_resolver.cpp: loads the first of the dashboards oxos_settings.ini's [dashboard] lists that loads; false: none did (spec/oxos_internal/19).
    // After the OXOS Loader with nothing listed (spec/oxos_internal/55 §4): the Boot Manager, then XODK Dash. OnlyCheck: loads nothing, true when one of them
    // is on the disk (§5).
    bool (*LoadListedDashboard)(bool OnlyCheck);
    // title_patcher.cpp: this title's patch records from oxos_title_patches.ini, in pool memory the caller frees (*Records, *Size bytes); none: *Records
    // null (spec/oxos_internal/25 §3).
    void (*BuildTitlePatches)(ULONG TitleId, ULONG Version, const xk::titles::XBE_SECTION_HEADER *Sections, ULONG Count, PUCHAR *Records, ULONG *Size);
    // sound_recovery.cpp (spec/oxos_internal/46 §3), at a quick reboot before the next title is chosen: a frozen codec saves the launch and powers the
    // console off and on (does not return); true when it is frozen again right after such a recovery (no second cycle: the caller shows a toast).
    bool (*CheckSoundAtQuickReboot)();
    // sound_recovery.cpp, at a cold boot: true when it follows a recovery's power cycle, with the saved launch data page and disc images put back: the
    // caller then launches as a quick reboot would have.
    bool (*RestoreSoundRecoveryLaunch)();
    // kernel_settings.cpp, at a cold boot: oxos_settings.ini's [kernel_from_disk] (spec/oxos_internal/54 §2) in *Settings; off without the file.
    void (*ReadKernelFromDiskSettings)(KERNEL_FROM_DISK_SETTINGS *Settings);
    // boot_info.cpp, at a cold boot: C:\OXOS\cache\oxos_boot_info.ini's [flash] and [booted] sections replaced by these lines (each line ending in '\n';
    // null: that section is kept), the rest of the file kept (spec/oxos_internal/54 §5).
    void (*WriteBootInfo)(const char *Flash, const char *Booted);
    // kernel_settings.cpp, at a cold boot: XboxKrnlVersion set to [compatibility]'s reported_kernel_version; unchanged without it (spec/oxos_internal/56).
    void (*ApplyReportedKernelVersion)();
    // disk_transfer_mode.cpp, at a cold boot before the first title: the hard disk and the IDE controller to [compatibility]'s master_udma, after a check
    // read (spec/oxos_internal/57 §4); UDMA 2 stays without it, or when anything fails.
    void (*SetDiskTransferMode)();
    // disk_formatter.cpp, whenever a format is asked for (spec/oxos_internal/30 §3): the disk of DiskSectors sectors formatted as exFAT (a GPT, one volume
    // with its folders and File, when given), every sector through Io; Scratch: DISK_FORMAT_SCRATCH bytes.
    NTSTATUS (*FormatDisk)(ULONGLONG DiskSectors, const DISK_FORMAT_FILE *File, const DISK_FORMAT_IO *Io, PUCHAR Scratch);
    // disk_formatter.cpp: every partition deleted and the blank-disk marker written (storage::DeleteAllPartitions, storage/disk_format.h).
    NTSTATUS (*DeleteAllPartitions)(ULONGLONG DiskSectors, const ULONGLONG *Extra, ULONG ExtraCount, ULONG CountdownSeconds, const DISK_FORMAT_IO *Io,
                                    PUCHAR Scratch);
    // status_errors.cpp, whenever RtlNtStatusToDosError meets a status its own table does not hold: the stock kernel's error for it, and the range of
    // statuses [*First, *Last] that answer holds for (the status alone, or a whole gap of statuses the stock table does not know).
    ULONG (*FindStatusError)(ULONG Status, ULONG *First, ULONG *Last);
    // disk_check.cpp, whenever a check of a hard disk volume is asked for (spec/oxos_internal/61): the FATX volume at Volume
    // ("\Device\Harddisk0\Partition1"), or the whole exFAT disk when Volume is one of its folder partitions, checked and, with
    // OXOS_DISK_CHECK_REPAIR in Options, mended; what it found in *Report.
    NTSTATUS (*CheckDisk)(PCSZ Volume, ULONG Options, ::OXOS_DISK_CHECK_REPORT *Report);
    // udf.cpp, when XDVDFS does not recognise a disc (filesystems/mount.cpp, spec/stock/04d): its UDF volume (a DVD-video's) mounted on TargetDevice. The
    // volume's requests run in the module, so whoever mounted one stays a user of the image until the title ends (spec 43 §3).
    NTSTATUS (*MountUDFVolume)(PDEVICE_OBJECT TargetDevice);
    // udf.cpp: the driver of those volumes, so the launch knows a DVD-video (the "DVD Movie Disc" toast, spec/oxos_internal/36 §2).
    PDRIVER_OBJECT UDFDriver;
};

// The image's entry point (kernel/modules/kernel_modules.cpp): the table.
extern "C" const XK_KERNEL_MODULES *XkKernelModulesEntry();

namespace xk::kernel_modules {

// The modules while they are mapped (from LoadKernelModules to UnloadKernelModules), else null: every caller has a way without them.
extern const XK_KERNEL_MODULES *Modules;
// The last LoadKernelModules that read the cache file failed for want of memory: a later one may succeed. False when there is no cache for this kernel.
extern bool LoadLackedMemory;

// Maps the image at XK_KERNEL_MODULES_BASE for this launch (or, while a title runs, for a disk format, a status lookup or a DVD-video): while the kernel
// image's boot-only pages are there from the kernel image, afterwards from the cache file. False when there is none, or it was linked against another
// kernel: the caller goes on without the modules. Any thread at PASSIVE_LEVEL may call it; threads that have it at the same time share the one mapping, and
// Modules stays valid for each until its own UnloadKernelModules.
bool LoadKernelModules();

// Ends one user's use, after a LoadKernelModules that returned true: the last user out unmaps the image and frees its pages. The launch's is before the
// title starts.
void UnloadKernelModules();

// Cold boot, boot-only: writes the image from the kernel image to C:\OXOS\cache\oxos_kernel.cache (the folder made just before).
void WriteKernelModulesCache();

} // namespace xk::kernel_modules
