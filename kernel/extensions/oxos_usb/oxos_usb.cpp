// oxos_usb.xos: modern controllers in every title (spec/oxos_internal/50). It takes the first USB controller (the one titles drive) away from the title,
// which drives a virtual one instead (virtual_ohci.cpp), and runs the real controller with its own driver (real_usb.cpp): original controllers, wired Xbox
// One / Series pads and DualSense pads, in any mix on the four ports, each as an original controller on its player's port.
#include <oxos_sdk.h>
#include "virtual_ohci.h"

static BOOLEAN ExtensionStart(void);
static void ExtensionTerminate(void);

OXOS_DEFINE_EXTENSION(.Name = "oxos_usb", .Version = "1.0.1", .Start = ExtensionStart, .Terminate = ExtensionTerminate);

static bool Running; // USB0 is taken over

static BOOLEAN ExtensionStart(void) {
    Running = virtual_ohci::Start();
    return Running ? TRUE : FALSE;
}

static void ExtensionTerminate(void) {
    if (!Running)
        return;
    virtual_ohci::Stop();
    Running = false;
}
