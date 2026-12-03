// The virtual OHCI controller a title drives in place of USB0 (spec/oxos_internal/50 §6): a virtual Controller S on the port of each player with a real
// pad, fed by the extension's own driver of the real controller (real_usb.h).
#pragma once
#include <oxos_sdk.h>

namespace virtual_ohci {

bool Start(); // USB0 taken over: the trap, the real controller's driver, the interrupt hooks, the frames; false (nothing kept) when it failed
void Stop();  // frames stopped, the real controller reset, the title's interrupt released, USB0 given back

} // namespace virtual_ohci
