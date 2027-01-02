// oxos_boot_manager.xbe: the OXOS Boot Manager (spec/oxos_internal/54 §12, phase 2; spec/oxos_internal/39), C:\OXOS\apps\oxos_boot_manager.xbe. Safe mode (B
// held at power-on) starts it in place of the dashboard; the dashboards can start it like any app. It looks and works as XODK Dash does, on the same
// widgets (xodk::ui, in OXOS's theme): the triggers switch tabs, the D-pad or the left stick moves, A selects, BACK reboots.
//
// BOOT: the flashed kernel and the OXOS BIOS images in C:\OXOS\bios\ and C:\OXOS\bios\serial_debug_bios\, by source; A makes one the default
// (oxos_settings.ini's [kernel_from_disk]), X boots it once (C:\OXOS\cache\oxos_boot_once.txt, which the kernel in flash reads and deletes at the next
// power-on), Y deletes an image. A kernel older than this release gets every extension turned off first (user, 2026-12-05: they may need what it lacks).
// LIVE UPDATE: OXOS's releases on GitHub (live_update.hpp); A installs one: downloaded, C:\OXOS backed up to C:\oxos_backup.zip, the release unpacked
// over it (every setting back to the release's) and its kernel made the default.
// SETTINGS and EXTENSIONS: switches with ON and OFF, saved with APPLY. TOOLS: starts XODK Dash, which has the FTP server, or the disk check app. EXIT:
// reboot, power off.
// UDMA (spec/oxos_internal/57 §10): the hard disk's UDMA modes, as BOOT lists the kernels; START TEST tests them (UDMA 6 only when its box is ticked), A
// enables a supported one ([compatibility] master_udma, used from the next power up).
#include <oxos_kernel.h>
#include <xodk/console/storage.hpp>
#include <xodk/input/gamepad.hpp>
#include <xodk/title/title.hpp>
#include <xodk/ui/ui.hpp>

#include "boot_data.hpp"
#include "boot_manager_version.h"
#include "live_update.hpp"
#include "screen.hpp"
#include "udma_tab.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace boot_manager;
namespace gamepad = xodk::input::gamepad;
namespace ui = xodk::ui;
using gamepad::Button;
using ui::Direction;

// A tool of the TOOLS tab: its name as its messages say it, and its XBE.
struct ToolApp {
    const char *name;
    const char *path;
};
constexpr ToolApp TOOLS[screen::TOOL_COUNT] = {
    {"XODK Dash", "C:\\OXOS\\apps\\xodk_dash.xbe"},
    {"Hard Disk Checker", "C:\\OXOS\\apps\\oxos_disk_check.xbe"},
};

uint64_t Ticks()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// --- Questions and notices: the widgets' dialogs over the screen

// The screen under a dialog or the launch animation.
ui::DrawBehind Behind(const screen::View &view)
{
    return [&view] {
        screen::DrawBehind(view);
    };
}

ui::Dialog MakeDialog(ui::DialogKind kind, const std::string &title, const std::string &detail, const std::string &alert)
{
    ui::Dialog dialog;
    dialog.kind = kind;
    dialog.title = title;
    dialog.detail = detail;
    dialog.alert = alert;
    dialog.legend = screen::GetLegendPoint(); // its hints stand where the screen's legend does
    return dialog;
}

// Asks question (detail and an amber warning under it, when given) over the tab until A (yes, true) or B (no) is pressed. Without a screen: no.
bool Confirm(const screen::View &view, const std::string &question, const std::string &detail = {}, const std::string &warning = {})
{
    return screen::IsOpen() && ui::Ask(MakeDialog(ui::DialogKind::QUESTION, question, detail, warning), Behind(view), screen::GetDialogArea());
}

// Shows text (with detail under it) over the tab until A or B closes it.
void Notify(const screen::View &view, const std::string &text, const std::string &detail = {}, const std::string &warning = {})
{
    if (screen::IsOpen())
        ui::Notify(MakeDialog(ui::DialogKind::NOTICE, text, detail, warning), Behind(view), screen::GetDialogArea());
}

// --- Leaving

// The console restarts from power-on (the kernel's reboot, which closes the disk first): the kernel in flash runs again and boots the default kernel, or
// the one Boot once named.
[[noreturn]] void Restart(const screen::View &view, const std::string &message)
{
    if (screen::IsOpen())
        ui::PlayLaunch(message, Behind(view));
    screen::Close();
    xodk::title::Reboot();
}

// Starts a tool with a way back: a tool that ends with xodk::title::ReturnToCaller() brings the Boot Manager back.
void LaunchTool(const screen::View &view, const ToolApp &tool)
{
    ui::PlayLaunch(std::string("Starting ") + tool.name, Behind(view));
    static_cast<void>(xodk::title::LaunchTitleAndReturn(tool.path, nullptr));
    // Not started: the screen goes on.
    Notify(view, std::string(tool.name) + " didn't start", "It should be at " + std::string(tool.path) + ".");
}

// --- Reading what is shown

void SetSwitches(screen::SwitchList &list, std::vector<boot_data::Switch> rows)
{
    list.rows = std::move(rows);
    list.wanted.clear();
    for (const boot_data::Switch &row : list.rows)
        list.wanted.push_back(row.value);
    list.selected = std::clamp(list.selected, 0, std::max(0, static_cast<int>(list.rows.size()) - 1));
    list.column = list.rows.empty() || list.wanted[static_cast<size_t>(list.selected)] ? screen::FIRST_COLUMN : screen::SECOND_COLUMN;
}

void Reload(screen::View &view)
{
    view.kernels = boot_data::ReadKernels();
    view.console = boot_data::ReadConsole();
    view.images = boot_data::FindImages();
    screen::BuildKernelRows(view);
    // A kernel's row, never a heading's: the one selected before, else the next one down (the flashed kernel at the start).
    view.kernelSelected = std::clamp(view.kernelSelected, 0, screen::CountKernelRows(view) - 1);
    if (view.kernelRows[static_cast<size_t>(view.kernelSelected)].heading)
        view.kernelSelected = ui::StepSelection(screen::FindKernelRows(view), view.kernelSelected, 1);
    SetSwitches(view.settings, boot_data::ReadSettingSwitches());
    SetSwitches(view.extensions, boot_data::ReadExtensionSwitches());
}

// --- The BOOT tab

// "OXOS 0.6.7+S", or "the flashed kernel".
std::string NameOf(const screen::View &view, const boot_data::Image *image)
{
    if (!image)
        return "the flashed kernel";
    return "OXOS " + (image->version.empty() ? std::string("?") : image->version);
}

// A kernel older than this release: the extensions are turned off with it (true when that went well or was not needed).
bool TurnOffExtensionsFor(screen::View &view, const boot_data::Image *image)
{
    if (!image || !boot_data::IsOlder(boot_data::ParseVersion(image->version), boot_data::ParseVersion(OXOS_BOOT_MANAGER_VERSION)))
        return true;
    int count = boot_data::TurnOffExtensions();
    if (count < 0) {
        Notify(view, "Nothing was changed", "Couldn't write oxos_extensions.ini.");
        return false;
    }
    return true;
}

std::string OlderWarning(const boot_data::Image *image)
{
    bool older = image && boot_data::IsOlder(boot_data::ParseVersion(image->version), boot_data::ParseVersion(OXOS_BOOT_MANAGER_VERSION));
    return older ? "It's older than your extensions: they'll be turned off" : "";
}

void SetDefault(screen::View &view)
{
    const boot_data::Image *image = screen::RowImage(view, view.kernelSelected);
    if (!Confirm(view, image ? "Use this kernel at power up?" : "Use the flashed kernel at power up?",
                 image ? NameOf(view, image) + " from " + image->name : "Booting from disk will be turned off.", OlderWarning(image)))
        return;
    bool older = !OlderWarning(image).empty();
    if (!TurnOffExtensionsFor(view, image))
        return;
    if (!boot_data::WriteDefaultKernel(image ? image->path : std::string())) {
        Notify(view, "Couldn't save the change", "Couldn't write oxos_settings.ini.");
        return;
    }
    Reload(view);
    if (older)
        Notify(view, "Your extensions are turned off", "This kernel is older than they are.", "Turn them on again in EXTENSIONS once they work with it");
}

void BootOnce(screen::View &view)
{
    const boot_data::Image *image = screen::RowImage(view, view.kernelSelected);
    if (!Confirm(view, "Restart with this kernel once?", NameOf(view, image) + ". The power up after that uses your default kernel again.",
                 OlderWarning(image)))
        return;
    if (!TurnOffExtensionsFor(view, image))
        return;
    if (!boot_data::WriteBootOnce(image ? image->path : std::string())) {
        Notify(view, "Couldn't restart", "Couldn't write oxos_boot_once.txt.");
        return;
    }
    Restart(view, "Restarting with " + NameOf(view, image));
}

void DeleteImage(screen::View &view)
{
    const boot_data::Image *image = screen::RowImage(view, view.kernelSelected);
    if (!image)
        return;
    // Red, with a warning sign: its name and that it cannot be undone.
    ui::Dialog warning = MakeDialog(ui::DialogKind::WARNING, "Delete this kernel?", "OXOS " + image->version + "  " + image->name, "This cannot be undone.");
    if (!screen::IsOpen() || !ui::Ask(warning, Behind(view), screen::GetDialogArea()))
        return;
    if (std::remove(image->path.c_str()) != 0)
        Notify(view, "Couldn't delete the kernel", image->name);
    Reload(view);
}

void PressOnKernels(screen::View &view, Button button)
{
    const boot_data::Image *image = screen::RowImage(view, view.kernelSelected);
    bool isDefault = screen::IsDefault(view, view.kernelSelected);
    Direction direction = ui::GetDirection(button);
    if (direction == Direction::UP || direction == Direction::DOWN)
        view.kernelSelected = ui::StepSelection(screen::FindKernelRows(view), view.kernelSelected, direction == Direction::UP ? -1 : 1);
    else if (button == Button::A && !isDefault)
        SetDefault(view);
    else if (button == Button::X)
        BootOnce(view);
    else if (button == Button::Y && image && !isDefault)
        DeleteImage(view);
}

// --- The LIVE UPDATE tab

// Installs release after asking, with the install box up until it ends; then offers the restart, or says what went wrong.
void InstallRelease(screen::View &view, const live_update::Release &release)
{
    std::string name = "OXOS " + release.version;
    // The release already on the disk: a fresh copy from GitHub over whatever was changed, its settings included (user, 2026-12-05). Any other release keeps
    // the console's settings.
    bool again = screen::IsRunning(view, release) || screen::IsOnDisk(view, release);
    if (!Confirm(view, (again ? "Reinstall " : "Install ") + name + "?", again ? "This overwrites your current settings.\nNew trainers are not installed."
                             : "Your settings are kept.\nNew trainers are not installed."))
        return;
    live_update::StartInstall(release, !again);
    // The install box, over the tab until the install ends: what it does now and how far, with a bar (sweeping while the share is unknown). B cancels
    // while it downloads: nothing is changed yet.
    auto showInstall = [&view](ui::Dialog &box) {
        view.update = live_update::GetStatus();
        live_update::InstallStage stage = view.update.install;
        bool downloading = stage == live_update::InstallStage::DOWNLOADING;
        box.title = "Installing OXOS " + view.update.installVersion;
        box.body = downloading                                      ? "Downloading"
                   : stage == live_update::InstallStage::CHECKING   ? "Checking the download"
                   : stage == live_update::InstallStage::BACKING_UP ? "Backing up C:\\OXOS"
                                                                    : "Installing";
        if (view.update.progress >= 0)
            box.body += "  " + std::to_string(static_cast<int>(view.update.progress * 100)) + "%";
        box.progress = view.update.progress;
        box.sweep = view.update.progress < 0;
        box.cancellable = downloading;
        box.cancel = "Cancel";
        box.detail = downloading ? "B cancels: nothing is changed yet" : "";
        box.alert = downloading ? "" : "Don't turn the console off";
        return stage == live_update::InstallStage::DONE || stage == live_update::InstallStage::FAILED || stage == live_update::InstallStage::CANCELLED;
    };
    ui::Dialog box;
    box.legend = screen::GetLegendPoint();
    if (screen::IsOpen()) {
        while (!ui::Wait(box, showInstall, Behind(view), screen::GetDialogArea()))
            live_update::CancelInstall(); // B, while it downloads
    } else {
        while (!showInstall(box))
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    live_update::Status outcome = view.update;
    live_update::ClearInstall();
    view.update = live_update::GetStatus();
    Reload(view);
    if (outcome.install == live_update::InstallStage::CANCELLED) {
        Notify(view, "Cancelled", "Nothing was changed.");
    } else if (outcome.install == live_update::InstallStage::FAILED) {
        Notify(view, "Couldn't install " + name, outcome.installError,
               outcome.backedUp ? "Your old C:\\OXOS is in C:\\oxos_backup.zip" : "");
    } else if (Confirm(view, "Restart with " + name + " now?", "Installed as your default kernel.\nBackup saved at C:\\oxos_backup.zip")) {
        Restart(view, "Restarting with " + name);
    }
}

void PressOnLiveUpdate(screen::View &view, Button button)
{
    const std::vector<live_update::Release> &releases = view.update.releases;
    int count = static_cast<int>(releases.size());
    bool listed = view.update.list == live_update::ListStage::LISTED;
    Direction direction = ui::GetDirection(button);
    if (direction == Direction::UP) {
        view.updateSelected = std::max(0, view.updateSelected - 1);
    } else if (direction == Direction::DOWN) {
        view.updateSelected = std::max(0, std::min(count - 1, view.updateSelected + 1));
    } else if (button == Button::Y && (listed || view.update.list == live_update::ListStage::FAILED)) {
        live_update::StartListing();
    } else if (button == Button::A && listed && view.updateSelected < count) {
        live_update::Release release = releases[static_cast<size_t>(view.updateSelected)];
        if (screen::IsInstallable(release))
            InstallRelease(view, release);
    }
}

// --- The SETTINGS and EXTENSIONS tabs (XODK Dash's EXTENSIONS tab)

void SelectSwitch(screen::SwitchList &list, int row)
{
    list.selected = row;
    list.column = row < static_cast<int>(list.rows.size()) && !list.wanted[static_cast<size_t>(row)] ? screen::SECOND_COLUMN : screen::FIRST_COLUMN;
}

void PressOnSwitches(screen::View &view, screen::SwitchList &list, Button button, const char *takesEffect)
{
    int count = static_cast<int>(list.rows.size());
    if (count == 0)
        return;
    bool pending = screen::HasChanges(list);
    int last = pending ? count : count - 1;
    int row = std::clamp(list.selected, 0, last);
    bool onButtons = pending && row == count;
    Direction direction = ui::GetDirection(button);
    if (direction == Direction::UP) {
        SelectSwitch(list, std::max(0, row - 1));
    } else if (direction == Direction::DOWN) {
        SelectSwitch(list, std::min(last, row + 1));
    } else if ((direction == Direction::LEFT || direction == Direction::RIGHT) && !onButtons && screen::IsUsable(list, row) &&
               !list.rows[static_cast<size_t>(row)].choices.empty()) {
        // A selector: LEFT and RIGHT step through its choices, stopping at either end.
        int &choice = list.wanted[static_cast<size_t>(row)];
        int last = static_cast<int>(list.rows[static_cast<size_t>(row)].choices.size()) - 1;
        choice = std::clamp(choice + (direction == Direction::LEFT ? -1 : 1), 0, last);
    } else if (direction == Direction::LEFT && (onButtons || screen::IsUsable(list, row))) {
        list.column = screen::FIRST_COLUMN;
    } else if (direction == Direction::RIGHT && (onButtons || screen::IsUsable(list, row))) {
        list.column = screen::SECOND_COLUMN;
    } else if (button == Button::A && onButtons && list.column == screen::FIRST_COLUMN) {
        if (!boot_data::WriteSwitches(list.rows, list.wanted)) {
            Notify(view, "Couldn't save the change", "Couldn't write the settings file.");
            return;
        }
        Reload(view);
        SelectSwitch(list, std::min(row, count - 1));
        Notify(view, "Saved", takesEffect);
    } else if (button == Button::A && onButtons) {
        for (size_t index = 0; index < list.rows.size(); index++)
            list.wanted[index] = list.rows[index].value;
        SelectSwitch(list, std::min(row, count - 1));
    } else if (button == Button::A && screen::IsUsable(list, row) && list.rows[static_cast<size_t>(row)].choices.empty()) {
        list.wanted[static_cast<size_t>(row)] = list.column == screen::FIRST_COLUMN ? 1 : 0;
    }
}

// --- The UDMA tab

// The cursor after the tab is read: on the default mode when it is supported, else on START TEST.
void SelectUdmaDefault(screen::View &view)
{
    int row = static_cast<int>(view.udma.setting) - static_cast<int>(udma::FIRST_MODE);
    std::vector<bool> rows = screen::FindUdmaRows(view);
    view.udmaSelected = row >= 0 && row < static_cast<int>(rows.size()) && rows[static_cast<size_t>(row)] ? row : screen::UDMA_START_ROW;
}

// A test that ended: what it found (or that its results could not be saved, as the tab read again then shows none), then the tab read again.
void ShowUdmaTestOutcome(screen::View &view)
{
    udma::Status outcome = udma::GetStatus();
    if (outcome.test != udma::TestStage::DONE && outcome.test != udma::TestStage::FAILED)
        return;
    udma::ClearTest();
    udma::Refresh();
    view.udma = udma::GetStatus();
    SelectUdmaDefault(view);
    if (outcome.test == udma::TestStage::FAILED)
        Notify(view, "The test couldn't run", outcome.message);
    else if (outcome.notSaved)
        Notify(view, "Couldn't save the results", "Couldn't write oxos_udma_tests.ini.");
    else
        Notify(view, "Tested", outcome.message, "A supported mode can be enabled");
}

// START TEST: asks, then tests UDMA 2 to 5, and 6 last when the check box is ticked, on the test thread, with the box for the test over the screen
// until it ends: the mode, what it is doing and how far. Nothing else is taken meanwhile: the disk is not at its usual mode.
void StartUdmaTests(screen::View &view)
{
    std::vector<uint32_t> modes = {2, 3, 4, 5};
    bool six = view.udmaTestSix;
    if (six)
        modes.push_back(6);
    std::string detail = "It writes a 128 MB file on E: and reads it back, about 15 seconds a mode.";
    if (!Confirm(view, six ? "Test UDMA 2 to 6?" : "Test UDMA 2 to 5?", detail,
                 six ? "UDMA 6 is last and may hang the console: then turn it off and on, holding B" : ""))
        return;
    udma::StartTests(modes);
    ui::Dialog box;
    box.legend = screen::GetLegendPoint();
    box.alert = "Don't turn the console off";
    ui::Wait(
        box,
        [&view](ui::Dialog &shown) {
            view.udma = udma::GetStatus();
            shown.title = "Testing UDMA " + std::to_string(view.udma.testMode);
            shown.body = view.udma.step;
            shown.progress = view.udma.progress;
            shown.sweep = view.udma.progress < 0;
            return view.udma.test != udma::TestStage::RUNNING;
        },
        Behind(view), screen::GetDialogArea());
    ShowUdmaTestOutcome(view);
}

// A on a supported mode: asks, then enables it (master_udma, used from the next power up), as the BOOT tab sets the default kernel.
void SetUdmaDefault(screen::View &view, uint32_t mode)
{
    const oxos::disk_udma::MODE_RESULT &result = view.udma.results[mode];
    bool measured = result.ReadTenths || result.WriteTenths;
    std::string detail = measured ? "Its test wrote " + std::to_string((result.WriteTenths + 5) / 10) + " and read " +
                                        std::to_string((result.ReadTenths + 5) / 10) + " MB/s."
                                  : "The stock mode, right for the console's own 40-wire cable.";
    if (!Confirm(view, "Enable UDMA " + std::to_string(mode) + "?", detail + " It's used from the next power up."))
        return;
    if (!udma::WriteSetting(mode)) {
        Notify(view, "Couldn't save the change", "Couldn't write oxos_settings.ini.");
        return;
    }
    view.udma = udma::GetStatus();
}

void PressOnUdma(screen::View &view, Button button)
{
    if (!view.udma.diskKnown)
        return;
    int row = view.udmaSelected;
    std::vector<bool> rows = screen::FindUdmaRows(view);
    Direction direction = ui::GetDirection(button);
    if (direction == Direction::UP || direction == Direction::DOWN) {
        view.udmaSelected = ui::StepSelection(rows, row, direction == Direction::UP ? -1 : 1);
    } else if (button == Button::A && row == screen::UDMA_START_ROW) {
        StartUdmaTests(view);
    } else if (button == Button::A && row == screen::UDMA_SIX_ROW) {
        view.udmaTestSix = !view.udmaTestSix;
    } else if (button == Button::A && rows[static_cast<size_t>(row)] && view.udma.setting != udma::FIRST_MODE + static_cast<uint32_t>(row)) {
        SetUdmaDefault(view, udma::FIRST_MODE + static_cast<uint32_t>(row));
    }
}

// --- The TOOLS and EXIT tabs: menus of large buttons

void PressOnTools(screen::View &view, Button button, bool repeated)
{
    if (ui::PressMenu(view.toolMenu, screen::TOOL_COUNT, button, repeated) == ui::MenuResult::CHOSEN)
        LaunchTool(view, TOOLS[view.toolMenu.selected]);
}

void PressOnExit(screen::View &view, Button button, bool repeated)
{
    if (ui::PressMenu(view.exitMenu, screen::EXIT_ACTION_COUNT, button, repeated) != ui::MenuResult::CHOSEN)
        return;
    auto action = static_cast<screen::ExitAction>(view.exitMenu.selected);
    if (action == screen::ExitAction::REBOOT && Confirm(view, "Reboot the console?"))
        Restart(view, "Rebooting");
    else if (action == screen::ExitAction::POWER_OFF && Confirm(view, "Turn the console off?"))
        xodk::title::PowerOff();
}

// A press, or a held direction pressed again (repeated).
void PressButton(screen::View &view, Button button, bool repeated)
{
    if (button == Button::BACK)
        Restart(view, "Rebooting");
    // The triggers switch tabs.
    auto tab = static_cast<screen::Tab>(ui::PressTabs(static_cast<int>(view.tab), screen::TAB_COUNT, button));
    if (tab != view.tab) {
        view.tab = tab;
        // The releases are asked for the first time the tab is shown.
        if (view.tab == screen::Tab::LIVE_UPDATE && live_update::GetStatus().list == live_update::ListStage::IDLE)
            live_update::StartListing();
        return;
    }
    switch (view.tab) {
    case screen::Tab::BOOT:
        PressOnKernels(view, button);
        break;
    case screen::Tab::LIVE_UPDATE:
        PressOnLiveUpdate(view, button);
        break;
    case screen::Tab::SETTINGS:
        PressOnSwitches(view, view.settings, button, "Your changes take effect at the next power up.");
        break;
    case screen::Tab::UDMA:
        PressOnUdma(view, button);
        break;
    case screen::Tab::EXTENSIONS:
        PressOnSwitches(view, view.extensions, button, "Settings applied on next title launch.");
        break;
    case screen::Tab::TOOLS:
        PressOnTools(view, button, repeated);
        break;
    case screen::Tab::EXIT:
        PressOnExit(view, button, repeated);
        break;
    }
}

} // namespace

int main()
{
    // The hard disk's drives (C:, E:, ...) by their letters, for the ini files and the images.
    static_cast<void>(xodk::console::storage::MountHardDiskDrives());
    // The screen, and with it the controllers; without a screen (no AV pack) the controllers alone are started, so BACK still restarts the console.
    static_cast<void>(screen::Open());
    screen::View view;
    Reload(view);
    udma::Refresh();
    view.udma = udma::GetStatus();
    SelectUdmaDefault(view);
    // A UDMA test that never ended: the console stopped during it (spec/oxos_internal/57 §10).
    if (view.udma.frozeMode) {
        // B held for safe mode would close the notice at once: the presses from before it are dropped.
        for (gamepad::ButtonEvent dropped; gamepad::NextButtonEvent(&dropped);) {
            // Dropped.
        }
        view.tab = screen::Tab::UDMA;
        Notify(view, "UDMA " + std::to_string(view.udma.frozeMode) + " froze the console", "Its test never ended. It's marked FROZE and can't be used.");
        udma::ClearFroze();
        view.udma = udma::GetStatus();
    }
    uint64_t temperaturesAt = Ticks();
    for (;;) {
        // The temperatures every few seconds (each read is a millisecond on the SMBus).
        if (Ticks() - temperaturesAt >= 3000) {
            temperaturesAt = Ticks();
            boot_data::ReadTemperatures(view.console);
        }
        gamepad::ButtonEvent event;
        while (gamepad::NextButtonEvent(&event)) {
            if (event.pressed)
                PressButton(view, event.button, event.repeat);
        }
        view.update = live_update::GetStatus();
        view.udma = udma::GetStatus();
        if (screen::IsOpen())
            screen::Draw(view);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
