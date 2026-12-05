// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors
// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash, MIT) so the OXOS Boot Manager looks and works as XODK Dash does.

// The pads (pad.hpp): each game controller's buttons held, compared with what they were the last time a report came.

#include "pad.hpp"

#include <array>
#include <chrono>
#include <deque>
#include <thread>
#include <xodk.hpp>

namespace boot_manager::pad {

namespace {

using namespace xodk::input;
using Clock = std::chrono::steady_clock;

// An analog button counts as held above this (as SDL's gamepads take it); a trigger beyond half way (the Boot Manager's own
// threshold on SDL's trigger axis).
constexpr uint8_t BUTTON_THRESHOLD = 0x20;
constexpr uint8_t TRIGGER_THRESHOLD = 0x7F;
// Start-up walks the hubs until they have been quiet this long, and never longer than the cap (as SDL's joystick
// driver does).
constexpr auto STARTUP_QUIET = std::chrono::milliseconds(200);
constexpr auto STARTUP_LIMIT = std::chrono::milliseconds(1500);

constexpr std::array BUTTONS = {Button::A, Button::B, Button::X, Button::Y, Button::BACK, Button::DPAD_UP, Button::DPAD_DOWN, Button::DPAD_LEFT,
                                Button::DPAD_RIGHT,
                                Button::LEFT_TRIGGER, Button::RIGHT_TRIGGER};

struct Held {
    uint32_t uniqueId = 0;
    uint32_t buttons = 0;  // a bit per Button
};

bool started = false;
Clock::time_point lastHubPoll;
std::array<Held, xid::MAX_DEVICES> held{};
std::deque<Event> events;

uint32_t BitOf(Button button)
{
    return 1u << static_cast<uint32_t>(button);
}

uint32_t HeldButtonsOf(const xid::GamepadReport &report)
{
    uint32_t buttons = 0;
    auto hold = [&buttons](Button button, bool down) {
        if (down)
            buttons |= BitOf(button);
    };
    hold(Button::A, report.a > BUTTON_THRESHOLD);
    hold(Button::B, report.b > BUTTON_THRESHOLD);
    hold(Button::X, report.x > BUTTON_THRESHOLD);
    hold(Button::Y, report.y > BUTTON_THRESHOLD);
    hold(Button::BACK, (report.buttons & xid::GAMEPAD_BACK) != 0);
    hold(Button::DPAD_UP, (report.buttons & xid::GAMEPAD_DPAD_UP) != 0);
    hold(Button::DPAD_DOWN, (report.buttons & xid::GAMEPAD_DPAD_DOWN) != 0);
    hold(Button::DPAD_LEFT, (report.buttons & xid::GAMEPAD_DPAD_LEFT) != 0);
    hold(Button::DPAD_RIGHT, (report.buttons & xid::GAMEPAD_DPAD_RIGHT) != 0);
    hold(Button::LEFT_TRIGGER, report.leftTrigger > TRIGGER_THRESHOLD);
    hold(Button::RIGHT_TRIGGER, report.rightTrigger > TRIGGER_THRESHOLD);
    return buttons;
}

// The held buttons kept for the device with uniqueId (a free slot when it has none yet).
Held *HeldOf(uint32_t uniqueId)
{
    Held *free = nullptr;
    for (Held &slot : held) {
        if (slot.uniqueId == uniqueId)
            return &slot;
        if (slot.uniqueId == 0 && free == nullptr)
            free = &slot;
    }
    if (free != nullptr)
        *free = Held{uniqueId, 0};
    return free;
}

// Queues the presses and releases between what was held and what is.
void Compare(Held *slot, uint32_t buttons)
{
    for (Button button : BUTTONS) {
        bool was = (slot->buttons & BitOf(button)) != 0;
        bool is = (buttons & BitOf(button)) != 0;
        if (was != is)
            events.push_back(Event{button, is});
    }
    slot->buttons = buttons;
}

void ReadPads()
{
    uint32_t interval = usb::GetHubPollInterval();
    Clock::time_point now = Clock::now();
    if (interval != 0 && now - lastHubPoll >= std::chrono::milliseconds(interval)) {
        static_cast<void>(usb::PollHubs());
        lastHubPoll = now;
    }
    xid::ConnectionEvent connection;
    while (xid::NextConnectionEvent(&connection)) {
        if (connection.connected)
            continue;
        // A pad pulled out lets go of what it held.
        for (Held &slot : held) {
            if (slot.uniqueId == connection.uniqueId) {
                Compare(&slot, 0);
                slot = Held{};
            }
        }
    }
    for (xid::Device *device = xid::FirstDevice(); device != nullptr; device = xid::NextDevice(device)) {
        if (xid::GetClass(device) != xid::DeviceClass::GAME_CONTROLLER)
            continue;
        xid::GamepadReport report{};
        if (xid::TakeReport(device, &report, sizeof(report)) < sizeof(report))
            continue;
        Held *slot = HeldOf(xid::GetUniqueId(device));
        if (slot != nullptr)
            Compare(slot, HeldButtonsOf(report));
    }
}

}  // namespace

void Start()
{
    if (started)
        return;
    usb::Start();
    xid::RegisterDriver();
    started = true;
    Clock::time_point start = Clock::now();
    Clock::time_point lastChange = start;
    for (;;) {
        if (usb::PollHubs())
            lastChange = Clock::now();
        Clock::time_point now = Clock::now();
        if (now - lastChange >= STARTUP_QUIET || now - start >= STARTUP_LIMIT)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    lastHubPoll = Clock::now();
}

void Stop()
{
    if (!started)
        return;
    usb::Stop();
    started = false;
}

bool NextEvent(Event *event)
{
    if (!started)
        return false;
    if (events.empty())
        ReadPads();
    if (events.empty())
        return false;
    *event = events.front();
    events.pop_front();
    return true;
}

}  // namespace boot_manager::pad
