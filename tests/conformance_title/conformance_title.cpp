// OXOS conformance title (XODK): makes the kernel calls titles make and keeps what each returned, so that the same title run on a stock kernel and on OXOS
// shows where the two answer differently (tests/conformance_test.py runs it in xemu and compares; make -C kernel test_conformance,
// conformance_reference). Nothing here knows what the answers should be: the stock kernel's are recorded by running the title on it.
//
// The checks are tables of small functions, one file per block (checks_memory.cpp, checks_objects.cpp, checks_threads.cpp, checks_files.cpp,
// checks_runtime.cpp, checks_system.cpp; conformance.h says how to add one). Each records up to MAX_WORDS 32-bit result words into XkConformance, which the
// runner finds in the console's memory by its signature. A check is marked as running before it starts, so the runner can name a check that hangs or halts
// the kernel; it then starts the title again with that check in D:\skip_checks.txt, the list of ids this run leaves out (one per line; a line `+id`
// instead runs only the ids listed so).
//
// The checks use kernel calls only, in the order of the tables, the ones marked LATE after the others and those marked LAST at the end. When a check
// halts the kernel, the runner reads why from the kernel's own record of it, whose address the block holds. SDL (tools/sdl_screen) starts once the
// results are complete, to show the counts on the screen.
#include "conformance.h"

#include <cstring>

#include "sdl_screen.h"

namespace conformance {
namespace {

constexpr ULONG MAX_CHECKS = 128;
constexpr ULONG MAX_WORDS = 32;

// A check's State; 0 until its turn comes.
constexpr ULONG CHECK_RUNNING = 1, CHECK_DONE = 2, CHECK_SKIPPED = 3;

// One check's results.
struct CHECK_RESULT {
    char Id[48];           // its id, zero padded
    char Words[640];       // the names of its result words, comma separated, zero padded
    ULONG State;           // 0 (not run yet), CHECK_RUNNING, CHECK_DONE or CHECK_SKIPPED
    ULONG WordCount;       // the result words it recorded (more than MAX_WORDS: the rest were dropped)
    ULONG Word[MAX_WORDS]; // the result words
};

} // namespace
} // namespace conformance

// The kernel's record of the bug check that halted it (export 162): the code and its four parameters, zeros while it runs.
extern "C" __declspec(dllimport) ULONG KiBugCheckData[5];

// The results, for tests/conformance_test.py. The layout is fixed (the test reads it).
volatile struct {
    char Magic[8];              // "XKCONFRM"
    ULONG Version, Self;        // 1; the block's own address (0 in copies of the image)
    ULONG Done;                 // 1 when every check has run or was skipped
    ULONG CheckCount;           // the checks in Check
    ULONG Running;              // the index of the check that is running, CheckCount when none is
    ULONG ResultSize;           // sizeof(CHECK_RESULT)
    ULONG BugCheckData;         // the address of KiBugCheckData
    conformance::CHECK_RESULT Check[conformance::MAX_CHECKS];
} XkConformance = {{'X', 'K', 'C', 'O', 'N', 'F', 'R', 'M'}, 1};

namespace conformance {
namespace {

// The blocks, in the order their checks run and are listed.
const CHECK_BLOCK *const BLOCKS[] = {&MemoryChecks, &ObjectChecks, &ThreadChecks, &FileChecks, &RuntimeChecks, &SystemChecks};

// The check of each entry of XkConformance.Check.
const CHECK *Checks[MAX_CHECKS];

// The entry of XkConformance.Check that Record fills: the running check's.
volatile CHECK_RESULT *RunningResult;

// --- The skip list

// The list's text: D:\skip_checks.txt, at most this much of it.
constexpr ULONG SKIP_LIST_BYTES = 8192;
char SkipList[SKIP_LIST_BYTES + 1];

// True when the list has a line `+id`: only the ids listed so run.
bool SkipListSelects;

// Reads D:\skip_checks.txt; without the file every check runs.
void ReadSkipList() {
    STRING path = MakeString("\\??\\D:\\skip_checks.txt");
    OPEN_RESULT file = OpenPath(path, READ_ACCESS, 0, FILE_SHARE_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE);
    if (!file.Handle)
        return;
    IO_STATUS_BLOCK iosb = {};
    if (NT_SUCCESS(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, SkipList, SKIP_LIST_BYTES, nullptr)))
        SkipList[iosb.Information] = 0;
    CloseHandle(file.Handle);
    SkipListSelects = SkipList[0] == '+' || std::strstr(SkipList, "\n+") != nullptr;
}

// True when the list has the line `id` (with prefix 0) or `+id` (with prefix '+').
bool IsListed(const char *id, char prefix) {
    size_t length = std::strlen(id);
    for (const char *line = SkipList; *line;) {
        const char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            end++;
        const char *text = line;
        if (prefix && *text == prefix)
            text++;
        else if (prefix)
            text = end;
        if (static_cast<size_t>(end - text) == length && std::memcmp(text, id, length) == 0)
            return true;
        line = end;
        while (*line == '\n' || *line == '\r')
            line++;
    }
    return false;
}

// True when this run leaves the check out.
bool IsSkipped(const char *id) {
    if (SkipListSelects)
        return !IsListed(id, '+');
    return IsListed(id, 0);
}

// --- Running the checks

// Copies the tables' ids and word names into the result block.
void ListChecks() {
    ULONG count = 0;
    for (const CHECK_BLOCK *block : BLOCKS) {
        for (ULONG i = 0; i < block->Count && count < MAX_CHECKS; i++) {
            const CHECK &check = block->Checks[i];
            volatile CHECK_RESULT &result = XkConformance.Check[count];
            for (ULONG c = 0; check.Id[c] && c < sizeof(result.Id) - 1; c++)
                result.Id[c] = check.Id[c];
            for (ULONG c = 0; check.Words[c] && c < sizeof(result.Words) - 1; c++)
                result.Words[c] = check.Words[c];
            Checks[count++] = &check;
        }
    }
    XkConformance.ResultSize = sizeof(CHECK_RESULT);
    XkConformance.BugCheckData = reinterpret_cast<ULONG>(&KiBugCheckData);
    XkConformance.Running = count;
    XkConformance.CheckCount = count;
}

// Runs the checks of one order: 0, LATE or LAST.
void RunChecks(ULONG order) {
    for (ULONG i = 0; i < XkConformance.CheckCount; i++) {
        const CHECK &check = *Checks[i];
        if (check.Order != order)
            continue;
        volatile CHECK_RESULT &result = XkConformance.Check[i];
        if (IsSkipped(check.Id)) {
            result.State = CHECK_SKIPPED;
            continue;
        }
        RunningResult = &result;
        XkConformance.Running = i;
        result.State = CHECK_RUNNING;
        check.Run();
        result.State = CHECK_DONE;
        XkConformance.Running = XkConformance.CheckCount;
    }
}

// How many checks ended in this state.
ULONG CountChecks(ULONG state) {
    ULONG count = 0;
    for (ULONG i = 0; i < XkConformance.CheckCount; i++) {
        if (XkConformance.Check[i].State == state)
            count++;
    }
    return count;
}

} // namespace

void Record(ULONG value) {
    volatile CHECK_RESULT &result = *RunningResult;
    if (result.WordCount < MAX_WORDS)
        result.Word[result.WordCount] = value;
    result.WordCount = result.WordCount + 1;
}

void RecordDigest(const ULONG digest[5]) {
    for (ULONG i = 0; i < 5; i++)
        Record(digest[i]);
}

void RecordBytes(const void *bytes, ULONG length, ULONG words) {
    auto data = static_cast<const UCHAR *>(bytes);
    for (ULONG w = 0; w < words; w++) {
        ULONG value = 0;
        for (ULONG b = 0; b < 4 && w * 4 + b < length; b++)
            value |= static_cast<ULONG>(data[w * 4 + b]) << (8 * b);
        Record(value);
    }
}

} // namespace conformance

int main() {
    using namespace conformance;
    CaptureEntryState();
    ListChecks();
    XkConformance.Self = reinterpret_cast<ULONG>(&XkConformance);
    ReadSkipList();
    RemoveTree(SCRATCH_FOLDER);
    MakeFolder(SCRATCH_FOLDER);
    RunChecks(0);
    RunChecks(LATE);
    RunChecks(LAST);
    RemoveTree(SCRATCH_FOLDER);
    XkConformance.Done = 1;

    // The counts go on the screen for a run by hand; the runner has all it needs by now.
    if (!sdl_screen::Open(false))
        DbgPrint("conformance title: SDL: %s\n", SDL_GetError());
    sdl_screen::Print("OXOS conformance title\n\n");
    sdl_screen::Print("%lu checks: %lu done, %lu skipped\n", XkConformance.CheckCount, CountChecks(CHECK_DONE), CountChecks(CHECK_SKIPPED));
    sdl_screen::ShowForever();
}
