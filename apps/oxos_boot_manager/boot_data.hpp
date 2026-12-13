// What the OXOS Boot Manager shows and changes (spec/oxos_internal/54 §12): the kernels (the boot record C:\OXOS\cache\oxos_boot_info.ini, the running
// kernel's version from export 445, the OXOS BIOS images in C:\OXOS\bios\, oxos_settings.ini's [kernel_from_disk]), OXOS's settings and its extensions as
// switches, and the files the Boot Manager writes (the default kernel, Boot once, the switches). Drive paths: XODK maps the hard disk's drives
// (main.cpp mounts them first). The ini files are read and written with XODK's ini module, which keeps every line it does not change.
#pragma once

#include <string>
#include <vector>

namespace boot_manager::boot_data {

// --- Versions: "0.6.7b+kfds" is 0.6.7, revision b, built to run from disk with a serial log (spec/oxos_internal/54 §7)

struct Version {
    bool known = false; // a release number ("DEV" is not)
    int parts[3] = {};
    char revision = 0;  // 'b', 'c' ... for a replaced release; 0 for none
};

[[nodiscard]] Version ParseVersion(const std::string &text);
// True when a is an older release than b (both known).
[[nodiscard]] bool IsOlder(const Version &a, const Version &b);

// --- The kernels

// An OXOS BIOS image in C:\OXOS\bios\ (or a folder in it) that can boot from disk.
struct Image {
    std::string path;    // C:\OXOS\bios\bios_v0.6.7_256k.bin
    std::string folder;  // the folder in C:\OXOS\bios\ it is in ("serial_debug_bios"); empty: C:\OXOS\bios\ itself
    std::string name;    // its file name, bios_v0.6.7_256k.bin
    std::string version; // its version record's text ("0.6.7", "0.6.7+s")
};

// The OXOS images in C:\OXOS\bios\ and one level of folders in it, by folder and name; images without a version record (built before Kernel From Disk:
// they cannot boot from disk) are left out.
[[nodiscard]] std::vector<Image> FindImages();

struct Kernels {
    std::string flashVersion;  // the boot record's [flash] version
    bool flashIsLoader = false; // [flash] loader = yes: the kernel the OXOS Loader started, in place of one in flash (spec 55 §5)
    std::string bootedVersion; // [booted] version
    std::string bootedFrom;    // flash, disk, netboot or loader
    std::string bootedFile;    // the image, from disk
    bool bootedOnce = false;   // [booted] boot_once = yes
    std::string problem;       // why the chosen image could not be used, at the last boot ("FILE: reason")
    std::string running;       // export 445: the kernel running now
    bool diskEnabled = false;  // [kernel_from_disk] kernel_from_disk_enabled
    std::string diskFile;      // kernel_from_disk_file
};

[[nodiscard]] Kernels ReadKernels();

// The kernel that boots from now on: the image at path, or the kernel in flash (path empty). False when oxos_settings.ini cannot be written.
[[nodiscard]] bool WriteDefaultKernel(const std::string &path);

// The kernel for the next power-on only: the image at path, or the kernel in flash (path empty); C:\OXOS\cache\oxos_boot_once.txt, which the kernel in flash
// reads and deletes at that power-on.
[[nodiscard]] bool WriteBootOnce(const std::string &path);

// --- The console

struct Console {
    std::string video;      // the video encoder: "CONEXANT", "FOCUS", "XCALIBUR"
    std::string avCable;    // the AV pack plugged in: "COMPOSITE", "COMPONENT", "S-VIDEO", "SCART", "VGA", "RF", "NONE"
    int memoryMb = 0;       // 64 or 128
    std::string region;     // the game region the console was made for ("NORTH AMERICA")
    std::string tvStandard; // its TV standard ("NTSC-M")
    bool hasTemperatures = false;
    int cpuTemperature = 0, boardTemperature = 0; // degrees Celsius
};

// What the console is (the encoder is found as the kernel finds it: which SMBus address answers); the temperatures are read again by ReadTemperatures.
[[nodiscard]] Console ReadConsole();
void ReadTemperatures(Console &console);

// --- Switches and selectors: OXOS's settings and its extensions

// A row of the SETTINGS or EXTENSIONS tab: an ON / OFF switch, or a selector (a value chosen with LEFT and RIGHT) when it has choices.
struct Switch {
    std::string label;   // what the row says
    std::string detail;  // the line under it
    const char *file;    // the ini file
    std::string section;
    std::string key;
    int value = 0;       // as the file has it: 1 or 0 for a switch (ON, OFF), the index of the file's choice for a selector
    int needs = -1;      // the row (in the same list) that must be on for this one to work, -1 for none: greyed out and shown OFF while it is off
    std::vector<std::string> choices; // a selector's values as the file writes them; empty for a switch
    std::vector<std::string> shown;   // a selector's values as the row shows them, one for each choice
};

[[nodiscard]] std::vector<Switch> ReadSettingSwitches();
// Every section of oxos_extensions.ini that names an extension.
[[nodiscard]] std::vector<Switch> ReadExtensionSwitches();

// Writes the switches whose wanted value differs from the file (all in one file). False when it cannot be written.
[[nodiscard]] bool WriteSwitches(const std::vector<Switch> &switches, const std::vector<int> &wanted);

// Every extension switched off (the kernel chosen is older than this release: the extensions in C:\OXOS may need what it lacks). The number switched off,
// or -1 when oxos_extensions.ini cannot be written.
[[nodiscard]] int TurnOffExtensions();

// --- Live Update's repository: oxos_settings.ini's [live_update] live_update_repo, the GitHub address its releases come from (a fork's own, for one)
inline constexpr char DEFAULT_LIVE_UPDATE_REPO[] = "https://github.com/kooscode/oxos";
// The setting's text (DEFAULT_LIVE_UPDATE_REPO when it is not there).
[[nodiscard]] std::string ReadLiveUpdateRepo();
// "OWNER/NAME" from https://github.com/OWNER/NAME (http, www., a trailing / or .git allowed); empty when the address is not one.
[[nodiscard]] std::string ParseLiveUpdateRepo(const std::string &address);
// Writes the setting (after an install, which brings the release's own oxos_settings.ini). False when it cannot be written.
[[nodiscard]] bool WriteLiveUpdateRepo(const std::string &address);

} // namespace boot_manager::boot_data
