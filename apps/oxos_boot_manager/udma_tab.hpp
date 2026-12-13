// The Boot Manager's UDMA tab (spec/oxos_internal/57 §10): the hard disk's UDMA modes, a test of each, and the setting the kernel applies at power up
// ([compatibility] master_udma), which the tab sets only to a mode whose test passed, or to the stock UDMA 2. The tests run on their own thread; the screen
// reads GetStatus each frame.
// - A test of a mode: the disk's first 8 MB read three times at the mode by the switch's own DMA (shared/disk_udma) and compared with reads at UDMA 2 just
//   before and after (the check made again when those two differ: the disk changed under it), then E:\oxos_udma_test.bin (128 MB) written and read back
//   twice through the kernel's driver, every word checked; the rates measured; the disk back at UDMA 2 before the result is saved, and at the mode it ran
//   at before the tests when they end. UDMA 6 is tried even when the disk does not list it.
// - Results: C:\OXOS\cache\oxos_udma_tests.ini, for the disk IDENTIFY names there (another disk's are not shown). A marker,
//   C:\OXOS\cache\oxos_udma_test_running.txt, written through to the disk before each mode's test and cleared the same way after it, turns that mode into
//   FROZE when the tab finds it at its next start (the console stopped during the test: UDMA 6 froze the 1.4 outright, spec 57 §9).
#pragma once

#include <disk_udma/udma_tests.h>

#include <cstdint>
#include <string>
#include <vector>

namespace boot_manager::udma {

inline constexpr uint32_t FIRST_MODE = 2; // the rows: UDMA 2 to 6
inline constexpr uint32_t LAST_MODE = 6;
inline constexpr int MODE_ROWS = 5;

enum class TestStage : uint8_t {
    NONE,
    RUNNING, // a mode under test: testMode, step, progress
    DONE,    // finished: message says what was found
    FAILED,  // the test could not run (no memory, no room on E:, the channel busy): message says why
};

struct Status {
    bool diskKnown = false;      // IDENTIFY answered
    std::string model;           // the disk's model, as IDENTIFY names it
    uint32_t offeredModes = 0;   // IDENTIFY word 88's mode bits
    uint32_t runningMode = 0xFF; // the mode the disk runs at now (0xFF: none known)
    uint32_t setting = 2;        // [compatibility] master_udma (2 when missing)
    oxos::disk_udma::MODE_RESULTS results{}; // this disk's results
    uint32_t frozeMode = 0;      // a marker found at the start: the mode that froze (0: none), shown once
    TestStage test = TestStage::NONE;
    uint32_t testMode = 0;       // the mode under test
    std::string step;            // what the test is doing: "CHECK READ 2 OF 3", "WRITING 128 MB", "READING 1 OF 2"
    float progress = -1;         // the mode's test done, 0..1
    std::string message;         // what a finished test found, or why it failed
    bool notSaved = false;       // a finished test's results could not be written to C:\OXOS\cache\oxos_udma_tests.ini
};

// Reads the disk, its results and the setting; a marker left by a test that never ended first turns its mode into FROZE. At the start and after a test.
void Refresh();
// Tests Modes (ascending, 2 to 6) one after the other on the test thread. Nothing happens while a test runs.
void StartTests(const std::vector<uint32_t> &Modes);
// Back to no test, once its outcome has been shown.
void ClearTest();
// The frozen mode has been shown.
void ClearFroze();
[[nodiscard]] Status GetStatus();
// master_udma = Mode in oxos_settings.ini. False when it cannot be written or the mode may not be chosen (udma_tests.h IsChoosable).
[[nodiscard]] bool WriteSetting(uint32_t Mode);

} // namespace boot_manager::udma
