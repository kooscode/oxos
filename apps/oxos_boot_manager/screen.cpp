// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors

// The OXOS Boot Manager's screen (screen.hpp), laid out after XODK Dash's (github.com/kooscode/xodk, sdk/tools/xodk_dash/screen.cpp, MIT) and built with
// XODK's widgets (<xodk/ui/ui.hpp>) in OXOS's theme (apps/oxos_theme): the background, the console card, the tabs joined to the panel each one fills,
// the lists, the menus of large buttons, the badges and the legend are the widgets'; what is drawn here is what the Boot Manager shows in them. The
// logo is assets/oxos_boot_manager_logo.svg, drawn into PNG files at both screen sizes (Makefile: make logo).

#include "screen.hpp"
#include "boot_manager_version.h"

#include <xodk/console/storage.hpp>
#include <xodk/graphics/canvas.hpp>
#include <xodk/graphics/image.hpp>
#include <xodk/input/gamepad.hpp>
#include <xodk/ui/ui.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>

#include "../oxos_theme/oxos_theme.hpp"

namespace boot_manager::screen {

namespace {

// The logo drawn at 480p's and 720p's sizes (assets/oxos_boot_manager_logo.svg, make logo), built into the XBE.
constexpr unsigned char LOGO_480[] = {
#embed "assets/oxos_boot_manager_logo_480.png"
};
constexpr unsigned char LOGO_720[] = {
#embed "assets/oxos_boot_manager_logo_720.png"
};

namespace canvas = xodk::graphics::canvas;
namespace ui = xodk::ui;
using Button = xodk::input::gamepad::Button;
using ui::Blend;
using ui::Colour;
using ui::Lamp;
using ui::Rect;

// --- The canvas

constexpr float HEIGHT = 480; // the widgets' screen, in its units
constexpr float LOGO_WIDTH = 640;
constexpr float LOGO_HEIGHT = 104;
// The rules beside the banner, in the logo's units: from the logo's edge to just before each diamond.
constexpr float RULE_Y = 82.2f;
constexpr float RULE_OUTER = 25.45f;
constexpr float RULE_LEFT_END = 172.03f;
constexpr float RULE_RIGHT_START = 467.98f;
// The screen's edge to the card, and the same from the tabs' panel to the other edge; the card to the tabs. Small, so the two panels take the screen's
// width (user, 2026-12-11).
constexpr float CARD_X = 8;
constexpr float CARD_GAP = 6;
// The tabs right under the logo, joined to the panel each one fills; the console card stands beside them, as tall.
constexpr float TABS_Y = 109;
constexpr float PANEL_BOTTOM = 447;
constexpr float CARD_Y = TABS_Y;
constexpr float CARD_H = PANEL_BOTTOM - TABS_Y;
constexpr float HINTS_Y = HEIGHT - 29;
constexpr float ROW_H = 24;
// A row of a list: its name and a line under it, in the small font.
constexpr float SMALLEST_ITEM_H = 28;
// A source's heading among the BOOT tab's rows.
constexpr float SOURCE_H = 22;

struct State {
    bool open = false;
    canvas::Texture *logo = nullptr;
    float width = 640;          // the screen: 640 or 854
    ui::TabsState tabs;         // the tabs' sliding light
    ui::ListState lists[TAB_COUNT]; // each tab's list: its scroll and its selection bar
};

State state;

// --- A list's rows

// A row's height: its name and the line under it in the theme's font, a unit closer than two separate lines, and a unit above and below.
float GetItemHeight()
{
    return std::max(SMALLEST_ITEM_H, 2 * ui::GetTextHeight() + 1);
}

// Where a row at y draws its name, the two lines together in the middle of the row's height.
float GetNameY(float y)
{
    return y + (GetItemHeight() - (2 * ui::GetTextHeight() - 1)) / 2;
}

// Where it draws the line under the name.
float GetDetailY(float y)
{
    return GetNameY(y) + ui::GetTextHeight() - 1;
}

// --- The logo

void DrawLogo(float t)
{
    if (state.logo == nullptr)
        return;
    const ui::Theme &theme = ui::GetTheme();
    Rect where{(state.width - LOGO_WIDTH) / 2, 2, LOGO_WIDTH, LOGO_HEIGHT};
    float fadeIn = ui::SmoothStep(t / 0.6f);
    canvas::DrawTexture(state.logo, where, Colour{1, 1, 1, fadeIn}, Blend::BLEND);
    ui::FillAcross(Rect{where.x + RULE_OUTER, where.y + RULE_Y, RULE_LEFT_END - RULE_OUTER, 1}, ui::FadeColour(theme.accentDark, fadeIn),
                   ui::FadeColour(theme.accentDark, fadeIn));
    ui::FillAcross(Rect{where.x + RULE_RIGHT_START, where.y + RULE_Y, LOGO_WIDTH - RULE_OUTER - RULE_RIGHT_START, 1}, ui::FadeColour(theme.accentDark, fadeIn),
                   ui::FadeColour(theme.accentDark, fadeIn));
}

// --- The console card, beside every tab

float CardWidth()
{
    return state.width > 700 ? 262 : 200;
}

// The tabs and their panel, right of the card.
Rect TabsArea()
{
    float x = CARD_X + CardWidth() + CARD_GAP;
    return Rect{x, TABS_Y, state.width - CARD_X - x, PANEL_BOTTOM - TABS_Y};
}

std::string FormatBytes(double bytes)
{
    char text[32];
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    while (bytes >= 1024 && unit < 4) {
        bytes /= 1024;
        unit++;
    }
    std::snprintf(text, sizeof(text), unit == 0 ? "%.0f %s" : "%.1f %s", bytes, units[unit]);
    return text;
}

// The file name of a path, "bios_v0.6.7_256k.bin".
std::string FileName(const std::string &path)
{
    size_t slash = path.find_last_of('\\');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The console card: the flashed kernel (lit when it is the one running), the active kernel and where it came from, the kernel at power up (amber when it
// is not the active one), why the last power up's image could not be used, and the drives' free space.
void DrawCard(const View &view, float slide)
{
    const ui::Theme &theme = ui::GetTheme();
    float width = CardWidth();
    float x = CARD_X - (1 - slide) * (width + 40);
    ui::Panel panel = ui::DrawPanel(Rect{x, CARD_Y, width, CARD_H});
    ui::DrawPanelHeading(panel, "KERNEL INFO");
    float y = panel.y;
    // Every line of the card a font's height and a unit apart, and a gap after each kernel, so the card is evenly filled at 480p and 720p.
    float textHeight = ui::GetTextHeight();
    float lineStep = textHeight + 1;
    // A kernel: its lamp and name, and the lines under the name; returns the y after it.
    auto status = [&](float top, std::string_view name, Lamp lamp, const std::vector<ui::StatusLine> &lines) {
        ui::DrawLamp(panel.x + 6, top + textHeight / 2, lamp);
        ui::DrawText(panel.x + 20, top, name, lamp == Lamp::OFF ? theme.dimText : theme.text);
        top += lineStep;
        for (const ui::StatusLine &line : lines) {
            ui::DrawText(panel.x + 20, top, ui::ShortenToWidth(line.text, panel.width - 20, 1, theme.font), line.colour);
            top += lineStep;
        }
        return top + 5;
    };
    const boot_data::Kernels &k = view.kernels;
    auto oxos = [](const std::string &version) {
        return version.empty() ? std::string("UNKNOWN") : "OXOS " + version;
    };
    // The kernel that started first: the one in flash, or the OXOS Loader's in its place (spec 55); active when it booted itself.
    bool fromLoader = k.bootedFrom == "loader";
    bool fromFlash = k.bootedFrom == "flash" || fromLoader;
    y = status(y, k.flashIsLoader ? "LOADER KERNEL" : "FLASHED KERNEL", fromFlash ? Lamp::ON : Lamp::OFF,
                       {ui::StatusLine{oxos(k.flashVersion), fromFlash ? theme.text : theme.dimText}});
    std::string source = k.bootedFrom == "disk"      ? "DISK"
                         : k.bootedFrom == "netboot" ? "NETBOOT"
                         : k.bootedFrom == "flash"   ? "FLASH"
                         : fromLoader                ? "OXOS LOADER"
                                                     : "UNKNOWN";
    if (k.bootedOnce)
        source += " (ONCE)";
    y = status(y, "ACTIVE KERNEL", Lamp::ON,
                       {ui::StatusLine{oxos(k.running), theme.text}, ui::StatusLine{"SOURCE: " + source, theme.accentLight}});
    // The kernel at power up is the active one when the active one came from that image, or both are the flashed kernel.
    bool same = k.diskEnabled ? k.bootedFrom == "disk" && ui::UpperCase(k.bootedFile) == ui::UpperCase(k.diskFile) : fromFlash;
    // Its version, as the active kernel's: the flashed kernel's, or the default image's (its file name when it is not among the images).
    std::string atPowerUp = oxos(k.flashVersion);
    if (k.diskEnabled) {
        atPowerUp = FileName(k.diskFile);
        for (const boot_data::Image &image : view.images) {
            if (ui::UpperCase(image.path) == ui::UpperCase(k.diskFile))
                atPowerUp = oxos(image.version);
        }
    }
    y = status(y, "POWER UP KERNEL", same ? Lamp::ON : Lamp::WAITING,
                       {ui::StatusLine{atPowerUp, same ? theme.text : theme.warning},
                        ui::StatusLine{k.diskEnabled ? "SOURCE: DISK" : "SOURCE: FLASH", same ? theme.accentLight : theme.warning}});
    if (!k.problem.empty()) {
        size_t colon = k.problem.rfind(": ");
        std::string reason = colon == std::string::npos ? k.problem : k.problem.substr(colon + 2);
        std::vector<ui::StatusLine> lines;
        for (const std::string &line : ui::WrapText("IMAGE NOT USED: " + reason, static_cast<size_t>((panel.width - 22) / 8)))
            lines.push_back(ui::StatusLine{line, theme.error});
        y = status(y, "LAST POWER UP", Lamp::FAILED, lines);
    }
    // The console: a label and its value on each line.
    ui::DrawHeading(panel.x, y, panel.width, "CONSOLE INFO");
    y += ui::GetHeadingHeight() + 5;
    const boot_data::Console &c = view.console;
    // The lines' step and the values' column follow the theme's font: its height, and the longest label, ENCODER.
    float valueX = ui::MeasureText("ENCODER") + 8;
    auto info = [&](const char *label, const std::string &value) {
        ui::DrawText(panel.x, y, label, theme.dimText);
        ui::DrawText(panel.x + valueX, y, ui::ShortenToWidth(value, panel.width - valueX, 1, theme.font), theme.text);
        y += lineStep;
    };
    info("MEMORY", c.memoryMb ? std::to_string(c.memoryMb) + " MB" : std::string("UNKNOWN"));
    if (c.hasTemperatures)
        info("TEMP", "CPU " + std::to_string(c.cpuTemperature) + "C MB " + std::to_string(c.boardTemperature) + "C");
    info("ENCODER", c.video);
    info("AV", c.avCable);
    info("VIDEO", c.tvStandard);
    info("REGION", c.region);
    y += 3;
    for (const char *drive : {"C:\\", "E:\\", "F:\\", "G:\\"}) {
        if (y > CARD_Y + CARD_H - textHeight)
            break;
        if (!xodk::console::storage::IsDriveMounted(drive[0]))
            continue;
        std::optional<xodk::console::storage::DriveSpace> space = xodk::console::storage::GetDriveSpace(drive);
        if (!space)
            continue;
        std::string free = FormatBytes(static_cast<double>(space->freeBytes)) + " FREE";
        ui::DrawText(panel.x, y, std::string(1, drive[0]), theme.text);
        // Every drive's bar as wide as the others: the room left of the widest free space there can be.
        float barX = panel.x + ui::MeasureText("W") + 6;
        float barWidth = panel.x + panel.width - ui::MeasureText("1023.9 MB FREE") - 8 - barX;
        double used = space->totalBytes > 0 ? 1.0 - static_cast<double>(space->freeBytes) / static_cast<double>(space->totalBytes) : 0;
        ui::DrawProgressBar(Rect{barX, y + (textHeight - 7) / 2, barWidth, 7}, static_cast<float>(used), used > 0.9);
        ui::DrawText(panel.x + panel.width - ui::MeasureText(free), y, free, theme.dimText);
        y += lineStep;
    }
}

// --- What the lists' rows are made of

// A badge at a row's right, its right edge at *right, which moves left past it for the next one.
// A badge with its right end at *right, in the middle of row's height; *right moves left of it.
void DrawBadgeAtRight(float *right, const Rect &row, const std::string &text, Colour colour)
{
    float width = ui::MeasureBadge(text);
    ui::DrawBadge(*right - width, ui::CentreIn(row, ui::GetBadgeHeight()), text, colour);
    *right -= width + 6;
}

// APPLY and RESET side by side; highlighted is the lit column, -1 for none.
void DrawApplyReset(float x, float y, float width, int highlighted)
{
    float half = (width - 10) / 2;
    ui::DrawBoxButton(Rect{x, y, half, ROW_H + 4}, "APPLY", highlighted == FIRST_COLUMN);
    ui::DrawBoxButton(Rect{x + half + 10, y, half, ROW_H + 4}, "RESET", highlighted == SECOND_COLUMN);
}

// --- The BOOT tab: the kernel in flash and the OXOS images on the disk, by source

void DrawKernelsTab(const View &view, const Rect &panel)
{
    const ui::Theme &theme = ui::GetTheme();
    float inner = panel.x + 14;
    float innerWidth = panel.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    int count = CountKernelRows(view);
    int selected = std::clamp(view.kernelSelected, 0, std::max(0, count - 1));
    // A heading's row is lower than a kernel's.
    std::vector<float> heights;
    for (const KernelRow &row : view.kernelRows)
        heights.push_back(row.heading ? SOURCE_H : GetItemHeight());
    ui::ListView rows = ui::BeginList(Rect{inner, panel.y + 8, innerWidth, panel.h - 16}, heights, selected, state.lists[static_cast<int>(Tab::BOOT)]);
    for (int index = 0; index < count; index++) {
        if (!ui::IsRowVisible(rows, index))
            continue;
        const KernelRow &row = view.kernelRows[static_cast<size_t>(index)];
        Rect place = ui::ListRow(rows, index);
        float y = place.y;
        if (row.heading) {
            ui::DrawSectionHeading(place.x, y + SOURCE_H - ui::SECTION_HEIGHT - 2, place.w, row.label, "",
                                   std::to_string(row.count) + (row.count == 1 ? " KERNEL" : " KERNELS"));
            continue;
        }
        const boot_data::Image *image = RowImage(view, index);
        bool isDefault = IsDefault(view, index);
        ui::DrawLamp(inner + 16, y + GetItemHeight() / 2, isDefault ? Lamp::ON : Lamp::OFF);
        std::string version = image ? image->version : view.kernels.flashVersion;
        std::string name = "OXOS " + (version.empty() ? std::string("?") : version);
        ui::DrawText(inner + 28, GetNameY(y), ui::ShortenText(name, static_cast<size_t>(std::max(1.0f, (innerWidth - 150) / 8))), theme.text);
        // The badges at the right: the default (green), the active one.
        float right = place.x + place.w - 4;
        if (isDefault)
            DrawBadgeAtRight(&right, place, "DEFAULT", theme.accent);
        if (IsBooted(view, index))
            DrawBadgeAtRight(&right, place, "ACTIVE", theme.accentLight);
        std::string detail = image ? image->name : std::string(view.kernels.flashIsLoader ? "kernel in the OXOS Loader" : "kernel saved in flash");
        ui::DrawTextAsWritten(inner + 28, GetDetailY(y), ui::ShortenText(detail, room - 6), theme.dimText);
    }
    ui::EndList(rows);
}

// --- The LIVE UPDATE tab: OXOS's releases on GitHub, newest first, as the BOOT tab lists the kernels

// The release's number without a build's flavour ("0.6.7+kfds": "0.6.7").
std::string ReleaseOf(const std::string &version)
{
    return version.substr(0, version.find('+'));
}

void DrawLiveUpdateTab(const View &view, const Rect &panel)
{
    const ui::Theme &theme = ui::GetTheme();
    float t = ui::GetTime();
    float inner = panel.x + 14;
    float innerWidth = panel.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    const live_update::Status &update = view.update;
    ui::DrawHeading(inner, panel.y + 4, innerWidth, "OXOS RELEASES ON GITHUB  " + std::to_string(update.releases.size()));
    float top = panel.y + 6 + ui::HEADING_HEIGHT + 4;
    // Checking GitHub, or why it failed (Y checks again).
    if (update.list == live_update::ListStage::IDLE || update.list == live_update::ListStage::LISTING) {
        int dots = static_cast<int>(t * 3) % 4;
        ui::DrawCentredText(inner + innerWidth / 2, top + 40,
                            "CHECKING GITHUB RELEASES" + std::string(static_cast<size_t>(dots), '.') + std::string(static_cast<size_t>(3 - dots), ' '),
                            theme.dimText);
        return;
    }
    if (update.list == live_update::ListStage::FAILED) {
        float y = top + 40;
        for (const std::string &line : ui::WrapText(update.listError, room)) {
            ui::DrawCentredText(inner + innerWidth / 2, y, line, theme.warning);
            y += 11;
        }
        ui::DrawCentredText(inner + innerWidth / 2, y + 10, ui::ShortenText("CHECK THE NETWORK CABLE, THEN Y TO TRY AGAIN", room), theme.dimText);
        return;
    }
    if (update.releases.empty()) {
        ui::DrawCentredText(inner + innerWidth / 2, top + 40, "NO RELEASES FOUND", theme.dimText);
        return;
    }
    int count = static_cast<int>(update.releases.size());
    int selected = std::clamp(view.updateSelected, 0, count - 1);
    // The newest full release (not a pre-release).
    int newest = -1;
    for (int index = 0; index < count && newest < 0; index++) {
        if (!update.releases[static_cast<size_t>(index)].prerelease)
            newest = index;
    }
    ui::ListView rows = ui::BeginList(Rect{inner, top, innerWidth, panel.y + panel.h - 8 - top}, count, GetItemHeight(), selected,
                                      state.lists[static_cast<int>(Tab::LIVE_UPDATE)]);
    for (int index = 0; index < count; index++) {
        if (!ui::IsRowVisible(rows, index))
            continue;
        const live_update::Release &release = update.releases[static_cast<size_t>(index)];
        Rect place = ui::ListRow(rows, index);
        float y = place.y;
        bool installable = IsInstallable(release);
        ui::DrawLamp(inner + 16, y + GetItemHeight() / 2, IsRunning(view, release) ? Lamp::ON : Lamp::OFF);
        std::string name = "OXOS " + release.version;
        ui::DrawText(inner + 28, GetNameY(y), ui::ShortenText(name, static_cast<size_t>(std::max(1.0f, (innerWidth - 200) / 8))),
                             installable ? theme.text : theme.dimText);
        float right = place.x + place.w - 4;
        if (index == newest)
            DrawBadgeAtRight(&right, place, "NEWEST", theme.accent);
        if (release.prerelease)
            DrawBadgeAtRight(&right, place, "PRE-RELEASE", theme.warning);
        if (IsRunning(view, release))
            DrawBadgeAtRight(&right, place, "ACTIVE", theme.accentLight);
        else if (IsOnDisk(view, release))
            DrawBadgeAtRight(&right, place, "ON DISK", theme.accentLight);
        // Older than Kernel From Disk: only a reflash installs it.
        std::string detail = release.date + "  " + FormatBytes(static_cast<double>(release.zipBytes)) + (installable ? "" : "  flash only");
        ui::DrawTextAsWritten(inner + 28, GetDetailY(y), ui::ShortenText(detail, room - 6),
                              installable ? theme.accentLight : ui::FadeColour(theme.dimText, 0.6f));
    }
    ui::EndList(rows);
}

// --- The SETTINGS and EXTENSIONS tabs: switches with ON and OFF, APPLY and RESET while a change is pending

void DrawSwitchTab(Tab tab, const SwitchList &list, const char *heading, const char *empty, const Rect &panel)
{
    const ui::Theme &theme = ui::GetTheme();
    float inner = panel.x + 14;
    float innerWidth = panel.w - 30;
    ui::DrawHeading(inner, panel.y + 4, innerWidth, std::string(heading) + "  " + std::to_string(list.rows.size()));
    float top = panel.y + 6 + ui::HEADING_HEIGHT + 4;
    if (list.rows.empty()) {
        ui::DrawCentredText(inner + innerWidth / 2, top + 40, empty, theme.dimText);
        return;
    }
    bool pending = HasChanges(list);
    float bottom = panel.y + panel.h - 8 - (pending ? ROW_H + 14 : 0);
    int count = static_cast<int>(list.rows.size());
    int selected = std::clamp(list.selected, 0, pending ? count : count - 1);
    float radiosWidth = 2 * (12 + 5 + 14) + ui::MeasureText("ON") + ui::MeasureText("OFF");
    ui::ListView rows = ui::BeginList(Rect{inner, top, innerWidth, bottom - top}, count, GetItemHeight(), selected < count ? selected : -1,
                                      state.lists[static_cast<int>(tab)]);
    for (int row = 0; row < count; row++) {
        if (!ui::IsRowVisible(rows, row))
            continue;
        const boot_data::Switch &item = list.rows[static_cast<size_t>(row)];
        // The ON / OFF radios at the row's right, clear of the scrollbar when the list scrolls (the row then stops short of it).
        Rect place = ui::ListRow(rows, row);
        float y = place.y;
        float radiosX = place.x + place.w - radiosWidth + 10;
        // A switch whose row it needs is off: greyed out and shown OFF (the file keeps its value for when that row is on again). A selector's lamp is lit
        // while it is usable: it always has a value.
        bool usable = IsUsable(list, row);
        bool selector = !item.choices.empty();
        int wanted = list.wanted[static_cast<size_t>(row)];
        bool lit = (selector || item.value != 0) && usable;
        bool on = wanted != 0 && usable;
        ui::DrawLamp(inner + 16, y + GetItemHeight() / 2, lit ? Lamp::ON : Lamp::OFF);
        // A selector at the row's right: its value between arrows, placed by its widest choice so the name's room does not change as it steps.
        float selectorWidth = 0;
        for (const std::string &text : item.shown)
            selectorWidth = std::max(selectorWidth, ui::MeasureSelector(text));
        float controlsX = selector ? place.x + place.w - selectorWidth : radiosX;
        float nameRoom = controlsX - (inner + 28) - 8;
        float nameY = item.detail.empty() ? y + (GetItemHeight() - ui::GetTextHeight()) / 2 : GetNameY(y);
        size_t nameChars = static_cast<size_t>(std::max(1.0f, nameRoom / 8));
        Colour greyed = ui::FadeColour(theme.dimText, 0.5f);
        ui::DrawText(inner + 28, nameY, ui::ShortenText(item.label, nameChars), usable ? (lit ? theme.text : theme.dimText) : greyed);
        if (selector) {
            const std::string &text = item.shown[static_cast<size_t>(wanted)];
            int last = static_cast<int>(item.shown.size()) - 1;
            ui::DrawSelector(place.x + place.w - ui::MeasureSelector(text), ui::CentreIn(place, ui::GetSelectorHeight()), text,
                             usable && wanted > 0, usable && wanted < last, usable ? std::nullopt : std::optional<Colour>(greyed));
        } else {
            int highlighted = row == selected && usable ? list.column : -1;
            float radioX = ui::DrawRadio(radiosX, ui::CentreIn(place, ui::GetTextHeight()), "ON", on, highlighted == FIRST_COLUMN, usable, true);
            ui::DrawRadio(radioX, ui::CentreIn(place, ui::GetTextHeight()), "OFF", !on, highlighted == SECOND_COLUMN, usable, false);
        }
        ui::DrawTextAsWritten(inner + 28, GetDetailY(y), ui::ShortenText(item.detail, nameChars), usable ? (lit ? theme.accentLight : theme.dimText) : greyed);
    }
    ui::EndList(rows);
    if (pending)
        DrawApplyReset(inner + 8, bottom + 6, innerWidth - 8, selected == count ? list.column : -1);
}

// --- The UDMA tab: the hard disk's UDMA modes, as the BOOT tab lists the kernels (the lamp and ENABLED on the mode a power up switches to, ACTIVE on
// the one running, DEFAULT on the stock UDMA 2), each with its test's rates once it passed, else UNAVAILABLE until tested or UNSUPPORTED; below them the check
// box for UDMA 6 and START TEST (spec/oxos_internal/57 §10)

// A test's rates as the row shows them, whole MB/s: "W:86MB/s R:88MB/s".
std::string FormatRates(const oxos::disk_udma::MODE_RESULT &result)
{
    return "W:" + std::to_string((result.WriteTenths + 5) / 10) + "MB/s R:" + std::to_string((result.ReadTenths + 5) / 10) + "MB/s";
}

// The line under a mode: a supported one's test rates (none for the stock UDMA 2 untested); an untested one's UNAVAILABLE - PLEASE RUN TEST; one whose
// test did not pass UNSUPPORTED, with why or the rates it measured.
std::string UdmaDetail(const udma::Status &udma, uint32_t mode)
{
    using oxos::disk_udma::MODE_STATUS;
    const oxos::disk_udma::MODE_RESULT &result = udma.results[mode];
    bool measured = result.ReadTenths || result.WriteTenths;
    if (oxos::disk_udma::IsChoosable(mode, udma.results))
        return measured ? FormatRates(result) : "";
    if (result.Status == MODE_STATUS::FROZE)
        return "UNSUPPORTED: FROZE";
    if (result.Status == MODE_STATUS::NOT_OFFERED)
        return "UNSUPPORTED BY THE DISK";
    if (result.Status == MODE_STATUS::NOT_TESTED)
        return "UNAVAILABLE - PLEASE RUN TEST";
    if (measured)
        return "UNSUPPORTED " + FormatRates(result);
    return "UNSUPPORTED: TEST FAILED"; // the disk refused the mode, or a check read failed or differed before the file test
}

// The line under a mode that can't be chosen: grey while untested, yellow when UNSUPPORTED (slower than a lower mode, or not offered by the disk), red
// when its test failed or the console froze in it.
Colour UdmaUnsupportedColour(const udma::Status &udma, uint32_t mode)
{
    using oxos::disk_udma::MODE_STATUS;
    const ui::Theme &theme = ui::GetTheme();
    MODE_STATUS status = udma.results[mode].Status;
    if (status == MODE_STATUS::FAILED || status == MODE_STATUS::FROZE)
        return ui::FadeColour(theme.error, 0.85f);
    if (status == MODE_STATUS::SLOWER || status == MODE_STATUS::NOT_OFFERED)
        return ui::FadeColour(theme.warning, 0.85f);
    return ui::FadeColour(theme.dimText, 0.6f);
}

void DrawUdmaTab(const View &view, const Rect &panel)
{
    const ui::Theme &theme = ui::GetTheme();
    const udma::Status &udma = view.udma;
    float inner = panel.x + 14;
    float innerWidth = panel.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    float top = panel.y + 8;
    // The disk, as the BOOT tab heads each source: its name, a rule, its model at the right.
    std::string model = udma.model.empty() ? std::string("THE DISK DIDN'T ANSWER") : udma.model;
    ui::DrawSectionHeading(inner, top + 3, innerWidth, "HARD DISK", "", ui::ShortenText(model, room > 14 ? room - 14 : 1));
    if (!udma.diskKnown)
        return;
    // One list: the modes, the check box, START TEST, each row its own height. The button is lit when selected, with no bar behind it.
    std::vector<float> heights(static_cast<size_t>(udma::MODE_ROWS), GetItemHeight());
    heights.push_back(24);
    heights.push_back(ROW_H + 10);
    float listTop = top + 18;
    ui::ListView rows = ui::BeginList(Rect{inner + 10, listTop, innerWidth - 10, panel.y + panel.h - 8 - listTop}, heights,
                                      view.udmaSelected == UDMA_START_ROW ? -1 : view.udmaSelected, state.lists[static_cast<int>(Tab::UDMA)]);
    for (int row = 0; row < udma::MODE_ROWS; row++) {
        Rect place = ui::ListRow(rows, row);
        float y = place.y;
        uint32_t mode = udma::FIRST_MODE + static_cast<uint32_t>(row);
        bool supported = oxos::disk_udma::IsChoosable(mode, udma.results);
        bool powerUp = udma.setting == mode;
        ui::DrawLamp(place.x + 16, y + GetItemHeight() / 2, powerUp ? Lamp::ON : Lamp::OFF);
        // An unsupported mode (untested, failed, froze, slower, not offered) is greyed out: the cursor passes it by.
        ui::DrawText(place.x + 28, GetNameY(y), "UDMA " + std::to_string(mode), supported ? theme.text : ui::FadeColour(theme.dimText, 0.6f));
        // The badges at the right, level with the name: ENABLED (master_udma, the mode a power up switches to: green while it is the one running, grey
        // when another is, as in safe mode, which stays at UDMA 2), ACTIVE (the mode running now), DEFAULT (always UDMA 2, the stock mode). The lamp lit is
        // the enabled mode.
        float right = place.x + place.w - 4;
        if (powerUp)
            DrawBadgeAtRight(&right, place, "ENABLED", udma.runningMode == mode ? theme.accent : theme.metal);
        if (udma.runningMode == mode)
            DrawBadgeAtRight(&right, place, "ACTIVE", theme.accentLight);
        if (mode == oxos::disk_udma::STOCK_MODE)
            DrawBadgeAtRight(&right, place, "DEFAULT", theme.metal);
        size_t detailRoom = static_cast<size_t>(std::max(1.0f, (place.w - 28 - 4) / 8));
        ui::DrawTextAsWritten(place.x + 28, GetDetailY(y), ui::ShortenText(UdmaDetail(udma, mode), detailRoom),
                      supported ? theme.dimText : UdmaUnsupportedColour(udma, mode)); // its rates are "MB/s"
    }
    // The check box, always there and unticked at the start: START TEST also tests UDMA 6, last, even when the disk does not list it or refused it before
    // (an IDE adapter may list less than it takes).
    Rect box = ui::ListRow(rows, UDMA_SIX_ROW);
    ui::DrawCheckBox(box.x + 10, box.y + 8, "ALSO TEST UDMA 6 (MAY HANG THE CONSOLE)", view.udmaTestSix, false, true, theme.warning);
    Rect button = ui::ListRow(rows, UDMA_START_ROW);
    ui::DrawBoxButton(Rect{button.x, button.y + 4, button.w, ROW_H + 4}, "START TEST", view.udmaSelected == UDMA_START_ROW);
    ui::EndList(rows);
}

// --- The tabs and the legend

const char *TabName(Tab tab)
{
    switch (tab) {
    case Tab::BOOT:
        return "BOOT";
    case Tab::LIVE_UPDATE:
        return "UPDATE"; // the Live Update tab: its label is short so that every tab's label fits (user, 2026-12-11)
    case Tab::SETTINGS:
        return "SETTINGS";
    case Tab::UDMA:
        return "UDMA";
    case Tab::EXTENSIONS:
        return "EXTENSIONS";
    case Tab::TOOLS:
        return "TOOLS";
    case Tab::EXIT:
        return "EXIT";
    }
    return "";
}

// The tabs, joined to the panel each one fills; returns the panel's rectangle.
Rect DrawTabs(const View &view)
{
    std::vector<std::string> labels;
    for (int index = 0; index < TAB_COUNT; index++)
        labels.push_back(TabName(static_cast<Tab>(index)));
    return ui::DrawTabs(TabsArea(), labels, static_cast<int>(view.tab), state.tabs).rect;
}

ui::Hint MakeHint(Button button, const std::string &label)
{
    return ui::Hint{oxos_theme::GamepadGlyph(button), label};
}

// The legend: the triggers switch tabs, what A (and X, Y) do on the tab, BACK reboots; the Boot Manager's version at the right. During an install only
// what B does.
void DrawLegend(const View &view)
{
    std::vector<ui::Hint> hints;
    hints.push_back(ui::GetTabsHint());
    if (view.tab == Tab::BOOT) {
        const boot_data::Image *image = RowImage(view, view.kernelSelected);
        if (!IsDefault(view, view.kernelSelected))
            hints.push_back(MakeHint(Button::A, "SET AS DEFAULT"));
        hints.push_back(MakeHint(Button::X, "BOOT ONCE"));
        if (image && !IsDefault(view, view.kernelSelected))
            hints.push_back(MakeHint(Button::Y, "DELETE"));
    } else if (view.tab == Tab::LIVE_UPDATE) {
        const std::vector<live_update::Release> &releases = view.update.releases;
        int selected = view.updateSelected;
        bool listed = view.update.list == live_update::ListStage::LISTED;
        if (listed && selected >= 0 && selected < static_cast<int>(releases.size()) && IsInstallable(releases[static_cast<size_t>(selected)])) {
            const live_update::Release &release = releases[static_cast<size_t>(selected)];
            hints.push_back(MakeHint(Button::A, IsRunning(view, release) || IsOnDisk(view, release) ? "REINSTALL" : "INSTALL"));
        }
        if (view.update.list == live_update::ListStage::LISTED || view.update.list == live_update::ListStage::FAILED)
            hints.push_back(MakeHint(Button::Y, "REFRESH"));
    } else if (view.tab == Tab::TOOLS) {
        hints.push_back(MakeHint(Button::A, "LAUNCH"));
    } else if (view.tab == Tab::UDMA) {
        uint32_t mode = udma::FIRST_MODE + static_cast<uint32_t>(view.udmaSelected);
        if (view.udmaSelected == UDMA_START_ROW)
            hints.push_back(MakeHint(Button::A, "START TEST"));
        else if (view.udmaSelected == UDMA_SIX_ROW)
            hints.push_back(MakeHint(Button::A, view.udmaTestSix ? "UNTICK" : "TICK"));
        else if (view.udma.setting != mode)
            hints.push_back(MakeHint(Button::A, "ENABLE"));
    } else {
        hints.push_back(MakeHint(Button::A, "SELECT"));
    }
    hints.push_back(MakeHint(Button::BACK, "REBOOT"));
    float x = ui::DrawHints(CARD_X + 6, HINTS_Y, hints);
    // The Boot Manager's version at the right, under the tabs' panel, where the hints leave room for it (not always at 480p).
    std::string version = std::string("BOOT MANAGER ") + OXOS_BOOT_MANAGER_VERSION;
    Rect area = TabsArea();
    float versionX = area.x + area.w - ui::MeasureText(version);
    if (versionX > x)
        ui::DrawText(versionX, HINTS_Y + 5, version, ui::FadeColour(ui::GetTheme().accent, 0.6f));
}

// --- The TOOLS and EXIT tabs: large buttons, the selected one lit with a sweeping shine

const char *ToolName(Tool tool)
{
    switch (tool) {
    case Tool::XODK_DASH:
        return "FTP (XODK DASH)";
    case Tool::DISK_CHECK:
        return "HARD DISK CHECKER";
    }
    return "";
}

const char *ExitActionName(ExitAction action)
{
    switch (action) {
    case ExitAction::REBOOT:
        return "REBOOT";
    case ExitAction::POWER_OFF:
        return "POWER OFF";
    }
    return "";
}

// The tab's menu of large buttons, in the middle of the panel.
void DrawButtons(const Rect &panel, const std::vector<std::string> &items, const ui::MenuState &menu)
{
    ui::DrawMenu(Rect{panel.x + 30, panel.y + 12, panel.w - 60, panel.h - 24}, items, menu);
}

// The logo drawn at the screen's resolution, so it stays sharp at 720p.
void MakeLogo(int outputHeight)
{
    bool large = outputHeight > static_cast<int>(HEIGHT);
    xodk::graphics::image::Image image;
    xodk::graphics::image::LoadResult loaded = large ? xodk::graphics::image::LoadFromMemory(LOGO_720, sizeof(LOGO_720), &image)
                                                     : xodk::graphics::image::LoadFromMemory(LOGO_480, sizeof(LOGO_480), &image);
    if (loaded != xodk::graphics::image::LoadResult::SUCCESS)
        return;
    state.logo = canvas::CreateTexture(static_cast<int>(image.width), static_cast<int>(image.height), image.pixels.data(), canvas::Filter::LINEAR);
}

} // namespace

// --- The view

bool IsUsable(const SwitchList &list, int row)
{
    if (row < 0 || row >= static_cast<int>(list.rows.size()))
        return false;
    int needs = list.rows[static_cast<size_t>(row)].needs;
    return needs < 0 || needs >= static_cast<int>(list.wanted.size()) || list.wanted[static_cast<size_t>(needs)] != 0;
}

bool HasChanges(const SwitchList &list)
{
    for (size_t index = 0; index < list.rows.size() && index < list.wanted.size(); index++) {
        if (list.wanted[index] != list.rows[index].value)
            return true;
    }
    return false;
}

void BuildKernelRows(View &view)
{
    view.kernelRows.clear();
    view.kernelRows.push_back(KernelRow{true, "CONSOLE FLASH", 1, -1});
    view.kernelRows.push_back(KernelRow{false, "", 0, -1});
    std::string folder = "\x01"; // no folder yet
    for (size_t index = 0; index < view.images.size(); index++) {
        const boot_data::Image &image = view.images[index];
        if (image.folder != folder) {
            folder = image.folder;
            std::string label = folder.empty()                                 ? std::string("HDD KERNELS")
                                : ui::UpperCase(folder) == "SERIAL_DEBUG_BIOS" ? std::string("HDD KERNELS (SERIAL)")
                                                                               : "HDD KERNELS (" + ui::UpperCase(folder) + ")";
            view.kernelRows.push_back(KernelRow{true, label, 0, -1});
        }
        // The heading counts its kernels.
        for (size_t back = view.kernelRows.size(); back-- > 0;) {
            if (view.kernelRows[back].heading) {
                view.kernelRows[back].count++;
                break;
            }
        }
        view.kernelRows.push_back(KernelRow{false, "", 0, static_cast<int>(index)});
    }
}

const boot_data::Image *RowImage(const View &view, int row)
{
    if (row < 0 || row >= CountKernelRows(view))
        return nullptr;
    const KernelRow &kernel = view.kernelRows[static_cast<size_t>(row)];
    return kernel.heading || kernel.image < 0 ? nullptr : &view.images[static_cast<size_t>(kernel.image)];
}

int CountKernelRows(const View &view)
{
    return static_cast<int>(view.kernelRows.size());
}

std::vector<bool> FindKernelRows(const View &view)
{
    std::vector<bool> selectable;
    for (const KernelRow &row : view.kernelRows)
        selectable.push_back(!row.heading);
    return selectable;
}

std::vector<bool> FindUdmaRows(const View &view)
{
    std::vector<bool> selectable;
    for (int row = 0; row < udma::MODE_ROWS; row++)
        selectable.push_back(oxos::disk_udma::IsChoosable(udma::FIRST_MODE + static_cast<uint32_t>(row), view.udma.results));
    selectable.push_back(true); // the check box
    selectable.push_back(true); // START TEST
    return selectable;
}

bool IsDefault(const View &view, int row)
{
    if (row < 0 || row >= CountKernelRows(view) || view.kernelRows[static_cast<size_t>(row)].heading)
        return false;
    const boot_data::Image *image = RowImage(view, row);
    return image ? view.kernels.diskEnabled && ui::UpperCase(image->path) == ui::UpperCase(view.kernels.diskFile) : !view.kernels.diskEnabled;
}

bool IsInstallable(const live_update::Release &release)
{
    return !boot_data::IsOlder(boot_data::ParseVersion(release.version), boot_data::ParseVersion(live_update::FIRST_DISK_RELEASE));
}

bool IsOnDisk(const View &view, const live_update::Release &release)
{
    for (const boot_data::Image &image : view.images) {
        if (ReleaseOf(image.version) == release.version)
            return true;
    }
    return false;
}

bool IsRunning(const View &view, const live_update::Release &release)
{
    return ReleaseOf(view.kernels.running) == release.version;
}

bool IsBooted(const View &view, int row)
{
    if (row < 0 || row >= CountKernelRows(view) || view.kernelRows[static_cast<size_t>(row)].heading)
        return false;
    const boot_data::Image *image = RowImage(view, row);
    if (view.kernels.bootedFrom == "disk")
        return image && ui::UpperCase(image->path) == ui::UpperCase(view.kernels.bootedFile);
    return !image && (view.kernels.bootedFrom == "flash" || view.kernels.bootedFrom == "loader");
}

// --- Opening and closing

Rect GetDialogArea()
{
    return ui::GetTabsPanelArea(TabsArea());
}

ui::Point GetLegendPoint()
{
    return ui::Point{CARD_X + 6, HINTS_Y};
}

bool Open()
{
    if (!ui::Open(oxos_theme::Make()))
        return false;
    oxos_theme::LoadFonts();
    state.open = true;
    state.width = ui::GetScreenArea().w;
    MakeLogo(canvas::GetOutputHeight());
    return true;
}

void Close()
{
    canvas::DestroyTexture(state.logo);
    state.logo = nullptr;
    ui::Close();
    state.open = false;
}

bool IsOpen()
{
    return state.open;
}

// --- Drawing

void DrawBehind(const View &view)
{
    float t = ui::GetTime();
    DrawLogo(t);
    Rect panel = DrawTabs(view);
    DrawCard(view, ui::SmoothStep((t - 0.15f) / 0.45f));
    if (view.tab == Tab::BOOT)
        DrawKernelsTab(view, panel);
    else if (view.tab == Tab::LIVE_UPDATE)
        DrawLiveUpdateTab(view, panel);
    else if (view.tab == Tab::SETTINGS)
        DrawSwitchTab(Tab::SETTINGS, view.settings, "SETTINGS", "COULDN'T READ OXOS_SETTINGS.INI", panel);
    else if (view.tab == Tab::UDMA)
        DrawUdmaTab(view, panel);
    else if (view.tab == Tab::EXTENSIONS)
        DrawSwitchTab(Tab::EXTENSIONS, view.extensions, "EXTENSIONS", "NO EXTENSIONS IN OXOS_EXTENSIONS.INI", panel);
    else if (view.tab == Tab::TOOLS)
        DrawButtons(panel, {ToolName(Tool::XODK_DASH), ToolName(Tool::DISK_CHECK)}, view.toolMenu);
    else
        DrawButtons(panel, {ExitActionName(ExitAction::REBOOT), ExitActionName(ExitAction::POWER_OFF)}, view.exitMenu);
}

void Draw(const View &view)
{
    if (!IsOpen())
        return;
    ui::BeginFrame();
    DrawBehind(view);
    DrawLegend(view);
    ui::EndFrame();
}

} // namespace boot_manager::screen
