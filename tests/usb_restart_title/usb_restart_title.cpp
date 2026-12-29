// USB restart test title (XODK): stops its USB driver and starts it again, as a title does that goes from a menu to its own controller code, and counts the
// controllers each start finds. The results stay in XkUsbRestartTest for tests/usb_restart_test.py (found in RAM by its signature).
#include <xodk.hpp>

#include <chrono>
#include <thread>

namespace gamepad = xodk::input::gamepad;

namespace {
constexpr int ROUNDS = 6;          // more than XODK's driver has device records, so a record lost at each stop shows
constexpr int FIRST_SEARCHES = 10; // the first start may come before the controller has been plugged in
} // namespace

// The results, for tests/usb_restart_test.py. The layout is fixed (the test reads it).
volatile struct {
    char Magic[8];              // "XKUSBRST"
    unsigned int Version, Self; // 1; the block's own address (0 in copies of the image)
    unsigned int Searches;      // starts until the first controller was found, 0 when none was
    unsigned int Rounds;        // restarts done
    unsigned int Found[ROUNDS]; // the controllers each restart found
    unsigned int Done;          // 1 when every result is in
} XkUsbRestartTest = {{'X', 'K', 'U', 'S', 'B', 'R', 'S', 'T'}, 1};

namespace {

int StartAndCount() {
    gamepad::Start();
    int count = gamepad::CountControllers();
    gamepad::Stop();
    return count;
}

} // namespace

int main() {
    XkUsbRestartTest.Self = reinterpret_cast<unsigned int>(&XkUsbRestartTest);
    for (int i = 1; i <= FIRST_SEARCHES && !XkUsbRestartTest.Searches; i++) {
        if (StartAndCount() > 0)
            XkUsbRestartTest.Searches = i;
    }
    for (int i = 0; i < ROUNDS; i++) {
        XkUsbRestartTest.Found[i] = StartAndCount();
        XkUsbRestartTest.Rounds = i + 1;
    }
    XkUsbRestartTest.Done = 1;
    for (;;)
        std::this_thread::sleep_for(std::chrono::seconds(1));
}
