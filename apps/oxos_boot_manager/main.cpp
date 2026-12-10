// oxos_boot_manager.xbe: the OXOS Boot Manager (spec/oxos_internal/54 §12, phase 2; spec/oxos_internal/39), C:\OXOS\apps\oxos_boot_manager.xbe. Safe mode (B
// held at power-on) starts it in place of the dashboard; the dashboards can start it like any app. It looks and works as XODK Dash does (its screen,
// canvas and pad code, copied: screen.cpp, canvas.cpp, pad.cpp): the triggers switch tabs, the D-pad moves, A selects, BACK reboots.
//
// BOOT: the flashed kernel and the OXOS BIOS images in C:\OXOS\bios\ and C:\OXOS\bios\serial_debug_bios\, by source; A makes one the default
// (oxos_settings.ini's [kernel_from_disk]), X boots it once (C:\OXOS\cache\oxos_boot_once.txt, which the kernel in flash reads and deletes at the next
// power-on), Y deletes an image. A kernel older than this release gets every extension turned off first (user, 2026-12-05: they may need what it lacks).
// LIVE UPDATE: OXOS's releases on GitHub (live_update.hpp); A installs one: downloaded, C:\OXOS backed up to C:\oxos_backup.zip, the release unpacked
// over it (every setting back to the release's) and its kernel made the default.
// SETTINGS and EXTENSIONS: switches with ON and OFF, saved with APPLY. FTP: starts XODK Dash, which has the FTP server. EXIT: reboot, power off.
// UDMA (spec/oxos_internal/57 §10): the hard disk's UDMA modes, as BOOT lists the kernels; START TEST tests them (UDMA 6 only when its box is ticked), A
// enables a supported one ([compatibility] master_udma, used from the next power up).
#include <oxos_kernel.h>
#include <xodk/console/storage.hpp>
#include <xodk/title/title.hpp>

#include "boot_data.hpp"
#include "boot_manager_version.h"
#include "live_update.hpp"
#include "pad.hpp"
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
using pad::Button;

constexpr char XODK_DASH[] = "C:\\OXOS\\apps\\xodk_dash.xbe";
constexpr ULONG RESET_THROUGH_SMC = 1; // HalReturnToFirmware: the console restarts from power-on, so the kernel in flash runs again
// The D-pad held: pressed again after REPEAT_DELAY_MS, then every REPEAT_INTERVAL_MS (XODK Dash's).
constexpr uint64_t REPEAT_DELAY_MS = 400;
constexpr uint64_t REPEAT_INTERVAL_MS = 90;

uint64_t Ticks()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// --- Questions (XODK Dash's)

// Asks question (detail and an amber warning under it, when given) over the tab until A (yes, true) or B (no) is pressed; meanwhile the screen goes on
// drawing.
bool Confirm(screen::View &view, const std::string &question, const std::string &detail = {}, const std::string &warning = {})
{
    view.question = question;
    view.questionDetail = detail;
    view.questionWarning = warning;
    for (;;) {
        pad::Event event;
        while (pad::NextEvent(&event)) {
            if (!event.pressed || (event.button != Button::A && event.button != Button::B))
                continue;
            view.question.clear();
            view.questionDetail.clear();
            view.questionWarning.clear();
            return event.button == Button::A;
        }
        if (screen::IsOpen())
            screen::Draw(view);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// Shows text (with detail under it) over the tab until A or B closes it.
void Notify(screen::View &view, const std::string &text, const std::string &detail = {}, const std::string &warning = {})
{
    view.questionIsNotice = true;
    static_cast<void>(Confirm(view, text, detail, warning));
    view.questionIsNotice = false;
}

// --- Leaving

// The screen flashes and says what starts, for a moment.
void ShowLeaving(screen::View &view, const std::string &message)
{
    view.launching = true;
    view.message = message;
    uint64_t start = Ticks();
    while (screen::IsOpen() && Ticks() - start < 700)
        screen::Draw(view);
}

// The console restarts from power-on: the kernel in flash runs again and boots the default kernel, or the one Boot once named.
[[noreturn]] void Restart(screen::View &view, const std::string &message)
{
    ShowLeaving(view, message);
    screen::Close();
    pad::Stop();
    HalReturnToFirmware(RESET_THROUGH_SMC);
    for (;;) {
        // The console restarts.
    }
}

void LaunchXodkDash(screen::View &view)
{
    ShowLeaving(view, "Starting XODK Dash");
    screen::Close();
    pad::Stop();
    static_cast<void>(xodk::title::LaunchTitle(XODK_DASH, nullptr));
    // Not started: back to the screen.
    pad::Start();
    static_cast<void>(screen::Open());
    view.launching = false;
    Notify(view, "XODK Dash didn't start", "It should be at " + std::string(XODK_DASH) + ".");
}

// --- Reading what is shown

void SetSwitches(screen::SwitchList &list, std::vector<boot_data::Switch> rows)
{
    list.rows = std::move(rows);
    list.wanted.clear();
    for (const boot_data::Switch &row : list.rows)
        list.wanted.push_back(row.on);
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
        view.kernelSelected = screen::NextKernelRow(view, view.kernelSelected, 1);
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
    view.confirmingDelete = true;
    bool yes = Confirm(view, "");
    view.confirmingDelete = false;
    if (!yes)
        return;
    if (std::remove(image->path.c_str()) != 0)
        Notify(view, "Couldn't delete the kernel", image->name);
    Reload(view);
}

void PressOnKernels(screen::View &view, Button button)
{
    const boot_data::Image *image = screen::RowImage(view, view.kernelSelected);
    bool isDefault = screen::IsDefault(view, view.kernelSelected);
    if (button == Button::DPAD_UP)
        view.kernelSelected = screen::NextKernelRow(view, view.kernelSelected, -1);
    else if (button == Button::DPAD_DOWN)
        view.kernelSelected = screen::NextKernelRow(view, view.kernelSelected, 1);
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
    // The release already on the disk: a fresh copy from GitHub over whatever was changed (user, 2026-12-05).
    bool again = screen::IsRunning(view, release) || screen::IsOnDisk(view, release);
    if (!Confirm(view, (again ? "Reinstall " : "Install ") + name + "?", "This overwrites your current settings.\nNew trainers are not installed."))
        return;
    live_update::StartInstall(release);
    view.installing = true;
    for (;;) {
        view.update = live_update::GetStatus();
        live_update::InstallStage stage = view.update.install;
        if (stage == live_update::InstallStage::DONE || stage == live_update::InstallStage::FAILED || stage == live_update::InstallStage::CANCELLED)
            break;
        pad::Event event;
        while (pad::NextEvent(&event)) {
            if (event.pressed && event.button == Button::B && stage == live_update::InstallStage::DOWNLOADING)
                live_update::CancelInstall();
        }
        if (screen::IsOpen())
            screen::Draw(view);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    view.installing = false;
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
    if (button == Button::DPAD_UP) {
        view.updateSelected = std::max(0, view.updateSelected - 1);
    } else if (button == Button::DPAD_DOWN) {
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
    if (button == Button::DPAD_UP) {
        SelectSwitch(list, std::max(0, row - 1));
    } else if (button == Button::DPAD_DOWN) {
        SelectSwitch(list, std::min(last, row + 1));
    } else if (button == Button::DPAD_LEFT && (onButtons || screen::IsUsable(list, row))) {
        list.column = screen::FIRST_COLUMN;
    } else if (button == Button::DPAD_RIGHT && (onButtons || screen::IsUsable(list, row))) {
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
            list.wanted[index] = list.rows[index].on;
        SelectSwitch(list, std::min(row, count - 1));
    } else if (button == Button::A && screen::IsUsable(list, row)) {
        list.wanted[static_cast<size_t>(row)] = list.column == screen::FIRST_COLUMN;
    }
}

// --- The UDMA tab

// Whether the cursor can stop on row: a supported mode, the check box, START TEST.
bool IsUdmaRowSelectable(const screen::View &view, int row)
{
    if (row == screen::UDMA_START_ROW)
        return true;
    if (row == screen::UDMA_SIX_ROW)
        return true;
    return row >= 0 && row < udma::MODE_ROWS && oxos::disk_udma::IsChoosable(udma::FIRST_MODE + static_cast<uint32_t>(row), view.udma.results);
}

// The row next to row in direction (-1 up, 1 down) the cursor can stop on; row itself when there is none.
int NextUdmaRow(const screen::View &view, int row, int direction)
{
    for (int next = row + direction; next >= 0 && next <= screen::UDMA_START_ROW; next += direction) {
        if (IsUdmaRowSelectable(view, next))
            return next;
    }
    return row;
}

// The cursor after the tab is read: on the default mode when it is supported, else on START TEST.
void SelectUdmaDefault(screen::View &view)
{
    int row = static_cast<int>(view.udma.setting) - static_cast<int>(udma::FIRST_MODE);
    view.udmaSelected = IsUdmaRowSelectable(view, row) ? row : screen::UDMA_START_ROW;
}

// START TEST: asks, then tests UDMA 2 to 5, and 6 last when the check box is ticked, on the test thread (the screen shows its box until it ends).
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
    view.udma = udma::GetStatus();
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
    if (view.udma.test == udma::TestStage::RUNNING || !view.udma.diskKnown)
        return;
    int row = view.udmaSelected;
    if (button == Button::DPAD_UP) {
        view.udmaSelected = NextUdmaRow(view, row, -1);
    } else if (button == Button::DPAD_DOWN) {
        view.udmaSelected = NextUdmaRow(view, row, 1);
    } else if (button == Button::A && row == screen::UDMA_START_ROW) {
        StartUdmaTests(view);
    } else if (button == Button::A && row == screen::UDMA_SIX_ROW) {
        view.udmaTestSix = !view.udmaTestSix;
    } else if (button == Button::A && IsUdmaRowSelectable(view, row) && view.udma.setting != udma::FIRST_MODE + static_cast<uint32_t>(row)) {
        SetUdmaDefault(view, udma::FIRST_MODE + static_cast<uint32_t>(row));
    }
}

// A test that ended: what it found, then the tab read again.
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
    else
        Notify(view, "Tested", outcome.message, "A supported mode can be enabled");
}

// --- The EXIT tab

void PressOnExit(screen::View &view, Button button)
{
    if (button == Button::DPAD_UP) {
        view.exitSelected = std::max(0, view.exitSelected - 1);
    } else if (button == Button::DPAD_DOWN) {
        view.exitSelected = std::min(screen::EXIT_ACTION_COUNT - 1, view.exitSelected + 1);
    } else if (button == Button::A) {
        auto action = static_cast<screen::ExitAction>(view.exitSelected);
        if (action == screen::ExitAction::REBOOT && Confirm(view, "Reboot the console?"))
            Restart(view, "Rebooting");
        else if (action == screen::ExitAction::POWER_OFF && Confirm(view, "Turn the console off?"))
            xodk::title::PowerOff();
    }
}

void PressButton(screen::View &view, Button button)
{
    // A UDMA test under way: the disk is not at its usual mode, and the test file is being written; nothing else until it ends.
    if (view.udma.test == udma::TestStage::RUNNING)
        return;
    if (button == Button::BACK)
        Restart(view, "Rebooting");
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
    case screen::Tab::FTP:
        if (button == Button::A)
            LaunchXodkDash(view);
        break;
    case screen::Tab::EXIT:
        PressOnExit(view, button);
        break;
    }
}

// The triggers switch tabs, once per pull.
void PullTrigger(screen::View &view, Button trigger)
{
    if (view.udma.test == udma::TestStage::RUNNING)
        return;
    int tab = (static_cast<int>(view.tab) + (trigger == Button::LEFT_TRIGGER ? screen::TAB_COUNT - 1 : 1)) % screen::TAB_COUNT;
    view.tab = static_cast<screen::Tab>(tab);
    // The releases are asked for the first time the tab is shown.
    if (view.tab == screen::Tab::LIVE_UPDATE && live_update::GetStatus().list == live_update::ListStage::IDLE)
        live_update::StartListing();
}

// The D-pad's up or down held: pressed again after a moment, then quickly, while it stays down (XODK Dash's).
struct Repeater {
    Button button = Button::NONE;
    uint64_t next = 0;

    void Press(Button pressed, uint64_t now)
    {
        bool repeats = pressed == Button::DPAD_UP || pressed == Button::DPAD_DOWN;
        button = repeats ? pressed : Button::NONE;
        next = now + REPEAT_DELAY_MS;
    }

    void Release(Button released)
    {
        if (released == button)
            button = Button::NONE;
    }

    void Run(screen::View &view, uint64_t now)
    {
        if (button == Button::NONE || now < next)
            return;
        next = now + REPEAT_INTERVAL_MS;
        PressButton(view, button);
    }
};

} // namespace

int main()
{
    pad::Start();
    // The hard disk's drives (C:, E:, ...) by their letters, for the ini files and the images.
    static_cast<void>(xodk::console::storage::MountHardDiskDrives());
    static_cast<void>(screen::Open());
    screen::View view;
    Reload(view);
    udma::Refresh();
    view.udma = udma::GetStatus();
    SelectUdmaDefault(view);
    // A UDMA test that never ended: the console stopped during it (spec/oxos_internal/57 §10).
    if (view.udma.frozeMode) {
        // B held for safe mode would close the notice at once: the presses from before it are dropped.
        for (pad::Event dropped; pad::NextEvent(&dropped);) {
            // Dropped.
        }
        view.tab = screen::Tab::UDMA;
        Notify(view, "UDMA " + std::to_string(view.udma.frozeMode) + " froze the console", "Its test never ended. It's marked FROZE and can't be used.");
        udma::ClearFroze();
        view.udma = udma::GetStatus();
    }
    Repeater repeater;
    uint64_t temperaturesAt = Ticks();
    for (;;) {
        // The temperatures every few seconds (each read is a millisecond on the SMBus).
        if (Ticks() - temperaturesAt >= 3000) {
            temperaturesAt = Ticks();
            boot_data::ReadTemperatures(view.console);
        }
        pad::Event event;
        while (pad::NextEvent(&event)) {
            bool trigger = event.button == Button::LEFT_TRIGGER || event.button == Button::RIGHT_TRIGGER;
            if (trigger) {
                if (event.pressed)
                    PullTrigger(view, event.button);
            } else if (event.pressed) {
                repeater.Press(event.button, Ticks());
                PressButton(view, event.button);
            } else {
                repeater.Release(event.button);
            }
        }
        repeater.Run(view, Ticks());
        view.update = live_update::GetStatus();
        view.udma = udma::GetStatus();
        ShowUdmaTestOutcome(view);
        if (screen::IsOpen())
            screen::Draw(view);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
