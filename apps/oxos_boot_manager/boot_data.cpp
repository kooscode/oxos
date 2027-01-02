// What the OXOS Boot Manager shows and changes (boot_data.hpp).
#include "boot_data.hpp"

#include <oxos_kernel.h>
#include <xodk/console/settings.hpp>
#include <xodk/console/storage.hpp>
#include <xodk/console/system.hpp>
#include <xodk/runtime/files/ini.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <optional>

namespace boot_manager::boot_data {

namespace {

namespace ini = xodk::runtime::files::ini;
namespace storage = xodk::console::storage;

constexpr char SETTINGS_INI[] = "C:\\OXOS\\oxos_settings.ini";
constexpr char EXTENSIONS_INI[] = "C:\\OXOS\\oxos_extensions.ini";
constexpr char BOOT_INFO_INI[] = "C:\\OXOS\\cache\\oxos_boot_info.ini";
constexpr char BOOT_ONCE_FILE[] = "C:\\OXOS\\cache\\oxos_boot_once.txt";
constexpr char BIOS_FOLDER[] = "C:\\OXOS\\bios";
constexpr char KFD_SECTION[] = "kernel_from_disk";
constexpr char KFD_ENABLED[] = "kernel_from_disk_enabled";
constexpr char KFD_FILE[] = "kernel_from_disk_file";
constexpr char LIVE_UPDATE_SECTION[] = "live_update";
constexpr char LIVE_UPDATE_REPO[] = "live_update_repo";
constexpr uint32_t OXOS_VERSION_ORDINAL = 445; // export 445 oxos_version_text: the running kernel's version ("0.6.7+kfds")

std::string UpperCase(std::string text) {
    for (char &c : text) {
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    }
    return text;
}

// The image's version record ('OXKV' at 0x6020) when it is an OXOS BIOS image ('OXKP' at 0x6000; tools/mkbios.py). False: not an OXOS image.
bool ReadImageVersion(Image &image) {
    FILE *file = std::fopen(image.path.c_str(), "rb");
    if (!file)
        return false;
    unsigned char header[0x40] = {};
    bool read = std::fseek(file, 0x6000, SEEK_SET) == 0 && std::fread(header, 1, sizeof(header), file) == sizeof(header);
    std::fclose(file);
    if (!read || std::memcmp(header, "OXKP", 4) != 0)
        return false;
    if (std::memcmp(header + 0x20, "OXKV", 4) == 0) {
        char text[17] = {};
        std::memcpy(text, header + 0x24, 16);
        image.version = text;
    }
    return true;
}

void FindImagesIn(const std::string &folder, const std::string &subfolder, int depth, std::vector<Image> &images) {
    std::vector<storage::DirectoryEntry> entries;
    if (storage::ListDirectory(folder.c_str(), &entries) != storage::ListResult::SUCCESS)
        return;
    std::sort(entries.begin(), entries.end(), [](const storage::DirectoryEntry &a, const storage::DirectoryEntry &b) {
        return UpperCase(a.name) < UpperCase(b.name);
    });
    for (const storage::DirectoryEntry &entry : entries) {
        std::string path = folder + "\\" + entry.name;
        if (entry.isDirectory) {
            if (depth == 0)
                FindImagesIn(path, entry.name, depth + 1, images);
            continue;
        }
        if (entry.size != 0x40000 && entry.size != 0x100000)
            continue;
        Image image{path, subfolder, entry.name, ""};
        if (ReadImageVersion(image) && !image.version.empty())
            images.push_back(image);
    }
}

// A switch's value, or fallback when its line is missing.
Switch MakeSwitch(const ini::Document &file, bool loaded, const char *label, const char *detail, const char *path, const char *section, const char *key,
                  bool fallback, int needs = -1) {
    Switch row{label, detail, path, section, key, fallback ? 1 : 0, needs};
    if (loaded)
        row.value = file.GetBoolValue(section, key, fallback) ? 1 : 0;
    return row;
}

// A selector over choices (as the file writes them) shown as shown; the file's value picks the choice (letter case aside), the fallback's index when the
// line is missing. A value the file has that is not a choice is kept as the first one, so applying another row never changes it.
Switch MakeSelector(const ini::Document &file, bool loaded, const char *label, const char *detail, const char *path, const char *section, const char *key,
                    std::vector<std::string> choices, std::vector<std::string> shown, int fallback, int needs = -1) {
    Switch row{label, detail, path, section, key, fallback, needs, std::move(choices), std::move(shown)};
    std::string current = loaded ? file.GetStringValue(section, key, "") : "";
    if (current.empty())
        return row;
    for (size_t index = 0; index < row.choices.size(); index++) {
        if (UpperCase(row.choices[index]) == UpperCase(current)) {
            row.value = static_cast<int>(index);
            return row;
        }
    }
    row.choices.insert(row.choices.begin(), current);
    row.shown.insert(row.shown.begin(), UpperCase(current));
    row.value = 0;
    return row;
}

} // namespace

Version ParseVersion(const std::string &text) {
    Version v;
    std::string number = text.substr(0, text.find('+'));
    int part = 0;
    size_t i = 0;
    for (; i < number.size() && part < 3; i++) {
        char c = number[i];
        if (c >= '0' && c <= '9')
            v.parts[part] = v.parts[part] * 10 + (c - '0');
        else if (c == '.')
            part++;
        else
            break;
    }
    v.known = part == 2 && !number.empty() && number[0] >= '0' && number[0] <= '9';
    if (v.known && i < number.size() && number[i] >= 'a' && number[i] <= 'z')
        v.revision = number[i];
    return v;
}

bool IsOlder(const Version &a, const Version &b) {
    if (!a.known || !b.known)
        return false;
    for (int i = 0; i < 3; i++) {
        if (a.parts[i] != b.parts[i])
            return a.parts[i] < b.parts[i];
    }
    return a.revision < b.revision;
}

std::vector<Image> FindImages() {
    std::vector<Image> images;
    FindImagesIn(BIOS_FOLDER, "", 0, images);
    // C:\OXOS\bios\ first, then its folders.
    std::stable_sort(images.begin(), images.end(), [](const Image &a, const Image &b) {
        return a.folder.empty() != b.folder.empty() ? a.folder.empty() : UpperCase(a.folder) < UpperCase(b.folder);
    });
    return images;
}

Kernels ReadKernels() {
    Kernels k;
    ini::Document info;
    if (ini::Document::LoadFile(BOOT_INFO_INI, &info) == ini::Result::SUCCESS) {
        k.flashVersion = info.GetStringValue("flash", "version", "");
        k.flashIsLoader = info.GetBoolValue("flash", "loader", false);
        k.bootedVersion = info.GetStringValue("booted", "version", "");
        k.bootedFrom = info.GetStringValue("booted", "from", "");
        k.bootedFile = info.GetStringValue("booted", "file", "");
        k.bootedOnce = info.GetBoolValue("booted", "boot_once", false);
        k.problem = info.GetStringValue("booted", "kernel_from_disk_problem", "");
    }
    if (auto text = static_cast<const char *>(xodk::console::system::FindKernelExport(OXOS_VERSION_ORDINAL)))
        k.running = text;
    ini::Document settings;
    if (ini::Document::LoadFile(SETTINGS_INI, &settings) == ini::Result::SUCCESS) {
        k.diskEnabled = settings.GetBoolValue(KFD_SECTION, KFD_ENABLED, false);
        k.diskFile = settings.GetStringValue(KFD_SECTION, KFD_FILE, "");
        if (k.diskFile.size() >= 2 && k.diskFile.front() == '"' && k.diskFile.back() == '"')
            k.diskFile = k.diskFile.substr(1, k.diskFile.size() - 2);
    }
    return k;
}

bool WriteDefaultKernel(const std::string &path) {
    ini::Document settings;
    ini::Result loaded = ini::Document::LoadFile(SETTINGS_INI, &settings);
    if (loaded != ini::Result::SUCCESS && loaded != ini::Result::FILE_NOT_FOUND)
        return false;
    if (settings.SetBoolValue(KFD_SECTION, KFD_ENABLED, !path.empty()) != ini::Result::SUCCESS)
        return false;
    if (!path.empty() && settings.SetValue(KFD_SECTION, KFD_FILE, path) != ini::Result::SUCCESS)
        return false;
    return settings.SaveFile(SETTINGS_INI) == ini::Result::SUCCESS;
}

bool WriteBootOnce(const std::string &path) {
    FILE *file = std::fopen(BOOT_ONCE_FILE, "wb");
    if (!file)
        return false;
    std::string line = (path.empty() ? std::string("flash") : path) + "\r\n";
    bool written = std::fwrite(line.data(), 1, line.size(), file) == line.size();
    return std::fclose(file) == 0 && written;
}

Console ReadConsole() {
    Console console;
    // The video encoder: the kernel's own test (hardware/video/video.cpp), an SMBus read at each encoder's address.
    struct ENCODER {
        UCHAR address;
        const char *name;
    };
    for (ENCODER encoder : {ENCODER{0x8A, "CONEXANT"}, ENCODER{0xD4, "FOCUS"}, ENCODER{0xE0, "XCALIBUR"}}) {
        ULONG value;
        if (console.video.empty() && NT_SUCCESS(HalReadSMBusValue(encoder.address, 0, FALSE, &value)))
            console.video = encoder.name;
    }
    if (console.video.empty())
        console.video = "UNKNOWN";
    // The AV pack, as the SMC reports it (register 4; kernel/src/hardware/video/video.cpp PackFromSmc).
    ULONG pack;
    static const char *const PACKS[8] = {"SCART", "COMPONENT", "VGA", "RF", "S-VIDEO", "UNKNOWN", "COMPOSITE", "NONE"};
    console.avCable = NT_SUCCESS(HalReadSMBusValue(0x20, 0x04, FALSE, &pack)) ? PACKS[pack & 7] : "UNKNOWN";
    MM_STATISTICS statistics{};
    statistics.Length = sizeof(statistics);
    if (NT_SUCCESS(MmQueryStatistics(&statistics)))
        console.memoryMb = static_cast<int>((statistics.TotalPhysicalPages * 4096ull + (1u << 20) - 1) >> 20);
    namespace settings = xodk::console::settings;
    console.region = UpperCase(settings::DescribeGameRegion(settings::GetGameRegion()));
    console.tvStandard = UpperCase(settings::DescribeTvStandard(settings::GetTvStandard()));
    ReadTemperatures(console);
    return console;
}

void ReadTemperatures(Console &console) {
    std::optional<xodk::console::system::Temperatures> temperatures = xodk::console::system::GetTemperatures();
    console.hasTemperatures = temperatures.has_value();
    if (temperatures) {
        console.cpuTemperature = temperatures->cpu;
        console.boardTemperature = temperatures->board;
    }
}

// The SETTINGS rows' order: BOOT VIDEO (ALWAYS) works only while BOOT VIDEO (POWER ON), row 0, is on (no boot video at all then), TOASTS (VIDEO MODE)
// only while TOASTS (ALL), row 2, is (no toast at all then).
constexpr int BOOT_VIDEO_ROW = 0, TOASTS_ROW = 2;

std::vector<Switch> ReadSettingSwitches() {
    ini::Document file;
    bool loaded = ini::Document::LoadFile(SETTINGS_INI, &file) == ini::Result::SUCCESS;
    return {
        MakeSwitch(file, loaded, "BOOT VIDEO (POWER ON)", "play boot video at power on", SETTINGS_INI, "boot_video", "boot_video_enabled", false),
        MakeSwitch(file, loaded, "BOOT VIDEO (ALWAYS)", "play boot video on all reboots", SETTINGS_INI, "boot_video", "boot_video_always", false,
                   BOOT_VIDEO_ROW),
        MakeSwitch(file, loaded, "TOASTS (ALL)", "globally enable toast messages", SETTINGS_INI, "toasts", "enabled", true),
        MakeSwitch(file, loaded, "TOASTS (VIDEO MODE)", "show video mode changes", SETTINGS_INI, "toasts", "show_video_mode", true,
                   TOASTS_ROW),
        MakeSelector(file, loaded, "TOASTS (LOCATION)", "where toasts show", SETTINGS_INI, "toasts", "toast_location",
                     {"TopLeft", "TopCenter", "TopRight", "BottomLeft", "BottomCenter", "BottomRight"},
                     {"TOP LEFT", "TOP CENTER", "TOP RIGHT", "BOTTOM LEFT", "BOTTOM CENTER", "BOTTOM RIGHT"}, 4, TOASTS_ROW),
        MakeSwitch(file, loaded, "EXFAT SHOWN AS FATX", "for games that need FATX", SETTINGS_INI, "compatibility", "show_exfat_as_fatx", false),
        MakeSwitch(file, loaded, "LAUNCH DVD AT BOOT", "start a disc at power on", SETTINGS_INI, "compatibility", "launch_dvd_at_boot", true),
        MakeSwitch(file, loaded, "ALLOW BROKEN XBE", "start incomplete XBEs", SETTINGS_INI, "compatibility", "allow_broken_xbe", false),
        MakeSwitch(file, loaded, "SKIP DISK CHECK", "no check after a power cut", SETTINGS_INI, "compatibility", "skip_disk_check", false),
        MakeSwitch(file, loaded, "FORCE 480P", "show 480i games in 480p", SETTINGS_INI, "compatibility", "force_480p", true),
        MakeSelector(file, loaded, "UPSCALE 480P TO 720P", "how 480p games start", SETTINGS_INI, "compatibility", "upscale_480p_to_720p",
                     {"no", "normal", "wide-bilinear", "wide-nn", "wide-sharp"}, {"OFF", "4:3", "16:9", "16:9 NN", "16:9 SHARP"}, 0),
        MakeSelector(file, loaded, "KERNEL VERSION", "version reported to titles", SETTINGS_INI, "compatibility", "reported_kernel_version",
                     {"1.0.9000.0", "1.0.5838.1", "1.0.4627.1"}, {"1.0.9000.0", "1.0.5838.1", "1.0.4627.1"}, 0),
    };
}

std::vector<Switch> ReadExtensionSwitches() {
    std::vector<Switch> rows;
    ini::Document list;
    if (ini::Document::LoadFile(EXTENSIONS_INI, &list) != ini::Result::SUCCESS)
        return rows;
    for (const std::string &section : list.ListSectionNames()) {
        std::optional<std::string> file = list.GetValue(section, "extension");
        if (!file)
            continue;
        rows.push_back(Switch{section, "", EXTENSIONS_INI, section, "enabled", list.GetBoolValue(section, "enabled", false)});
    }
    return rows;
}

bool WriteSwitches(const std::vector<Switch> &switches, const std::vector<int> &wanted) {
    if (switches.empty())
        return true;
    ini::Document file;
    ini::Result loaded = ini::Document::LoadFile(switches[0].file, &file);
    if (loaded != ini::Result::SUCCESS && loaded != ini::Result::FILE_NOT_FOUND)
        return false;
    for (size_t i = 0; i < switches.size() && i < wanted.size(); i++) {
        const Switch &row = switches[i];
        if (wanted[i] == row.value)
            continue;
        ini::Result written = row.choices.empty() ? file.SetBoolValue(row.section, row.key, wanted[i] != 0)
                                                  : file.SetValue(row.section, row.key, row.choices[static_cast<size_t>(wanted[i])]);
        if (written != ini::Result::SUCCESS)
            return false;
    }
    return file.SaveFile(switches[0].file) == ini::Result::SUCCESS;
}

int TurnOffExtensions() {
    ini::Document list;
    if (ini::Document::LoadFile(EXTENSIONS_INI, &list) != ini::Result::SUCCESS)
        return 0;
    int count = 0;
    for (const std::string &section : list.ListSectionNames()) {
        if (!list.HasKey(section, "extension") || !list.GetBoolValue(section, "enabled", false))
            continue;
        if (list.SetBoolValue(section, "enabled", false) != ini::Result::SUCCESS)
            return -1;
        count++;
    }
    if (count && list.SaveFile(EXTENSIONS_INI) != ini::Result::SUCCESS)
        return -1;
    return count;
}

std::string ReadLiveUpdateRepo()
{
    ini::Document settings;
    if (ini::Document::LoadFile(SETTINGS_INI, &settings) != ini::Result::SUCCESS)
        return DEFAULT_LIVE_UPDATE_REPO;
    std::string address = settings.GetStringValue(LIVE_UPDATE_SECTION, LIVE_UPDATE_REPO, "");
    return address.empty() ? std::string(DEFAULT_LIVE_UPDATE_REPO) : address;
}

std::string ParseLiveUpdateRepo(const std::string &address)
{
    std::string rest = address;
    for (const char *prefix : {"https://", "http://"}) {
        if (rest.rfind(prefix, 0) == 0)
            rest = rest.substr(std::strlen(prefix));
    }
    if (rest.rfind("www.", 0) == 0)
        rest = rest.substr(4);
    if (rest.rfind("github.com/", 0) != 0)
        return {};
    rest = rest.substr(std::strlen("github.com/"));
    while (!rest.empty() && rest.back() == '/')
        rest.pop_back();
    if (rest.size() > 4 && rest.compare(rest.size() - 4, 4, ".git") == 0)
        rest.resize(rest.size() - 4);
    // OWNER/NAME: one slash, GitHub's name characters on both sides.
    size_t slash = rest.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 == rest.size() || rest.find('/', slash + 1) != std::string::npos)
        return {};
    for (char c : rest) {
        bool allowed = std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '/';
        if (!allowed)
            return {};
    }
    return rest;
}

bool WriteLiveUpdateRepo(const std::string &address)
{
    ini::Document settings;
    ini::Result loaded = ini::Document::LoadFile(SETTINGS_INI, &settings);
    if (loaded != ini::Result::SUCCESS && loaded != ini::Result::FILE_NOT_FOUND)
        return false;
    if (settings.SetValue(LIVE_UPDATE_SECTION, LIVE_UPDATE_REPO, address) != ini::Result::SUCCESS)
        return false;
    return settings.SaveFile(SETTINGS_INI) == ini::Result::SUCCESS;
}

} // namespace boot_manager::boot_data
