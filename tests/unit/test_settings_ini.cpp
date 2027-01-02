// oxos_settings.ini parser (spec/oxos_internal/38 §1, kernel/src/ini_file/settings_ini.cpp).
#include "kernel_test.h"

#include <cstring>
#include <string>
#include <sys/mman.h>

#include <ini_file/settings_ini.h>

using namespace xk; // the kernel's subsystems as storage::, titles::, ...

namespace {

struct Result {
    BOOT_VIDEO_SETTINGS Settings;
    uint32_t Errors;
};

Result Read(const std::string &text) {
    Result result;
    memset(&result.Settings, 0x55, sizeof(result.Settings));
    result.Errors = 99;
    oxos::ini_file::ReadBootVideoSettings(text.data(), (uint32_t)text.size(), &result.Settings, &result.Errors);
    return result;
}

} // namespace

// The boot video section as the spec shows it.
TEST(SettingsIni, BootVideo) {
    Result r = Read("; C:\\OXOS\\oxos_settings.ini\r\n[boot_video]\r\n; on\r\nboot_video_enabled = yes\r\n"
                    "boot_video_file = intro.mpg\r\nboot_video_always = no\r\n");
    EXPECT_TRUE(r.Settings.Enabled);
    EXPECT_FALSE(r.Settings.Always);
    EXPECT_STREQ(r.Settings.File, "intro.mpg");
    EXPECT_EQ(r.Errors, 0u);
}

// What the file does not say is off.
TEST(SettingsIni, Defaults) {
    Result r = Read("");
    EXPECT_FALSE(r.Settings.Enabled);
    EXPECT_FALSE(r.Settings.Always);
    EXPECT_STREQ(r.Settings.File, "");
    r = Read("[dashboard]\norder = C:\\xboxdash.xbe\n");
    EXPECT_FALSE(r.Settings.Enabled);
    EXPECT_EQ(r.Errors, 0u);
}

// Only "yes" turns a switch on.
TEST(SettingsIni, OnlyYes) {
    EXPECT_TRUE(Read("[boot_video]\nboot_video_enabled = YES\n").Settings.Enabled);
    EXPECT_TRUE(Read("[Boot_Video]\nBOOT_VIDEO_ALWAYS=Yes\n").Settings.Always);
    EXPECT_FALSE(Read("[boot_video]\nboot_video_enabled = true\n").Settings.Enabled);
    EXPECT_FALSE(Read("[boot_video]\nboot_video_enabled = yes ; on\n").Settings.Enabled); // a ';' after a value is part of it
    EXPECT_FALSE(Read("[boot_video]\nboot_video_enabled =\n").Settings.Enabled);
}

// Keys outside the section are ignored.
TEST(SettingsIni, KeysOutsideSection) {
    Result r = Read("boot_video_enabled = yes\n[other]\nboot_video_enabled = yes\n[boot_video]\nboot_video_file = a.mpg\n[after]\nboot_video_always = yes\n");
    EXPECT_FALSE(r.Settings.Enabled);
    EXPECT_FALSE(r.Settings.Always);
    EXPECT_STREQ(r.Settings.File, "a.mpg");
}

// The boot video's file name loses its quotes.
TEST(SettingsIni, FileNameQuotes) {
    EXPECT_STREQ(Read("[boot_video]\nboot_video_file = \"my intro.mpg\"\n").Settings.File, "my intro.mpg");
    EXPECT_STREQ(Read("[boot_video]\nboot_video_file = E:\\Videos\\x.mpg\n").Settings.File, "E:\\Videos\\x.mpg");
    EXPECT_STREQ(Read("[boot_video]\nboot_video_file = \"half.mpg\n").Settings.File, "\"half.mpg");
    std::string longest(BOOT_VIDEO_MAX_FILE, 'a');
    EXPECT_STREQ(Read("[boot_video]\nboot_video_file = " + longest + "\n").Settings.File, longest.c_str());
    EXPECT_STREQ(Read("[boot_video]\nboot_video_file = " + longest + "a\n").Settings.File, "");
}

// The kernel reads the file into a buffer of its exact size, with no 0 after it: the file name is copied without reading past the buffer's end (the text is
// put right before a page that cannot be read; a v0.5.8 console stopped there).
TEST(SettingsIni, FileNameAtEnd) {
    const std::string text = "[boot_video]\nboot_video_file = intro.mpg\nboot_video_enabled = yes";
    auto pages = static_cast<char *>(mmap(nullptr, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    ASSERT_NE(pages, MAP_FAILED);
    ASSERT_EQ(mprotect(pages + 4096, 4096, PROT_NONE), 0);
    char *at = pages + 4096 - text.size();
    memcpy(at, text.data(), text.size());
    BOOT_VIDEO_SETTINGS settings;
    uint32_t errors;
    oxos::ini_file::ReadBootVideoSettings(at, (uint32_t)text.size(), &settings, &errors);
    EXPECT_STREQ(settings.File, "intro.mpg");
    EXPECT_TRUE(settings.Enabled);
    munmap(pages, 8192);
}

// The last of two keys counts.
TEST(SettingsIni, LastKeyCounts) {
    Result r = Read("[boot_video]\nboot_video_enabled = yes\nboot_video_enabled = no\n[boot_video]\nboot_video_always = no\nboot_video_always = yes\n");
    EXPECT_FALSE(r.Settings.Enabled);
    EXPECT_TRUE(r.Settings.Always);
}

// Unreadable lines are counted.
TEST(SettingsIni, UnreadableLines) {
    Result r = Read("[boot_video\nnot a key\n[boot_video]\nboot_video_enabled = yes\n= value\n");
    EXPECT_TRUE(r.Settings.Enabled);
    EXPECT_EQ(r.Errors, 3u);
}

namespace {

std::string Dashboard(const std::string &text, uint32_t number) {
    char path[INI_REDIRECT_MAX_PATH + 1];
    return oxos::ini_file::FindDashboard(text.data(), (uint32_t)text.size(), number, path) ? path : "(none)";
}

} // namespace

// Dashboards as the shipped file lists them.
TEST(SettingsIni, Dashboards) {
    std::string text = "; C:\\OXOS\\oxos_settings.ini\r\n[dashboard]\r\n; the order\r\ndashboard_1 = C:\\evoxdash.xbe\r\ndashboard_2 = E:\\evoxdash.xbe\r\n"
                       "dashboard_3 = C:\\xboxdash.xbe\r\ndashboard_4 = C:\\Dashboard\\default.xbe\r\n[boot_video]\r\nboot_video_enabled = no\r\n";
    EXPECT_EQ(Dashboard(text, 1), "\\Device\\Harddisk0\\Partition2\\evoxdash.xbe");
    EXPECT_EQ(Dashboard(text, 2), "\\Device\\Harddisk0\\Partition1\\evoxdash.xbe");
    EXPECT_EQ(Dashboard(text, 3), "\\Device\\Harddisk0\\Partition2\\xboxdash.xbe");
    EXPECT_EQ(Dashboard(text, 4), "\\Device\\Harddisk0\\Partition2\\Dashboard\\default.xbe");
    EXPECT_EQ(Dashboard(text, 5), "(none)");
}

// Dashboard numbers outside the list give none.
TEST(SettingsIni, DashboardNumbers) {
    std::string text = "[dashboard]\ndashboard_0 = C:\\a.xbe\ndashboard_9 = C:\\b.xbe\ndashboard_10 = C:\\c.xbe\n";
    EXPECT_EQ(Dashboard(text, 0), "(none)");
    EXPECT_EQ(Dashboard(text, 9), "(none)");
    EXPECT_EQ(Dashboard(text, 1), "(none)");
}

// Dashboard keys count only in their section.
TEST(SettingsIni, DashboardSection) {
    std::string text = "dashboard_1 = C:\\top.xbe\n[boot_video]\ndashboard_1 = C:\\video.xbe\n[Dashboard]\nDASHBOARD_2 = \"F:\\Apps\\XBMC\\default.xbe\"\n";
    EXPECT_EQ(Dashboard(text, 1), "(none)");
    EXPECT_EQ(Dashboard(text, 2), "\\Device\\Harddisk0\\Partition6\\Apps\\XBMC\\default.xbe");
}

// Dashboard paths on unknown drives give none.
TEST(SettingsIni, DashboardUnknownDrives) {
    std::string text = "[dashboard]\ndashboard_1 = Q:\\x.xbe\ndashboard_2 =\ndashboard_3 = e:/evoxdash.xbe\ndashboard_3 = C:\\last.xbe\n";
    EXPECT_EQ(Dashboard(text, 1), "(none)");
    EXPECT_EQ(Dashboard(text, 2), "(none)");
    EXPECT_EQ(Dashboard(text, 3), "\\Device\\Harddisk0\\Partition2\\last.xbe");
}

// Toasts are on unless turned off.
TEST(SettingsIni, ToastsSwitch) {
    const std::string off = "[boot_video]\nenabled = no\n[toasts]\nenabled = No\n";
    EXPECT_FALSE(oxos::ini_file::ReadToastsEnabled(off.data(), (uint32_t)off.size()));
    const std::string on = "[toasts]\nenabled = yes\n";
    EXPECT_TRUE(oxos::ini_file::ReadToastsEnabled(on.data(), (uint32_t)on.size()));
    const std::string other = "[boot_video]\nenabled = no\n";
    EXPECT_TRUE(oxos::ini_file::ReadToastsEnabled(other.data(), (uint32_t)other.size())) << "another section's enabled";
    EXPECT_TRUE(oxos::ini_file::ReadToastsEnabled("", 0));
}

// [toasts]'s toast_location and colours (spec/oxos_internal/36 §2.2), read over defaults the caller gives.
static oxos::ini_file::TOAST_LOOK_SETTINGS ReadLook(const std::string &text) {
    oxos::ini_file::TOAST_LOOK_SETTINGS look = {7, 0x112233, 0x445566, 0x778899};
    oxos::ini_file::ReadToastLook(text.data(), (uint32_t)text.size(), &look);
    return look;
}

// Toasts show where the file says.
TEST(SettingsIni, ToastsPlace) {
    EXPECT_EQ(ReadLook("").Place, 7u) << "nothing in the file: the caller's default";
    EXPECT_EQ(ReadLook("[toasts]\nenabled = yes\n").Place, 7u);
    // The six names, in any letter case: the place's row (top 0, bottom 2) times three plus its column (left 0, centre 1, right 2).
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = TopLeft\n").Place, 0u);
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = TopCenter\n").Place, 1u);
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = TopRight\n").Place, 2u);
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = BottomLeft\n").Place, 6u);
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = BottomCenter\n").Place, 7u);
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = BottomRight\n").Place, 8u);
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = topright\n").Place, 2u);
    EXPECT_EQ(ReadLook("[toasts]\nTOAST_LOCATION = \"BOTTOMLEFT\"\n").Place, 6u) << "quotes are allowed";
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = TopLeft\ntoast_location = BottomRight\n").Place, 8u) << "the last one counts";
    // Not one of the six: the default.
    for (const char *wrong : {"Middle", "Top", "Top Left", "TopLeft2", "0", ""})
        EXPECT_EQ(ReadLook(std::string("[toasts]\ntoast_location = TopLeft\ntoast_location = ") + wrong + "\n").Place, 7u) << wrong;
    EXPECT_EQ(ReadLook("[boot_video]\ntoast_location = TopLeft\n").Place, 7u) << "another section's key";
    EXPECT_EQ(ReadLook("[toasts]\ntoast_location = TopLeft\n").TextColor, 0x112233u) << "the colours stay";
}

// Toasts have the colours the file says.
TEST(SettingsIni, ToastsColours) {
    auto look = ReadLook("[toasts]\ntext_color = 255,255,255\nbg_color = 0,0,128\nborder_color = 255, 128 ,0\n");
    EXPECT_EQ(look.TextColor, 0xFFFFFFu) << "255,255,255 is white";
    EXPECT_EQ(look.BackgroundColor, 0x000080u);
    EXPECT_EQ(look.BorderColor, 0xFF8000u) << "red, green, blue; blanks around a number are allowed";
    EXPECT_EQ(look.Place, 7u);
    EXPECT_EQ(ReadLook("[toasts]\nTEXT_COLOR = \"1,2,3\"\n").TextColor, 0x010203u);
    EXPECT_EQ(ReadLook("[toasts]\nbg_color = 0,0,0\n").BackgroundColor, 0u);
    EXPECT_EQ(ReadLook("[toasts]\nbg_color = 9,9,9\nbg_color = 10,20,30\n").BackgroundColor, 0x0A141Eu) << "the last one counts";
    // Not three numbers from 0 to 255: the default.
    for (const char *wrong : {"256,0,0", "0,0,256", "1,2", "1,2,3,4", "1,,3", "1,2,", ",1,2", "red", "#FFFFFF", "0xFF,0,0", "1 2 3", "-1,2,3", "1000,2,3", ""})
        EXPECT_EQ(ReadLook(std::string("[toasts]\nborder_color = 1,2,3\nborder_color = ") + wrong + "\n").BorderColor, 0x778899u) << wrong;
    EXPECT_EQ(ReadLook("[compatibility]\ntext_color = 1,2,3\n").TextColor, 0x112233u) << "another section's key";
}

// A broken XBE is allowed only when turned on.
TEST(SettingsIni, AllowBrokenXBE) {
    EXPECT_FALSE(oxos::ini_file::ReadAllowBrokenXbe("", 0));
    const std::string on = "[compatibility]\nlaunch_dvd_at_boot = no\nallow_broken_xbe = Yes\n";
    EXPECT_TRUE(oxos::ini_file::ReadAllowBrokenXbe(on.data(), (uint32_t)on.size()));
    const std::string off = "[compatibility]\nallow_broken_xbe = no\n";
    EXPECT_FALSE(oxos::ini_file::ReadAllowBrokenXbe(off.data(), (uint32_t)off.size()));
    const std::string other = "[dashboard]\nallow_broken_xbe = yes\n";
    EXPECT_FALSE(oxos::ini_file::ReadAllowBrokenXbe(other.data(), (uint32_t)other.size()));
}

// The disk check is skipped only when turned on.
TEST(SettingsIni, SkipDiskCheck) {
    EXPECT_FALSE(oxos::ini_file::ReadSkipDiskCheck("", 0));
    const std::string on = "[compatibility]\nallow_broken_xbe = no\nskip_disk_check = YES\n";
    EXPECT_TRUE(oxos::ini_file::ReadSkipDiskCheck(on.data(), (uint32_t)on.size()));
    const std::string off = "[compatibility]\nskip_disk_check = no\n";
    EXPECT_FALSE(oxos::ini_file::ReadSkipDiskCheck(off.data(), (uint32_t)off.size()));
    const std::string other = "[toasts]\nskip_disk_check = yes\n";
    EXPECT_FALSE(oxos::ini_file::ReadSkipDiskCheck(other.data(), (uint32_t)other.size()));
    const std::string last = "[compatibility]\nskip_disk_check = yes\nskip_disk_check = no\n";
    EXPECT_FALSE(oxos::ini_file::ReadSkipDiskCheck(last.data(), (uint32_t)last.size())) << "the last one counts";
}

// The disc starts at power-on unless turned off.
TEST(SettingsIni, LaunchDvdAtBoot) {
    EXPECT_TRUE(oxos::ini_file::ReadLaunchDvdAtBoot("", 0));
    const std::string on = "[compatibility]\nshow_exfat_as_fatx = no\nlaunch_dvd_at_boot = YES\n";
    EXPECT_TRUE(oxos::ini_file::ReadLaunchDvdAtBoot(on.data(), (uint32_t)on.size()));
    const std::string off = "[compatibility]\nlaunch_dvd_at_boot = no\n";
    EXPECT_FALSE(oxos::ini_file::ReadLaunchDvdAtBoot(off.data(), (uint32_t)off.size()));
    const std::string other = "[dashboard]\nlaunch_dvd_at_boot = no\n";
    EXPECT_TRUE(oxos::ini_file::ReadLaunchDvdAtBoot(other.data(), (uint32_t)other.size()));
}

// exFAT is shown as exFAT unless show_exfat_as_fatx is turned on.
TEST(SettingsIni, ShowEXFATAsFATX) {
    EXPECT_FALSE(oxos::ini_file::ReadShowExfatAsFatx("", 0));
    const std::string on = "[toasts]\nenabled = no\n[compatibility]\nshow_exfat_as_fatx = Yes\n";
    EXPECT_TRUE(oxos::ini_file::ReadShowExfatAsFatx(on.data(), (uint32_t)on.size()));
    const std::string off = "[compatibility]\nshow_exfat_as_fatx = no\n";
    EXPECT_FALSE(oxos::ini_file::ReadShowExfatAsFatx(off.data(), (uint32_t)off.size()));
    const std::string other = "[storage]\nshow_exfat_as_fatx = yes\n";
    EXPECT_FALSE(oxos::ini_file::ReadShowExfatAsFatx(other.data(), (uint32_t)other.size())) << "another section's key (its section until 2026-12-09)";
    const std::string last = "[compatibility]\nshow_exfat_as_fatx = yes\nshow_exfat_as_fatx = no\n";
    EXPECT_FALSE(oxos::ini_file::ReadShowExfatAsFatx(last.data(), (uint32_t)last.size())) << "the last one counts";
}

// The reported kernel version is four numbers.
TEST(SettingsIni, ReportedKernelVersion) {
    KERNEL_VERSION_NUMBERS version{7, 7, 7, 7};
    EXPECT_EQ(oxos::ini_file::ReadReportedKernelVersion("", 0, &version), KERNEL_VERSION_SETTING::MISSING);
    const std::string set = "[compatibility]\nshow_exfat_as_fatx = no\nreported_kernel_version = 1.0.9000.0\n";
    ASSERT_EQ(oxos::ini_file::ReadReportedKernelVersion(set.data(), (uint32_t)set.size(), &version), KERNEL_VERSION_SETTING::READ);
    EXPECT_EQ(version.Major, 1);
    EXPECT_EQ(version.Minor, 0);
    EXPECT_EQ(version.Build, 9000);
    EXPECT_EQ(version.Qfe, 0);
    const std::string quoted = "[compatibility]\nreported_kernel_version = \"1.0.4627.1\"\n";
    ASSERT_EQ(oxos::ini_file::ReadReportedKernelVersion(quoted.data(), (uint32_t)quoted.size(), &version), KERNEL_VERSION_SETTING::READ);
    EXPECT_EQ(version.Build, 4627);
    EXPECT_EQ(version.Qfe, 1);
    const std::string largest = "[compatibility]\nreported_kernel_version = 65535.65535.65535.65535\n";
    ASSERT_EQ(oxos::ini_file::ReadReportedKernelVersion(largest.data(), (uint32_t)largest.size(), &version), KERNEL_VERSION_SETTING::READ);
    EXPECT_EQ(version.Major, 65535);
    const std::string other = "[storage]\nreported_kernel_version = 1.0.5838.1\n";
    EXPECT_EQ(oxos::ini_file::ReadReportedKernelVersion(other.data(), (uint32_t)other.size(), &version), KERNEL_VERSION_SETTING::MISSING)
        << "another section's key";
    for (const char *bad : {"1.0.9000", "1.0.9000.0.0", "1.0.65536.0", "1.0.9000.", ".1.0.9000", "1..9000.0", "1.0.9000.0x", "1.0.-1.0", "v1.0.9000.0",
                            "1.0.0009000.0", ""}) {
        const std::string text = std::string("[compatibility]\nreported_kernel_version = ") + bad + "\n";
        version = {7, 7, 7, 7};
        EXPECT_EQ(oxos::ini_file::ReadReportedKernelVersion(text.data(), (uint32_t)text.size(), &version), KERNEL_VERSION_SETTING::NOT_UNDERSTOOD) << bad;
        EXPECT_EQ(version.Build, 7) << "left alone: " << bad;
    }
    const std::string last = "[compatibility]\nreported_kernel_version = 1.0.9000.0\nreported_kernel_version = 1.0.5838.1\n";
    ASSERT_EQ(oxos::ini_file::ReadReportedKernelVersion(last.data(), (uint32_t)last.size(), &version), KERNEL_VERSION_SETTING::READ);
    EXPECT_EQ(version.Build, 5838) << "the last one counts";
}

// The master's UDMA mode is one number from two to six.
TEST(SettingsIni, MasterUDMA) {
    uint32_t mode = 7;
    EXPECT_EQ(oxos::ini_file::ReadMasterUdma("", 0, &mode), UDMA_MODE_SETTING::MISSING);
    for (uint32_t wanted = 2; wanted <= 6; wanted++) {
        const std::string text = "[compatibility]\nmaster_udma = " + std::to_string(wanted) + "\n";
        ASSERT_EQ(oxos::ini_file::ReadMasterUdma(text.data(), (uint32_t)text.size(), &mode), UDMA_MODE_SETTING::READ) << wanted;
        EXPECT_EQ(mode, wanted);
    }
    const std::string quoted = "[compatibility]\nmaster_udma = \"5\"\n";
    ASSERT_EQ(oxos::ini_file::ReadMasterUdma(quoted.data(), (uint32_t)quoted.size(), &mode), UDMA_MODE_SETTING::READ);
    EXPECT_EQ(mode, 5u);
    const std::string other = "[hard_disk]\nmaster_udma = 5\n";
    EXPECT_EQ(oxos::ini_file::ReadMasterUdma(other.data(), (uint32_t)other.size(), &mode), UDMA_MODE_SETTING::MISSING) << "another section's key";
    for (const char *bad : {"0", "1", "7", "55", "5x", "UDMA5", "-5", "", "five"}) {
        const std::string text = std::string("[compatibility]\nmaster_udma = ") + bad + "\n";
        mode = 7;
        EXPECT_EQ(oxos::ini_file::ReadMasterUdma(text.data(), (uint32_t)text.size(), &mode), UDMA_MODE_SETTING::NOT_UNDERSTOOD) << bad;
        EXPECT_EQ(mode, 7u) << "left alone: " << bad;
    }
    const std::string last = "[compatibility]\nmaster_udma = 5\nmaster_udma = 3\n";
    ASSERT_EQ(oxos::ini_file::ReadMasterUdma(last.data(), (uint32_t)last.size(), &mode), UDMA_MODE_SETTING::READ);
    EXPECT_EQ(mode, 3u) << "the last one counts";
}

// The video mode toast is on unless turned off.
TEST(SettingsIni, VideoModeToast) {
    const std::string off = "[toasts]\nenabled = yes\nshow_video_mode = NO\n";
    EXPECT_FALSE(oxos::ini_file::ReadShowVideoMode(off.data(), (uint32_t)off.size()));
    EXPECT_TRUE(oxos::ini_file::ReadToastsEnabled(off.data(), (uint32_t)off.size())) << "only its own key";
    const std::string on = "[toasts]\nshow_video_mode = yes\n";
    EXPECT_TRUE(oxos::ini_file::ReadShowVideoMode(on.data(), (uint32_t)on.size()));
    const std::string other = "[boot_video]\nshow_video_mode = no\n[toasts]\nenabled = no\n";
    EXPECT_TRUE(oxos::ini_file::ReadShowVideoMode(other.data(), (uint32_t)other.size())) << "another section's key, or enabled";
    EXPECT_TRUE(oxos::ini_file::ReadShowVideoMode("", 0));
}

// Kernel From Disk is off, with no file, by default.
TEST(SettingsIni, KernelFromDiskDefault) {
    KERNEL_FROM_DISK_SETTINGS settings;
    oxos::ini_file::ReadKernelFromDiskSettings("", 0, &settings);
    EXPECT_FALSE(settings.Enabled);
    EXPECT_STREQ(settings.File, "");
    EXPECT_STREQ(settings.Path, "");
}

// Kernel From Disk: the switch and the file are read.
TEST(SettingsIni, KernelFromDisk) {
    const std::string text = "[boot_video]\nkernel_from_disk_file = C:\\x.bin\n[kernel_from_disk]\nkernel_from_disk_enabled = Yes\n"
                             "kernel_from_disk_file = \"C:\\OXOS\\bios\\bios_v0.6.7_256k.bin\"\n";
    KERNEL_FROM_DISK_SETTINGS settings;
    oxos::ini_file::ReadKernelFromDiskSettings(text.data(), (uint32_t)text.size(), &settings);
    EXPECT_TRUE(settings.Enabled);
    EXPECT_STREQ(settings.File, "C:\\OXOS\\bios\\bios_v0.6.7_256k.bin");
    EXPECT_STREQ(settings.Path, "\\Device\\Harddisk0\\Partition2\\OXOS\\bios\\bios_v0.6.7_256k.bin");
}

// The Kernel From Disk file must name a known drive.
TEST(SettingsIni, KernelFromDiskDrive) {
    const std::string unknown = "[kernel_from_disk]\nkernel_from_disk_enabled = yes\nkernel_from_disk_file = Q:\\bios.bin\n";
    KERNEL_FROM_DISK_SETTINGS settings;
    oxos::ini_file::ReadKernelFromDiskSettings(unknown.data(), (uint32_t)unknown.size(), &settings);
    EXPECT_TRUE(settings.Enabled);
    EXPECT_STREQ(settings.File, "");
    EXPECT_STREQ(settings.Path, "");
    const std::string last = "[kernel_from_disk]\nkernel_from_disk_file = E:\\a.bin\nkernel_from_disk_file = F:\\b.bin\nkernel_from_disk_enabled = no\n";
    oxos::ini_file::ReadKernelFromDiskSettings(last.data(), (uint32_t)last.size(), &settings);
    EXPECT_FALSE(settings.Enabled);
    EXPECT_STREQ(settings.File, "F:\\b.bin") << "the last one counts";
    EXPECT_STREQ(settings.Path, "\\Device\\Harddisk0\\Partition6\\b.bin");
}

// Boot-once names an image or the flash.
TEST(SettingsIni, BootOnce) {
    KERNEL_FROM_DISK_SETTINGS settings;
    const std::string off = "[kernel_from_disk]\nkernel_from_disk_enabled = no\n";
    oxos::ini_file::ReadKernelFromDiskSettings(off.data(), (uint32_t)off.size(), &settings);
    const std::string image = "  C:\\OXOS\\bios\\bios_v0.6.8_256k.bin \r\nignored\r\n";
    oxos::ini_file::ReadBootOnce(image.data(), (uint32_t)image.size(), &settings);
    EXPECT_TRUE(settings.Enabled);
    EXPECT_TRUE(settings.BootOnce);
    EXPECT_STREQ(settings.File, "C:\\OXOS\\bios\\bios_v0.6.8_256k.bin");
    EXPECT_STREQ(settings.Path, "\\Device\\Harddisk0\\Partition2\\OXOS\\bios\\bios_v0.6.8_256k.bin");
    const std::string flash = "Flash\n";
    oxos::ini_file::ReadBootOnce(flash.data(), (uint32_t)flash.size(), &settings);
    EXPECT_FALSE(settings.Enabled) << "flash: the kernel in flash boots itself";
    EXPECT_TRUE(settings.BootOnce);
    EXPECT_STREQ(settings.File, "");
    const std::string bad = "Q:\\x.bin";
    oxos::ini_file::ReadBootOnce(bad.data(), (uint32_t)bad.size(), &settings);
    EXPECT_TRUE(settings.Enabled);
    EXPECT_STREQ(settings.Path, "") << "a drive OXOS does not know: no file";
}

// force_480p: on unless it is off in [compatibility].
TEST(SettingsIni, Force480p) {
    auto read = [](const char *text) { return oxos::ini_file::ReadForce480p(text, static_cast<uint32_t>(strlen(text))); };
    EXPECT_TRUE(read(""));
    EXPECT_FALSE(read("[compatibility]\nforce_480p = no\n"));
    EXPECT_TRUE(read("[compatibility]\nforce_480p = yes\n"));
    EXPECT_TRUE(read("[toasts]\nforce_480p = no\n"));
}

// upscale_480p_to_720p: the four pictures, quoted or not; everything else is off.
TEST(SettingsIni, Upscale480p) {
    auto read = [](const char *text) { return oxos::ini_file::ReadUpscale480p(text, static_cast<uint32_t>(strlen(text))); };
    EXPECT_EQ(read(""), 0u);
    EXPECT_EQ(read("[compatibility]\nupscale_480p_to_720p = no\n"), 0u);
    EXPECT_EQ(read("[compatibility]\nupscale_480p_to_720p = normal\n"), 1u);
    EXPECT_EQ(read("[compatibility]\r\nupscale_480p_to_720p = \"wide-bilinear\"\r\n"), 2u);
    EXPECT_EQ(read("[compatibility]\nupscale_480p_to_720p = wide-nn\n"), 3u);
    EXPECT_EQ(read("[compatibility]\nupscale_480p_to_720p = wide-sharp\n"), 4u);
    EXPECT_EQ(read("[compatibility]\nupscale_480p_to_720p = wide\n"), 0u);
    EXPECT_EQ(read("[compatibility]\nupscale_480p_to_720p = normal\nupscale_480p_to_720p = yes\n"), 0u);
    EXPECT_EQ(read("[toasts]\nupscale_480p_to_720p = normal\n"), 0u);
}
