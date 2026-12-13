// The OXOS Boot Manager's screen, laid out as XODK Dash's: the OXOS logo over "BOOT MANAGER", the console card on the left, seven tabs (UPDATE,
// BOOT, SETTINGS, UDMA, EXTENSIONS, TOOLS, EXIT; it opens on BOOT) joined to the panel each one fills, questions, the install box, the UDMA test box
// and the delete box over the screen, the buttons' legend at the bottom. Drawn with XODK's widgets (<xodk/ui/ui.hpp>) in OXOS's theme
// (apps/oxos_theme), on a screen 480 units tall: 640 wide at 480p, 854 at 720p (when the console offers it).
#pragma once

#include "boot_data.hpp"
#include "live_update.hpp"
#include "udma_tab.hpp"

#include <xodk/ui/ui.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace boot_manager::screen {

enum class Tab : uint8_t {
    LIVE_UPDATE, // Live Update (spec/oxos_internal/54 §13); its tab is labelled UPDATE
    BOOT, // the tab the Boot Manager opens on
    SETTINGS,
    UDMA, // the hard disk's UDMA modes: tested, then chosen (spec/oxos_internal/57 §10)
    EXTENSIONS,
    TOOLS, // OXOS's other apps, each started from a button
    EXIT,
};
inline constexpr int TAB_COUNT = 7;

// The TOOLS tab's buttons.
enum class Tool : uint8_t {
    XODK_DASH,  // XODK Dash, which has the FTP server
    DISK_CHECK, // the disk check app (spec/oxos_internal/61)
};
inline constexpr int TOOL_COUNT = 2;

// The EXIT tab's buttons.
enum class ExitAction : uint8_t {
    REBOOT,
    POWER_OFF,
};
inline constexpr int EXIT_ACTION_COUNT = 2;

// A row of the BOOT tab: a source's heading (CONSOLE FLASH, HDD KERNELS, HDD KERNELS (SERIAL)) or a kernel in it.
struct KernelRow {
    bool heading = false;
    std::string label; // a heading's text
    int count = 0;     // a heading's kernels
    int image = -1;    // a kernel: its image (View::images), -1 for the flashed kernel
};

// The columns of a row with two choices: a switch's ON and OFF, and the buttons' APPLY and RESET.
inline constexpr int FIRST_COLUMN = 0;
inline constexpr int SECOND_COLUMN = 1;

// A tab of switches (SETTINGS, EXTENSIONS): the rows as the file has them, the radio buttons as set, the selection.
struct SwitchList {
    std::vector<boot_data::Switch> rows;
    std::vector<int> wanted;      // each row's choice: 1 or 0 for a switch's radio buttons (ON, OFF), a selector's index
    int selected = 0;             // the selected row; one past the rows: the buttons (while a change is pending)
    int column = FIRST_COLUMN;    // ON or OFF on a row, APPLY or RESET on the buttons
};

// The UDMA tab's rows below its modes: the check box that adds UDMA 6 to the test, and START TEST.
inline constexpr int UDMA_SIX_ROW = udma::MODE_ROWS;
inline constexpr int UDMA_START_ROW = udma::MODE_ROWS + 1;

// Whether any radio button differs from the file.
[[nodiscard]] bool HasChanges(const SwitchList &list);
// Whether the row's switch works: the row it needs is set to on (as its radio buttons are set).
[[nodiscard]] bool IsUsable(const SwitchList &list, int row);

// What the main thread decides the screen shows.
struct View {
    Tab tab = Tab::BOOT;
    boot_data::Kernels kernels;
    boot_data::Console console;
    std::vector<boot_data::Image> images; // the OXOS images on the disk
    std::vector<KernelRow> kernelRows;    // the BOOT tab's rows (BuildKernelRows)
    int kernelSelected = 0;               // a kernel's row, never a heading's
    live_update::Status update;           // the LIVE UPDATE tab's releases and the install under way (live_update::GetStatus, every frame)
    int updateSelected = 0;               // the selected release
    SwitchList settings;
    udma::Status udma;             // the UDMA tab: the disk, its results, the setting and the test under way (udma::GetStatus, every frame)
    int udmaSelected = 0;          // the selected row: a supported mode's (0 is UDMA 2), UDMA_SIX_ROW (the check box) or UDMA_START_ROW (START TEST)
    bool udmaTestSix = false;      // the check box: START TEST also tests UDMA 6 (it may hang the console)
    SwitchList extensions;
    xodk::ui::MenuState toolMenu;  // the TOOLS tab's buttons: the selected Tool
    xodk::ui::MenuState exitMenu;  // the EXIT tab's buttons: the selected ExitAction
};

// The BOOT tab's rows from view.images: CONSOLE FLASH and the flashed kernel, HDD KERNELS (C:\OXOS\bios\), HDD KERNELS (SERIAL)
// (C:\OXOS\bios\serial_debug_bios\) and any other folder there, each with its kernels.
void BuildKernelRows(View &view);
// The row's image (nullptr: the flashed kernel, or a heading).
[[nodiscard]] const boot_data::Image *RowImage(const View &view, int row);
[[nodiscard]] int CountKernelRows(const View &view);
// The BOOT tab's rows the cursor stops on: the kernels, not the headings (for xodk::ui::StepSelection).
[[nodiscard]] std::vector<bool> FindKernelRows(const View &view);
// The UDMA tab's rows the cursor stops on: the supported modes, the check box and START TEST.
[[nodiscard]] std::vector<bool> FindUdmaRows(const View &view);
// The LIVE UPDATE tab: whether a release can be installed (it boots from disk), and the badges' facts.
[[nodiscard]] bool IsInstallable(const live_update::Release &release);
[[nodiscard]] bool IsOnDisk(const View &view, const live_update::Release &release);
[[nodiscard]] bool IsRunning(const View &view, const live_update::Release &release);

// Whether the row's kernel boots at the next power-on, and whether it booted last.
[[nodiscard]] bool IsDefault(const View &view, int row);
[[nodiscard]] bool IsBooted(const View &view, int row);

// Opens the widgets' screen in OXOS's theme (the video mode, the controllers) and makes the logo. False when the screen cannot be shown.
[[nodiscard]] bool Open();

// Destroys the logo and closes the widgets' screen, before the console restarts.
void Close();

[[nodiscard]] bool IsOpen();

// A whole frame: view with its legend (animated: call it every frame), shown at the next vertical blank.
void Draw(const View &view);

// The tabs' panel: where a question, a notice or a box for work under way stands, over the tab.
[[nodiscard]] xodk::ui::Rect GetDialogArea();
// Where the legend stands: a dialog's own hints are drawn there while it is up.
[[nodiscard]] xodk::ui::Point GetLegendPoint();

// view without its legend, inside a frame another part owns: what stands behind a dialog or the launch animation (xodk::ui::DrawBehind).
void DrawBehind(const View &view);

} // namespace boot_manager::screen
