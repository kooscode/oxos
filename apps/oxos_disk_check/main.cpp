// oxos_disk_check.xbe, the disk check (spec/oxos_internal/61): one dialog in the OXOS Boot Manager's look, over its background. The kernel starts it before
// the dashboard at a power-on that finds the exFAT disk was in use when the power went: it then says that a disk check is required, which cannot be
// declined, has the kernel check and mend each of the disk's volumes (export 417, oxos_disk_check: the checking itself is the kernel's, on the mounted
// volumes), asks for each file whose chain is broken whether to cut it at the break or leave it, says what came of it, and ends with a quick reboot
// that leaves the launch data page alone, so the kernel goes on with that power-on's title. Started by hand it asks first, and the dashboard comes back
// after it. Each step goes to the debug log (the serial port of a SERIAL=1 kernel), which is what its test follows (tests/disk_check_test.py).
#include <oxos_kernel.h>

#include <SDL3/SDL.h>
#include <xodk/console/system.hpp>

#include <algorithm>
#include <chrono>
#include <string>

// The Boot Manager's drawing, controllers and boxes (XODK Dash's, MIT), built into this app as well: the two look the same.
#include "../oxos_boot_manager/canvas.hpp"
#include "../oxos_boot_manager/pad.hpp"
#include "../oxos_boot_manager/widgets.hpp"

namespace {

using namespace boot_manager;
using Clock = std::chrono::steady_clock;

constexpr ULONG QUICK_REBOOT_ROUTINE = 2; // HalReturnToFirmware's routine for a quick reboot
constexpr uint32_t DISK_CHECK_ORDINAL = 417; // oxos_disk_check: only an OXOS kernel with the disk check has it
// A required check goes on by itself after this long without a press, at its notice, at a file's question (the file is left as it is) and at its
// result: a console with no controller plugged in must still get through its power-on.
constexpr float SECONDS_WITHOUT_A = 10;
// The box's top on the 480-high canvas: a box of 112 in the middle.
constexpr float BOX_TOP = (widgets::CANVAS_HEIGHT - 112) / 2;

// The kernel's report of one volume's check and the options of the call, as sdk/include/oxos_sdk.h has them (OXOS_DISK_CHECK_REPORT).
constexpr int DISK_CHECK_FILES = 8, DISK_CHECK_PATH = 260;
struct DISK_CHECK_REPORT {
    ULONG Size;             // of this structure
    ULONG Entries;          // files and folders looked at
    ULONG LostClusters;     // marked used, owned by nothing
    ULONG SecondNames;      // entries naming what another entry names
    ULONG UnmarkedClusters; // exFAT: owned and not marked used
    ULONG Damage;           // what no repair is made for unasked
    ULONG Repaired;         // 1: the repair changed the volume
    ULONG WholeDisk;        // 1: an exFAT disk's volume: the check covered the whole disk
    ULONG NotClosed;        // 1: an exFAT disk found in use when the power went, not mended since
    ULONG BrokenFiles;      // of Damage: files whose chain is broken, which a cut at the break makes whole
    ULONG Truncated;        // files cut by this call
    ULONG TruncateMask;     // in, with DISK_CHECK_TRUNCATE: bit n set = cut Files[n]
    ULONGLONG FileKeys[DISK_CHECK_FILES];        // the kernel's own, passed back as they came
    char Files[DISK_CHECK_FILES][DISK_CHECK_PATH]; // the broken files' paths from the volume's root
};
constexpr ULONG DISK_CHECK_REPAIR = 1, DISK_CHECK_STATE_ONLY = 2, DISK_CHECK_TRUNCATE = 4, DISK_CHECK_ACKNOWLEDGE = 8;
using DiskCheck = NTSTATUS (*)(const char *Volume, ULONG Options, DISK_CHECK_REPORT *Report);

// The hard disk's volumes, by partition number: E:, C:, the three cache partitions, F: and G:. The first two are on every disk.
constexpr const char *VOLUMES[] = {
    "\\Device\\Harddisk0\\Partition1", "\\Device\\Harddisk0\\Partition2", "\\Device\\Harddisk0\\Partition3", "\\Device\\Harddisk0\\Partition4",
    "\\Device\\Harddisk0\\Partition5", "\\Device\\Harddisk0\\Partition6", "\\Device\\Harddisk0\\Partition7",
};
constexpr int VOLUMES_ON_EVERY_DISK = 2;
// Their drive letters, for a file's path on a FATX disk (an exFAT disk's paths begin with the letter: its partitions are folders).
constexpr char VOLUME_LETTERS[] = "ECXYZFG";

// What the check of the whole disk came to.
enum class Outcome {
    NOTHING,    // every volume is whole
    REPAIRED,   // something was mended, and nothing is left
    NOT_MENDED, // damage is left: files the user chose to leave, damage the check does not mend, or a volume that could not be checked
};

// One call of the kernel's check, made on a thread of its own while the screen is drawn.
struct CALL {
    DiskCheck Kernel;         // the kernel's export
    int Volume;               // the volume it checks: an index into VOLUMES
    ULONG Options;
    NTSTATUS Status;          // what it returned
    DISK_CHECK_REPORT Report; // in, with DISK_CHECK_TRUNCATE: the files to cut; out: what the check found
    SDL_AtomicInt Done;       // 1 once it has returned
};

// What the dialog shows.
enum class Stage {
    REQUIRED, // after a power cut: the notice that a check is required
    ASKING,   // started by hand: whether to check
    CHECKING, // a check under way
    CUTTING,  // a file whose chain is broken: whether to cut it at the break
    RESULT,   // what came of it
};

int CallKernel(void *Data) {
    auto call = static_cast<CALL *>(Data);
    call->Status = call->Kernel(VOLUMES[call->Volume], call->Options, &call->Report);
    SDL_SetAtomicInt(&call->Done, 1);
    return 0;
}

// The files the report names.
int CountNamedFiles(const DISK_CHECK_REPORT &Report) {
    int count = 0;
    while (count < DISK_CHECK_FILES && Report.Files[count][0])
        count++;
    return count;
}

// A broken file's path as the user knows it: with its drive letter, and, when it is too long for the dialog's two lines, its end after "..".
std::string DescribeFile(const CALL &Call, int File) {
    std::string path = Call.Report.Files[File];
    if (Call.Report.WholeDisk && path.size() >= 2 && path[0] == '\\')
        path = path.substr(1, 1) + ":" + path.substr(2); // "\E\folder\file": the partition's folder is its letter
    else
        path = std::string(1, VOLUME_LETTERS[Call.Volume]) + ":" + path;
    constexpr size_t LONGEST = 2 * 47; // two lines of the dialog's small text
    return path.size() <= LONGEST ? path : ".." + path.substr(path.size() - (LONGEST - 2));
}

// The log's word for an outcome, and the result notice's heading.
const char *DescribeOutcome(Outcome outcome) {
    return outcome == Outcome::REPAIRED ? "disk repaired" : outcome == Outcome::NOTHING ? "no problems found" : "not repaired";
}

const char *HeadOutcome(Outcome outcome) {
    return outcome == Outcome::REPAIRED ? "Disk repaired" : outcome == Outcome::NOTHING ? "No problems found" : "Disk not repaired";
}

// Stops what the app started, so the title after it finds the GPU and the USB controllers stopped, and quick-reboots.
[[noreturn]] void End(bool screenOpen, bool padsStarted) {
    DbgPrint("disk check app: ended\n");
    if (screenOpen)
        canvas::Close();
    if (padsStarted)
        pad::Stop();
    HalReturnToFirmware(QUICK_REBOOT_ROUTINE);
    for (;;) {
    }
}

// One frame: the background, the stage's box in the middle of the screen, the scanlines. File is the file a question is about.
void DrawFrame(Stage stage, Outcome outcome, const std::string &file, float width, float t, float dt) {
    widgets::DrawBackground(t, dt);
    canvas::Rect screen{0, 0, width, widgets::CANVAS_HEIGHT};
    if (stage == Stage::REQUIRED) {
        widgets::DrawDialog(screen, BOX_TOP,
                            widgets::Dialog{"Disk check required", "The console was not safely powered off.\nA disk check is required.", "",
                                            widgets::DialogButtons::OK},
                            t);
    } else if (stage == Stage::ASKING) {
        widgets::DrawDialog(screen, BOX_TOP, widgets::Dialog{"Run a disk check?", "", "", widgets::DialogButtons::YES_NO}, t);
    } else if (stage == Stage::CHECKING) {
        widgets::DrawProgressBox(screen, BOX_TOP, "CHECKING THE DISK", "", -1, "DON'T TURN THE CONSOLE OFF", widgets::AMBER, t);
    } else if (stage == Stage::CUTTING) {
        // The user's words (2026-12-11), and the file's path under them.
        widgets::DrawDialog(screen, BOX_TOP, widgets::Dialog{"Repair/Truncate the damaged file?", file, "", widgets::DialogButtons::YES_NO}, t);
    } else {
        widgets::DrawDialog(screen, BOX_TOP, widgets::Dialog{HeadOutcome(outcome), "", "", widgets::DialogButtons::OK}, t);
    }
    widgets::DrawScanlines();
    canvas::Present();
}

} // namespace

int main() {
    static CALL call = {}; // its report is 2 KB: not on the stack
    call.Kernel = reinterpret_cast<DiskCheck>(xodk::console::system::FindKernelExport(DISK_CHECK_ORDINAL));
    if (!call.Kernel)
        End(false, false); // another kernel: nothing to ask and nothing to do
    // Started by the kernel after a power cut, or by hand: the kernel says which.
    call.Report = {sizeof(call.Report)};
    bool required = call.Kernel(VOLUMES[0], DISK_CHECK_STATE_ONLY, &call.Report) >= 0 && call.Report.NotClosed;
    pad::Start();
    bool screenOpen = canvas::Open();
    if (!screenOpen && !required)
        End(false, true); // no screen to ask on
    // A required check is made with or without a screen.
    float width = 640;
    if (screenOpen) {
        width = canvas::GetOutputWidth() > 640 ? 854 : 640;
        canvas::SetLogicalSize(static_cast<int>(width), static_cast<int>(widgets::CANVAS_HEIGHT));
        widgets::Start(width);
    }
    Stage stage = required ? Stage::REQUIRED : Stage::ASKING;
    DbgPrint("disk check app: %s\n", required ? "required (after a power cut)" : "asking (started by hand)");
    SDL_Thread *thread = nullptr;
    bool mended = false;      // a check changed a volume
    ULONG damage = 0;         // the damage the checks left, on every volume
    int named = 0;            // the files the volume's report names
    int file = 0;             // the one the question is about
    ULONG cutMask = 0;        // the files of the volume to cut: bit n for the report's file n
    std::string fileShown;    // its path, as the dialog shows it
    Outcome outcome = Outcome::NOTHING;
    Clock::time_point start = Clock::now();
    float lastTime = 0;   // the last frame's time, seconds since the start
    float stageSince = 0; // when what is shown began (a stage, or a file's question)

    // Starts the kernel's check of a volume on its own thread: with DISK_CHECK_TRUNCATE the report goes in as the last check left it.
    auto startCall = [&](int volume, ULONG options) {
        call.Volume = volume;
        call.Options = options;
        if (!(options & DISK_CHECK_TRUNCATE))
            call.Report = {sizeof(call.Report)};
        SDL_SetAtomicInt(&call.Done, 0);
        thread = SDL_CreateThread(CallKernel, "disk check", &call);
        if (!thread)
            CallKernel(&call);
        stage = Stage::CHECKING;
    };
    // The volume's check is over: on to the next volume, or to the result.
    auto finishVolume = [&]() {
        bool last = call.Volume + 1 == static_cast<int>(SDL_arraysize(VOLUMES));
        if (call.Status < 0) {
            damage += call.Volume < VOLUMES_ON_EVERY_DISK; // else: a partition this disk does not have, or one never formatted
        } else {
            mended |= call.Report.Repaired != 0;
            damage += call.Report.Damage;
            last |= call.Report.WholeDisk != 0; // an exFAT disk is one volume: its check covered it
        }
        if (!last)
            return startCall(call.Volume + 1, DISK_CHECK_REPAIR);
        outcome = damage ? Outcome::NOT_MENDED : mended ? Outcome::REPAIRED : Outcome::NOTHING;
        DbgPrint("disk check app: %s\n", DescribeOutcome(outcome));
        // The user is told: a required check has been made, whatever it left, and the next power-on does not ask again.
        if (required && damage) {
            DISK_CHECK_REPORT told = {sizeof(told)};
            call.Kernel(VOLUMES[0], DISK_CHECK_STATE_ONLY | DISK_CHECK_ACKNOWLEDGE, &told);
        }
        stage = Stage::RESULT;
    };

    for (;;) {
        float t = std::chrono::duration<float>(Clock::now() - start).count();
        float dt = std::min(0.1f, t - lastTime);
        lastTime = t;
        bool pressedA = false, pressedB = false;
        for (pad::Event event; pad::NextEvent(&event);) {
            pressedA |= event.pressed && event.button == pad::Button::A;
            pressedB |= event.pressed && event.button == pad::Button::B;
        }
        // A required check has no way round it, and goes on without a press after a while (and at once without a screen).
        bool waitedOut = required && (!screenOpen || t - stageSince >= SECONDS_WITHOUT_A);
        Stage shown = stage;
        int fileShownBefore = file;
        if (stage == Stage::ASKING && pressedB) {
            DbgPrint("disk check app: declined\n");
            End(screenOpen, true);
        } else if ((stage == Stage::REQUIRED || stage == Stage::ASKING) && (pressedA || waitedOut)) {
            DbgPrint("disk check app: checking\n");
            startCall(0, DISK_CHECK_REPAIR);
        } else if (stage == Stage::CHECKING && SDL_GetAtomicInt(&call.Done)) {
            if (thread)
                SDL_WaitThread(thread, nullptr);
            thread = nullptr;
            named = call.Status >= 0 && !(call.Options & DISK_CHECK_TRUNCATE) ? CountNamedFiles(call.Report) : 0;
            if (named) { // files with a broken chain: the user says for each whether it is cut
                file = 0;
                cutMask = 0;
                stage = Stage::CUTTING;
                DbgPrint("disk check app: %d damaged files\n", named);
            } else {
                finishVolume();
            }
        } else if (stage == Stage::CUTTING && (pressedA || pressedB || waitedOut)) {
            DbgPrint("disk check app: %s %s\n", pressedA ? "truncating" : "leaving", call.Report.Files[file]);
            if (pressedA)
                cutMask |= 1u << file;
            if (++file == named) {
                if (cutMask) {
                    call.Report.TruncateMask = cutMask;
                    startCall(call.Volume, DISK_CHECK_REPAIR | DISK_CHECK_TRUNCATE);
                } else {
                    finishVolume();
                }
            }
        } else if (stage == Stage::RESULT && (pressedA || waitedOut)) {
            End(screenOpen, true);
        }
        if (stage != shown || file != fileShownBefore)
            stageSince = t;
        if (stage == Stage::CUTTING)
            fileShown = DescribeFile(call, file);
        if (screenOpen)
            DrawFrame(stage, outcome, fileShown, width, t, dt);
        else
            SDL_Delay(10);
    }
}
