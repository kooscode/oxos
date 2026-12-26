// XBE launcher (XODK + SDL3, open source). Reads D:\launch.txt (one path: a drive letter path such as F:\apps\demo\default.xbe, or a \Device\... path) and
// launches that XBE through the launch data page and a quick reboot, the way a dashboard does. It leaves the screen alone (black after the kernel's splash), so
// the title starts with no video mode change of its own; only when something is wrong does it open a text screen (XODK's ui::Screen in OXOS's look), say why
// and stay there.
#include <oxos_kernel.h>
#include <xodk.hpp>
#include <xodk/ui/ui.hpp>

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "../../apps/oxos_theme/oxos_theme.hpp"

namespace {

// The retail drive letters and the extra exFAT drives F: and G: (spec/oxos_internal/05_exfat_storage_spec.md).
const char *PartitionOf(char letter) {
    switch (letter & ~0x20) {
    case 'C': return "\\Device\\Harddisk0\\Partition2";
    case 'E': return "\\Device\\Harddisk0\\Partition1";
    case 'X': return "\\Device\\Harddisk0\\Partition3";
    case 'Y': return "\\Device\\Harddisk0\\Partition4";
    case 'Z': return "\\Device\\Harddisk0\\Partition5";
    case 'F': return "\\Device\\Harddisk0\\Partition6";
    case 'G': return "\\Device\\Harddisk0\\Partition7";
    default: return nullptr;
    }
}

NTSTATUS OpenStatus(const char *path) {
    ANSI_STRING name;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK iosb;
    HANDLE handle;
    RtlInitAnsiString(&name, path);
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    NTSTATUS status = NtOpenFile(&handle, GENERIC_READ, &attributes, &iosb, FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE);
    if (NT_SUCCESS(status))
        NtClose(handle);
    return status;
}

// Something is wrong: the screen opens (the launcher leaves it alone otherwise), shows the text as written and stays.
[[noreturn]] void Fail(const std::string &text) {
    namespace ui = xodk::ui;
    DbgPrint("xbe launcher: %s\n", text.c_str());
    if (ui::Open(oxos_theme::Make())) {
        oxos_theme::LoadFonts();
        ui::Screen screen("OXOS XBE LAUNCHER");
        screen.SetTextAsWritten(true);
        screen.Print("%s", text.c_str());
        for (;;)
            screen.Show();
    }
    for (;;) { // no screen: the reason is on the debug output
        LARGE_INTEGER second;
        second.QuadPart = -10'000'000;
        KeDelayExecutionThread(0, FALSE, &second);
    }
}

// The first line of D:\launch.txt, trimmed, with '/' as '\'.
std::size_t ReadLaunchLine(char *text, std::size_t capacity) {
    std::size_t n = 0;
    if (std::FILE *f = std::fopen("D:\\launch.txt", "rb")) {
        n = std::fread(text, 1, capacity - 1, f);
        std::fclose(f);
    }
    std::string_view line(text, n);
    line = line.substr(0, line.find_first_of("\r\n"));
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
        line.remove_prefix(1);
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t'))
        line.remove_suffix(1);
    std::memmove(text, line.data(), line.size());
    text[line.size()] = 0;
    for (std::size_t i = 0; i < line.size(); i++) {
        if (text[i] == '/')
            text[i] = '\\';
    }
    return line.size();
}

} // namespace

int main() {
    char start[300] = {};
    if (!ReadLaunchLine(start, sizeof(start)))
        Fail("D:\\launch.txt is missing or empty.\n");

    char path[300];
    if (!std::strncmp(start, "\\Device\\", 8)) {
        std::snprintf(path, sizeof(path), "%s", start);
    } else {
        const char *partition = start[1] == ':' ? PartitionOf(start[0]) : nullptr;
        if (!partition)
            Fail(std::string("Unknown drive in \"") + start + "\" (C, E, F, G, X, Y, Z or a \\Device\\ path).\n");
        std::snprintf(path, sizeof(path), "%s%s%s", partition, start[2] == '\\' ? "" : "\\", start + 2);
    }

    NTSTATUS status = OpenStatus(path);
    if (!NT_SUCCESS(status)) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08lx", static_cast<unsigned long>(status));
        Fail(std::string(start) + "\n= " + path + "\n\nCannot open it: status " + code + "\n");
    }
    (void)xodk::title::LaunchTitle(path, nullptr); // returns only when the launch failed
    Fail(std::string(start) + "\n= " + path + "\n\nThe launch failed.\n");
}
