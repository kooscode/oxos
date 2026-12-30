// Title launcher (XODK + SDL3, open source): lists the titles in F:\games and F:\titles (and their game folders) and the applications in F:\Applications (one
// folder each, e.g. F:\Applications\ftp\ftp.xbe; F:\Tools, the folder's old name, is still read), and starts the one chosen with the controller.
//   D-pad up / down: move (held: repeats), A: start the selected title.
// Listed: .iso and .cci disc images (a split image only by its first part, name.1.iso / name.1.cci) and .xbe files. A disc image is mounted as the console's
// disc (XODK's xodk::title::MountDiscImage, through the kernel's virtual disc device, spec/oxos_internal/16) and its default.xbe started; an .xbe is started
// from where it is. Starting goes through the launch data page and a quick reboot, as a dashboard. The screen is XODK's widgets (xodk::ui) in OXOS's theme
// (apps/oxos_theme).
#include <oxos_kernel.h>
#include <xodk.hpp>
#include <xodk/input/gamepad.hpp>
#include <xodk/ui/ui.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../apps/oxos_theme/oxos_theme.hpp"

namespace {

// The folders listed, on F: (exFAT partition 6); entries are kept as "folder\\file".
constexpr const char *FolderDevice = "\\Device\\Harddisk0\\Partition6"; // F:
constexpr const char *FolderShown = "F:";
constexpr const char *Folders[] = {"games", "titles", "Applications", "Tools"};


// Listed after the games: entries of these folders.
bool IsApplication(const std::string &entry) {
    return entry.rfind("Applications\\", 0) == 0 || entry.rfind("Tools\\", 0) == 0;
}

// --- The list ----------------------------------------------------------------------------------------------------

// Whether name ends with extension, in any case.
bool HasExtension(const std::string &name, const char *extension) {
    std::size_t n = name.size(), t = std::strlen(extension);
    if (n < t)
        return false;
    for (std::size_t i = 0; i < t; i++) {
        if ((name[n - t + i] | 0x20) != (extension[i] | 0x20))
            return false;
    }
    return true;
}

// A later part of a split image (name.2.iso, name.3.cci, ...): only the first part is listed.
bool IsLaterPart(const std::string &name) {
    std::size_t n = name.size();
    return n > 6 && name[n - 6] == '.' && name[n - 5] >= '0' && name[n - 5] <= '9' && name[n - 5] != '1' && (HasExtension(name, ".iso") || HasExtension(name,
           ".cci"));
}

bool Listed(const std::string &name) {
    return (HasExtension(name, ".iso") || HasExtension(name, ".cci") || HasExtension(name, ".xbe")) && !IsLaterPart(name);
}

bool LessNoCase(const std::string &a, const std::string &b) {
    for (std::size_t i = 0; i < a.size() && i < b.size(); i++) {
        char x = a[i] | 0x20, y = b[i] | 0x20;
        if (x != y)
            return x < y;
    }
    return a.size() < b.size();
}

// The files of one folder that can be started, added as "folder\\file". A game folder one level down (F:\\games\\Halo\\) is listed by its default.xbe (a
// launcher made by XODK's isonator, or the game itself) when it has one, else by the images and XBEs in it.
NTSTATUS ReadFolder(const std::string &sub, std::vector<std::string> &list, int depth = 0) {
    char path[300];
    std::snprintf(path, sizeof(path), "%s\\%s", FolderDevice, sub.c_str());
    ANSI_STRING name;
    OBJECT_ATTRIBUTES attributes;
    IO_STATUS_BLOCK iosb;
    HANDLE folder;
    RtlInitAnsiString(&name, path);
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    NTSTATUS status = NtOpenFile(&folder, FILE_LIST_DIRECTORY | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(status))
        return status;
    alignas(8) static unsigned char buffer[4096];
    std::vector<std::string> folders;
    for (bool first = true;; first = false) {
        status = NtQueryDirectoryFile(folder, nullptr, nullptr, nullptr, &iosb, buffer, sizeof(buffer), FileDirectoryInformation, nullptr, first);
        if (!NT_SUCCESS(status))
            break; // STATUS_NO_MORE_FILES at the end
        for (ULONG offset = 0;;) {
            auto entry = reinterpret_cast<FILE_DIRECTORY_INFORMATION *>(buffer + offset);
            std::string file(entry->FileName, entry->FileNameLength);
            if (!(entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && Listed(file))
                list.push_back(sub + "\\" + file);
            else if ((entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && depth == 0)
                folders.push_back(sub + "\\" + file);
            if (!entry->NextEntryOffset)
                break;
            offset += entry->NextEntryOffset;
        }
    }
    NtClose(folder);
    for (const auto &game : folders) { // after closing: the buffer is shared
        std::vector<std::string> inside;
        ReadFolder(game, inside, depth + 1);
        std::string launcher = game + "\\default.xbe";
        bool hasLauncher = false;
        for (const auto &file : inside)
            hasLauncher |= !LessNoCase(file, launcher) && !LessNoCase(launcher, file); // the same, in any case
        if (hasLauncher)
            list.push_back(launcher);
        else
            list.insert(list.end(), inside.begin(), inside.end());
    }
    return STATUS_SUCCESS;
}

// The files in F:\games, F:\titles and F:\Applications that can be started, sorted by name, the applications after the games; a failure only when none opens.
NTSTATUS ReadList(std::vector<std::string> &list) {
    list.clear();
    NTSTATUS status = STATUS_OBJECT_PATH_NOT_FOUND;
    for (const char *sub : Folders) {
        if (NT_SUCCESS(ReadFolder(sub, list)))
            status = STATUS_SUCCESS;
    }
    std::sort(list.begin(), list.end(), [](const std::string &a, const std::string &b) {
        bool appA = IsApplication(a), appB = IsApplication(b);
        return appA != appB ? appB : LessNoCase(a, b);
    });
    return status;
}

// --- The screen --------------------------------------------------------------------------------------------------

namespace ui = xodk::ui;
namespace gamepad = xodk::input::gamepad;

constexpr float EDGE = 8, GAP = 8;          // the screen's edge to a panel, and between panels
constexpr float HEADING_H = 34, ROW_H = 22; // the heading's panel, and a row of the list
constexpr float HINTS_H = 30;               // the legend and the message under the list

ui::ListState ListScroll; // the list's scroll and selection bar

// The heading in its panel, the list in the panel under it, then the legend with the message at its right.
void Draw(const std::vector<std::string> &list, int selected, const char *message) {
    const ui::Theme &theme = ui::GetTheme();
    ui::Rect screen = ui::GetScreenArea();
    ui::BeginFrame();
    ui::Rect heading{EDGE, EDGE, screen.w - 2 * EDGE, HEADING_H};
    ui::DrawPanel(heading);
    const char *title = "OXOS TITLE LAUNCHER";
    ui::Font bold = oxos_theme::GetBoldFont();
    ui::DrawTextInFont(heading.x + (heading.w - ui::MeasureText(title, 1, bold)) / 2,
                       oxos_theme::CentreCapitals(heading.y, heading.h, oxos_theme::TITLE_TEXT_SIZE), title, ui::MakeColour(oxos_theme::LOGO_WHITE), 1, bold);
    ui::Rect panel{EDGE, heading.y + heading.h + GAP, screen.w - 2 * EDGE, screen.h - (heading.y + heading.h + GAP) - HINTS_H - EDGE};
    ui::DrawPanel(panel);
    ui::Rect area{panel.x + 8, panel.y + 8, panel.w - 16, panel.h - 16};
    ui::AsWrittenScope asWritten; // the files' names as the disk has them
    if (list.empty()) {
        ui::DrawText(area.x + 8, area.y + 4, "(no .iso, .cci or .xbe files)", theme.dimText);
    } else {
        ui::ListView rows = ui::BeginList(area, static_cast<int>(list.size()), ROW_H, selected, ListScroll);
        for (int i = 0; i < static_cast<int>(list.size()); i++) {
            if (!ui::IsRowVisible(rows, i))
                continue;
            ui::Rect row = ui::ListRow(rows, i);
            ui::DrawText(row.x + 12, oxos_theme::CentreCapitals(row.y, row.h, oxos_theme::TEXT_SIZE), ui::ShortenToWidth(list[i], row.w - 30),
                         i == selected ? theme.text : theme.dimText);
        }
        ui::EndList(rows);
    }
    float hintsY = screen.h - HINTS_H + (HINTS_H - ui::GetHintsHeight()) / 2 - EDGE / 2;
    ui::DrawHints(EDGE + 6, hintsY, {{oxos_theme::GamepadGlyph(gamepad::Button::DPAD_UP), "MOVE"}, {oxos_theme::GamepadGlyph(gamepad::Button::A), "START"}});
    if (message && message[0])
        ui::DrawText(screen.w - EDGE - 6 - ui::MeasureText(message), oxos_theme::CentreCapitals(screen.h - HINTS_H - EDGE / 2, HINTS_H, oxos_theme::TEXT_SIZE),
                     message, theme.warning);
    ui::EndFrame();
}

// Shows the message and starts the title: the screen and the USB host stop first, so nothing is left running into the title. Returns only when the launch
// failed; the screen is open again then.
void Launch(const char *path, const std::vector<std::string> &list, int selected, const char *message) {
    Draw(list, selected, message);
    ui::Close();
    (void)xodk::title::LaunchTitle(path, nullptr);
    if (ui::Open(oxos_theme::Make()))
        oxos_theme::LoadFonts();
}

[[noreturn]] void Start(const std::string &file, std::vector<std::string> &list, int selected) {
    static char message[200], path[300];
    if (HasExtension(file, ".xbe")) {
        std::snprintf(path, sizeof(path), "%s\\%s", FolderDevice, file.c_str());
        std::snprintf(message, sizeof(message), "Starting %s ...", file.c_str());
        Launch(path, list, selected, message);
    } else {
        std::snprintf(path, sizeof(path), "%s\\%s", FolderShown, file.c_str());
        xodk::title::DiscImageResult result = xodk::title::MountDiscImage(path);
        if (result == xodk::title::DiscImageResult::SUCCESS) {
            std::snprintf(message, sizeof(message), "Mounted %s, starting its title ...", file.c_str());
            Launch("\\Device\\CdRom0\\default.xbe", list, selected, message);
        }
        std::snprintf(message, sizeof(message), "Cannot mount %s: %s", file.c_str(), xodk::title::DescribeDiscImageResult(result));
    }
    // LaunchTitle returns only when the launch failed; stay on the message.
    for (;;)
        Draw(list, selected, message);
}

} // namespace

int main() {
    if (!ui::Open(oxos_theme::Make())) {
        DbgPrint("title launcher: the screen does not open\n");
        return 1;
    }
    oxos_theme::LoadFonts();
    gamepad::SetRepeat(330, 66); // a held D-pad repeats, as it did: after 20 frames, then every 4

    std::vector<std::string> list;
    static char message[120];
    NTSTATUS status = ReadList(list);
    if (!NT_SUCCESS(status)) {
        std::snprintf(message, sizeof(message), "None of F:\\games, F:\\titles, F:\\Applications opens: 0x%08lx", static_cast<unsigned long>(status));
    }

    int selected = 0;
    for (;;) {
        int count = static_cast<int>(list.size());
        for (gamepad::ButtonEvent event; gamepad::NextButtonEvent(&event);) {
            if (!event.pressed)
                continue;
            int move = event.button == gamepad::Button::DPAD_UP ? -1 : event.button == gamepad::Button::DPAD_DOWN ? 1 : 0;
            if (move && count) {
                selected = (selected + move + count) % count;
                message[0] = 0;
            }
            if (event.button == gamepad::Button::A && !event.repeat && count)
                Start(list[selected], list, selected);
        }
        Draw(list, selected, message);
    }
}
