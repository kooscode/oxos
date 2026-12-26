// oxos_disk_check.xbe, the disk check (spec/oxos_internal/61): one dialog of XODK's widgets in OXOS's look, over its background. The kernel starts it before
// the dashboard at a power-on that finds the exFAT disk was in use when the power went: it then says that a disk check is required, which cannot be
// declined, has the kernel check and mend each of the disk's volumes (export 417, oxos_disk_check: the checking itself is the kernel's, on the mounted
// volumes), asks for each file whose chain is broken whether to cut it at the break or leave it, says what came of it, and ends with a quick reboot
// that leaves the launch data page alone, so the kernel goes on with that power-on's title. Started by hand it asks first, and the dashboard comes back
// after it. Each step goes to the debug log (the serial port of a SERIAL=1 kernel), which is what its test follows (tests/disk_check_test.py).
#include <oxos_kernel.h>

#include <SDL3/SDL.h>
#include <xodk/console/system.hpp>
#include <xodk/title/title.hpp>
#include <xodk/ui/ui.hpp>

#include <string>

#include "../oxos_theme/oxos_theme.hpp"

namespace {

namespace ui = xodk::ui;

constexpr uint32_t DISK_CHECK_ORDINAL = 417; // oxos_disk_check: only an OXOS kernel with the disk check has it
// A required check goes on by itself after this long without a press, at its notice, at a file's question (the file is left as it is) and at its
// result: a console with no controller plugged in must still get through its power-on.
constexpr float SECONDS_WITHOUT_A = 10;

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

// Closes the screen, so the title after it finds the GPU stopped, and goes back to the title that started it with a way back (the Boot Manager's TOOLS);
// else quick-reboots, so the kernel goes on with the title the power-on chose, or the dashboard comes back. Both stop the USB controllers too.
[[noreturn]] void End() {
    std::string caller = xodk::title::GetCallerPath();
    DbgPrint("disk check app: ended%s%s\n", caller.empty() ? "" : ", back to ", caller.c_str());
    ui::Close();
    if (!caller.empty())
        xodk::title::ReturnToCaller();
    xodk::title::QuickReboot();
}

// A dialog of the app: on a required check it goes on by itself after a while, with the answer that changes nothing.
ui::Dialog MakeDialog(ui::DialogKind kind, const std::string &title, bool required) {
    ui::Dialog dialog;
    dialog.kind = kind;
    dialog.title = title;
    if (required) {
        dialog.timeout = SECONDS_WITHOUT_A;
        dialog.timeoutAnswer = ui::DialogAnswer::CANCEL;
    }
    return dialog;
}

// One call of the kernel's check on its own thread, with the box for work under way on the screen until it returns.
void Check(CALL &call, int volume, ULONG options, bool screenOpen) {
    call.Volume = volume;
    call.Options = options;
    if (!(options & DISK_CHECK_TRUNCATE))
        call.Report = {sizeof(call.Report)}; // with it the report goes in as the last check left it
    SDL_SetAtomicInt(&call.Done, 0);
    SDL_Thread *thread = SDL_CreateThread(CallKernel, "disk check", &call);
    if (!thread)
        CallKernel(&call);
    auto isDone = [&call](ui::Dialog &) {
        return SDL_GetAtomicInt(&call.Done) != 0;
    };
    if (screenOpen) {
        ui::Dialog wait = MakeDialog(ui::DialogKind::WAIT, "Checking the disk", false);
        wait.alert = "Don't turn the console off";
        wait.sweep = true;
        ui::Wait(wait, isDone);
    }
    if (thread)
        SDL_WaitThread(thread, nullptr);
}

} // namespace

int main() {
    static CALL call = {}; // its report is 2 KB: not on the stack
    call.Kernel = reinterpret_cast<DiskCheck>(xodk::console::system::FindKernelExport(DISK_CHECK_ORDINAL));
    if (!call.Kernel)
        End(); // another kernel: nothing to ask and nothing to do
    // Started by the kernel after a power cut, or by hand: the kernel says which.
    call.Report = {sizeof(call.Report)};
    bool required = call.Kernel(VOLUMES[0], DISK_CHECK_STATE_ONLY, &call.Report) >= 0 && call.Report.NotClosed;
    bool screenOpen = ui::Open(oxos_theme::Make());
    if (screenOpen)
        oxos_theme::LoadFonts();
    if (!screenOpen && !required)
        End(); // no screen to ask on
    // A required check has no way round it, and is made with or without a screen.
    DbgPrint("disk check app: %s\n", required ? "required (after a power cut)" : "asking (started by hand)");
    if (required) {
        if (screenOpen) {
            ui::Dialog notice = MakeDialog(ui::DialogKind::NOTICE, "Disk check required", true);
            notice.detail = "The console was not safely powered off.\nA disk check is required.";
            notice.closeWithB = false; // no way round it: only A, or the time, goes on
            ui::Notify(notice);
        }
    } else if (!ui::Ask(MakeDialog(ui::DialogKind::QUESTION, "Run a disk check?", false))) {
        DbgPrint("disk check app: declined\n");
        End();
    }
    DbgPrint("disk check app: checking\n");
    bool mended = false; // a check changed a volume
    ULONG damage = 0;    // the damage the checks left, on every volume
    for (int volume = 0; volume < static_cast<int>(SDL_arraysize(VOLUMES)); volume++) {
        Check(call, volume, DISK_CHECK_REPAIR, screenOpen);
        if (call.Status < 0) {
            damage += volume < VOLUMES_ON_EVERY_DISK; // else: a partition this disk does not have, or one never formatted
            continue;
        }
        // Files with a broken chain: the user says for each whether it is cut, and the ones to cut are cut by a second check of the volume.
        int named = CountNamedFiles(call.Report);
        ULONG cutMask = 0;
        if (named)
            DbgPrint("disk check app: %d damaged files\n", named);
        for (int file = 0; file < named; file++) {
            // The user's words (2026-12-11), and the file's path under them.
            ui::Dialog question = MakeDialog(ui::DialogKind::QUESTION, "Repair/Truncate the damaged file?", required);
            question.detail = DescribeFile(call, file);
            bool cut = screenOpen && ui::Ask(question);
            DbgPrint("disk check app: %s %s\n", cut ? "truncating" : "leaving", call.Report.Files[file]);
            if (cut)
                cutMask |= 1u << file;
        }
        if (cutMask) {
            call.Report.TruncateMask = cutMask;
            Check(call, volume, DISK_CHECK_REPAIR | DISK_CHECK_TRUNCATE, screenOpen);
            if (call.Status < 0) {
                damage++;
                continue;
            }
        }
        mended |= call.Report.Repaired != 0;
        damage += call.Report.Damage;
        if (call.Report.WholeDisk)
            break; // an exFAT disk is one volume: its check covered it
    }
    Outcome outcome = damage ? Outcome::NOT_MENDED : mended ? Outcome::REPAIRED : Outcome::NOTHING;
    DbgPrint("disk check app: %s\n", DescribeOutcome(outcome));
    // The user is told: a required check has been made, whatever it left, and the next power-on does not ask again.
    if (required && damage) {
        DISK_CHECK_REPORT told = {sizeof(told)};
        call.Kernel(VOLUMES[0], DISK_CHECK_STATE_ONLY | DISK_CHECK_ACKNOWLEDGE, &told);
    }
    if (screenOpen) {
        ui::Dialog result = MakeDialog(ui::DialogKind::NOTICE, HeadOutcome(outcome), required);
        result.closeWithB = false; // A OK, as it says
        ui::Notify(result);
    }
    End();
}
