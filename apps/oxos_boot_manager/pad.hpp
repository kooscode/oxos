// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors
// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash, MIT) so the OXOS Boot Manager looks and works as XODK Dash does.

// The pads, read straight from XODK's USB host and XID driver (<xodk/input/xid.hpp>): the buttons the dash uses, as
// presses and releases of any pad. The analog buttons and the triggers count as held where SDL's gamepads held them
// (src/engines/sdl3/joystick/sdl_joystick.cpp, and the Boot Manager's half-pulled trigger).

#pragma once

#include <cstdint>

namespace boot_manager::pad {

enum class Button : uint8_t {
    NONE,
    A,
    B,
    X,
    Y,
    BACK,
    DPAD_UP,
    DPAD_DOWN,
    DPAD_LEFT,
    DPAD_RIGHT,
    LEFT_TRIGGER,
    RIGHT_TRIGGER,
};

struct Event {
    Button button;
    bool pressed;  // false: released
};

// Starts the USB host and the XID driver, and waits (at most a second and a half) until the pads plugged in are there.
void Start();

// Stops the USB host, so the next title finds the USB controllers stopped.
void Stop();

// The next press or release; false when there is none. Reads the pads when the events read before are all taken.
[[nodiscard]] bool NextEvent(Event *event);

}  // namespace boot_manager::pad
