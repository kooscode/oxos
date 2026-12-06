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
#include <oxos_kernel.h>
#include <xodk/console/storage.hpp>
#include <xodk/title/title.hpp>

#include "boot_data.hpp"
#include "boot_manager_version.h"
#include "live_update.hpp"
#include "pad.hpp"
#include "screen.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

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
    live_update::StartInstall(release, view.console.video == "XCALIBUR");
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
        if (screen::IsOpen())
            screen::Draw(view);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}
