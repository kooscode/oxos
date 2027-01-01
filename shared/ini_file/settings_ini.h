// C:\OXOS\oxos_settings.ini, the kernel's own options (spec/oxos_internal/19, 38 §1, 39): the parser. It makes no kernel calls, so the host unit tests run
// it unchanged (tests/unit/test_settings_ini.cpp), and the boot video player (apps/oxos_boot_video) reads the file with it too.
//
//   [dashboard]
//   dashboard_1 = C:\evoxdash.xbe     the dashboards to start, tried in order (dashboard_1 to dashboard_8); then C:\xboxdash.xbe
//   dashboard_2 = C:\Dashboard\default.xbe
//
//   [boot_video]
//   boot_video_enabled = yes          yes: a boot video plays; no or missing: none
//   boot_video_file = intro.mpg       a file in C:\OXOS\boot_videos\, or a full path; quotes around it are allowed
//   boot_video_always = no            yes: after every reboot that starts the dashboard or the disc; no or missing: after a cold boot only
//
//   [toasts]
//   enabled = no                      no: no toasts over titles (spec/oxos_internal/36); yes or missing: toasts on
//   show_video_mode = no              no: no toast when a title changes the video mode; yes or missing: one (spec/oxos_internal/36 §2)
//   toast_location = TopRight         TopLeft, TopRight, BottomLeft, BottomRight, TopCenter or BottomCenter (missing: BottomCenter; §2.2)
//   text_color = 255,255,255          the text's, the box's (bg_color) and its frame's (border_color) colour: red, green, blue from 0 to 255
//   bg_color = 0,0,0
//   border_color = 139,227,31
//
//   [compatibility]
//   show_exfat_as_fatx = yes          yes: an exFAT disk names its file system "FATX" to titles; no or missing: "exFAT" (spec/oxos_internal/05 §3.1)
//   reported_kernel_version = 1.0.9000.0   the kernel version titles read (XboxKrnlVersion); missing or not understood: 1.0.9000.0 (spec/oxos_internal/56)
//
//   [kernel_from_disk]
//   kernel_from_disk_enabled = yes    yes: the kernel in flash boots the OXOS image below (spec/oxos_internal/54); no or missing: it boots itself
//   kernel_from_disk_file = C:\OXOS\bios\bios_v0.6.7_256k.bin   the image: a full path with its drive letter, as a dashboard's; quotes allowed
#pragma once
#include <stddef.h>
#include <stdint.h>

#include <ini_file/launch_redirect_ini.h>

// The dashboards [dashboard] may list: dashboard_1 to dashboard_8.
constexpr uint32_t INI_MAX_DASHBOARDS = 8;

// The longest boot_video_file kept, without its terminating zero; a longer one is taken as missing.
constexpr uint32_t BOOT_VIDEO_MAX_FILE = 259;

// The [boot_video] section.
struct BOOT_VIDEO_SETTINGS {
    bool Enabled;                     // boot_video_enabled = yes
    bool Always;                      // boot_video_always = yes
    char File[BOOT_VIDEO_MAX_FILE + 1];  // boot_video_file without quotes; empty when it is missing or too long
};

// The [kernel_from_disk] section (spec/oxos_internal/54 §2).
struct KERNEL_FROM_DISK_SETTINGS {
    bool Enabled;                       // kernel_from_disk_enabled = yes
    char File[INI_REDIRECT_MAX_PATH + 1]; // kernel_from_disk_file as written, without quotes (C:\OXOS\bios\...); empty when missing or unusable
    char Path[INI_REDIRECT_MAX_PATH + 1]; // the same as a device path (\Device\Harddisk0\Partition2\OXOS\bios\...); empty with File
    bool BootOnce;                        // C:\OXOS\cache\oxos_boot_once.txt chose this boot's kernel (ReadBootOnce)
};

// The kernel version [compatibility]'s reported_kernel_version gives (spec/oxos_internal/56), in the order of the kernel's XboxKrnlVersion.
struct KERNEL_VERSION_NUMBERS {
    uint16_t Major; // the first number
    uint16_t Minor; // the second
    uint16_t Build; // the third: the build number titles and launchers compare
    uint16_t Qfe;   // the fourth
};

// What reported_kernel_version says.
enum class KERNEL_VERSION_SETTING {
    MISSING,        // no reported_kernel_version in [compatibility]: the kernel's own version stays
    READ,           // four numbers, read into the caller's KERNEL_VERSION_NUMBERS
    NOT_UNDERSTOOD, // a value that is not four numbers from 0 to 65535 separated by dots: the kernel's own version stays
};

// What [compatibility]'s master_udma says (spec/oxos_internal/57 §3).
enum class UDMA_MODE_SETTING {
    MISSING,        // no master_udma in [compatibility]: UDMA 2, the stock mode
    READ,           // a mode from 2 to 6, in the caller's *Mode
    NOT_UNDERSTOOD, // anything else: UDMA 2
};

namespace oxos::ini_file {

// [dashboard]'s dashboard_<Number> (1 to INI_MAX_DASHBOARDS) as a device path in Path (its drive letter as the launch redirect file's, spec/oxos_internal/33
// §1; quotes around it are allowed); false when the file has none, or its path names no drive OXOS knows. A key given twice: the last one counts.
bool FindDashboard(const char *Text, uint32_t Length, uint32_t Number, char (&Path)[INI_REDIRECT_MAX_PATH + 1]);

// Reads [boot_video] from the file's text into *Settings: off and empty unless the file says otherwise ("yes" in any case turns a switch on; a key given twice,
// the last one counts). Errors counts the lines that could not be read, in the whole file.
void ReadBootVideoSettings(const char *Text, uint32_t Length, BOOT_VIDEO_SETTINGS *Settings, uint32_t *Errors);

// [toasts]'s enabled (spec/oxos_internal/36 §2): true unless the file says "enabled = no" (any case; a key given twice, the last one counts).
bool ReadToastsEnabled(const char *Text, uint32_t Length);

// [toasts]'s show_video_mode (spec/oxos_internal/36 §2): true unless the file says "show_video_mode = no", as ReadToastsEnabled.
bool ReadShowVideoMode(const char *Text, uint32_t Length);

// Where toasts show and their three colours (spec/oxos_internal/36 §2.2).
struct TOAST_LOOK_SETTINGS {
    uint32_t Place;                                   // toast_location: the row (top 0, bottom 2) times three plus the column (left 0, centre 1, right 2)
    uint32_t TextColor, BackgroundColor, BorderColor; // text_color, bg_color, border_color as 0xRRGGBB
};

// [toasts]'s toast_location (TopLeft, TopRight, BottomLeft, BottomRight, TopCenter or BottomCenter, any case) and text_color, bg_color and border_color
// (three numbers from 0 to 255 with commas between them: red, green, blue; "255,255,255" is white) into *Look, which the caller has filled with the
// defaults: a key that is missing or not understood has its default. Quotes around a value are allowed; a key given twice, the last one counts.
void ReadToastLook(const char *Text, uint32_t Length, TOAST_LOOK_SETTINGS *Look);

// [compatibility]'s show_exfat_as_fatx (spec/oxos_internal/05 §3.1): false unless the file says "show_exfat_as_fatx = yes" (any case; the last one counts).
bool ReadShowExfatAsFatx(const char *Text, uint32_t Length);

// [compatibility]'s launch_dvd_at_boot (spec/oxos_internal/36 §2): true unless the file says "launch_dvd_at_boot = no": a disc in the tray at power-on
// starts before the dashboard (user, 2026-12-18).
bool ReadLaunchDvdAtBoot(const char *Text, uint32_t Length);

// [compatibility]'s allow_broken_xbe (spec/stock/05 §7): false unless the file says "allow_broken_xbe = yes": a title file that ends before the data its
// headers name (an upload that was interrupted) is started only then, with zeros where its data is missing (user, 2026-12-11).
bool ReadAllowBrokenXbe(const char *Text, uint32_t Length);

// [compatibility]'s skip_disk_check (spec/oxos_internal/61 §4c): false unless the file says "skip_disk_check = yes": the disk check's app is then not
// started at a power-on that finds the exFAT disk was in use as the power went (user, 2026-12-14: a reset xemu leaves its disk so almost every time).
bool ReadSkipDiskCheck(const char *Text, uint32_t Length);

// [compatibility]'s force_480p: true when it is on (yes, true, on or 1) or missing.
bool ReadForce480p(const char *Text, uint32_t Length);

// [compatibility]'s upscale_480p_to_720p: 0 off (missing, "no" or not understood), 1 "normal" (4:3, side bars), and over the full width 2 "wide-bilinear",
// 3 "wide-nn", 4 "wide-sharp" (the kernel's UPSCALE_...). Quotes allowed; the last one counts.
uint32_t ReadUpscale480p(const char *Text, uint32_t Length);

// [compatibility]'s reported_kernel_version (spec/oxos_internal/56): four numbers from 0 to 65535 separated by dots ("1.0.9000.0", quotes allowed) in
// *Version (written only with READ). A key given twice, the last one counts.
KERNEL_VERSION_SETTING ReadReportedKernelVersion(const char *Text, uint32_t Length, KERNEL_VERSION_NUMBERS *Version);

// [compatibility]'s master_udma (spec/oxos_internal/57 §3), the hard disk's UDMA mode: one number from 2 to 6 (quotes allowed) in *Mode (written only with
// READ). A key given twice, the last one counts.
UDMA_MODE_SETTING ReadMasterUdma(const char *Text, uint32_t Length, uint32_t *Mode);

// Reads [kernel_from_disk] (spec/oxos_internal/54 §2) into *Settings: off and empty unless the file says otherwise. kernel_from_disk_file must name a drive
// OXOS knows (as a dashboard's path); a key given twice, the last one counts.
void ReadKernelFromDiskSettings(const char *Text, uint32_t Length, KERNEL_FROM_DISK_SETTINGS *Settings);

// C:\OXOS\cache\oxos_boot_once.txt's text (the Boot Manager's "Boot once", spec/oxos_internal/54 §12.2) over *Settings: its first line names the kernel for
// this boot only, an image's path (Kernel From Disk on, with that file) or "flash" (off). A path naming no drive OXOS knows leaves it on with no file.
void ReadBootOnce(const char *Text, uint32_t Length, KERNEL_FROM_DISK_SETTINGS *Settings);

} // namespace oxos::ini_file
