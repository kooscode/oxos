// Test extension (spec/oxos_internal/07_exfat_driver.md §2.0b, spec/stock/04b): file operations on the hard disk in a tight loop while the dashboard runs,
// for the power-cut test (make test_power_cut, tests/power_cut_test.py), which stops xemu at a random moment and checks the volume the cut leaves. In
// E:\power_cut one file goes round: replaced by a longer and a shorter one (FILE_OVERWRITE_IF, FILE_SUPERSEDE), cut down through its end-of-file
// information, renamed to a name that needs more exFAT name entries, moved to a second folder and back under its short name; another file is created and
// deleted, then created again and renamed over a save file in its folder with replace, as a title saves, and a new file in the first folder is moved over
// the save file with replace; and one more is written once and never touched again.
//
// The log, on the serial port only (a log file would be more writes on the disk under test), tells the test what the disk must hold and which step the cut
// interrupted: first the steps, "step INDEX KIND PATH [LENGTH or NEW PATH]" (the paths as E: has them), then "start", then a line "N INDEX" as each step
// begins, N counting from 1; a step has finished when the next one's line is there. A step that fails logs "N failed STATUS" and ends the loop. The lines
// are short because the serial port takes longer than the file operations do.
#include <oxos_sdk.h>

namespace {

constexpr char FOLDER[] = "\\Device\\Harddisk0\\Partition1\\power_cut";
constexpr char FOLDER_A[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\a";
constexpr char FOLDER_B[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\b";
constexpr char UNTOUCHED[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\a\\untouched";  // written once
constexpr char SHORT_NAME[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\a\\short";     // 5 characters: one exFAT name entry
constexpr char LONG_NAME[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\a\\a_name_of_forty_characters_for_power_cut";  // 40: three name entries
constexpr char MOVED_NAME[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\b\\a_name_of_forty_characters_for_power_cut"; // the same name in the other folder
constexpr char CREATED[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\b\\created";
constexpr char SAVE[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\b\\save";         // replaced twice a round
constexpr char NEW_SAVE[] = "\\Device\\Harddisk0\\Partition1\\power_cut\\a\\new_save"; // moved over the save file
constexpr ULONG DRIVE_LENGTH = sizeof("\\Device\\Harddisk0\\Partition1") - 1; // what the log leaves off each path

// File lengths in bytes: with the test disks' 16 KB clusters 10, 1, 5 and 2 clusters, and 3 and 2 for the other two files. LONGER, SUPERSEDED and
// CREATED_LENGTH are whole sectors, which the driver transfers straight from the buffer in one piece: a round's time then goes to the steps' changes of
// entries and clusters, where a cut matters, not to the data. The others end inside a sector and go through the driver's block cache, 4 KB at a time.
constexpr ULONG LONGER = 153600, SHORTER = 5000, SUPERSEDED = 71680, CUT_DOWN = 20000, UNTOUCHED_LENGTH = 40000, CREATED_LENGTH = 30720;

// What a step does to its file: WRITE and SUPERSEDE create it or replace the one there (FILE_OVERWRITE_IF, FILE_SUPERSEDE) and write Length bytes; CREATE is
// the SDK's whole-file write of a new file, which asks for its space first; TRUNCATE sets its end-of-file information to Length; RENAME gives it NewPath's
// name in its own folder, MOVE the whole NewPath, REPLACE the whole NewPath and replaces the file there.
enum class KIND { MAKE_FOLDER, WRITE, SUPERSEDE, CREATE, TRUNCATE, RENAME, MOVE, REPLACE, REMOVE };
constexpr const char *KIND_NAMES[] = {"mkdir", "write", "supersede", "create", "truncate", "rename", "move", "replace", "delete"}; // in the log, by KIND

// A step: what it does, and to which file.
struct STEP {
    KIND Kind;
    const char *Path;
    ULONG Length;        // WRITE, SUPERSEDE, CREATE, TRUNCATE
    const char *NewPath; // RENAME, MOVE, REPLACE
};

// The steps: the first SETUP_STEPS once, the others round and round. The round's first write finds the 2 clusters the last round left (the first time, no
// file); its last move goes back to the first folder and to a name with another number of name entries in one step.
constexpr STEP STEPS[] = {
    {KIND::MAKE_FOLDER, FOLDER, 0, nullptr},
    {KIND::MAKE_FOLDER, FOLDER_A, 0, nullptr},
    {KIND::MAKE_FOLDER, FOLDER_B, 0, nullptr},
    {KIND::CREATE, UNTOUCHED, UNTOUCHED_LENGTH, nullptr},
    {KIND::CREATE, SAVE, CREATED_LENGTH, nullptr},
    {KIND::WRITE, SHORT_NAME, LONGER, nullptr},
    {KIND::WRITE, SHORT_NAME, SHORTER, nullptr},
    {KIND::SUPERSEDE, SHORT_NAME, SUPERSEDED, nullptr},
    {KIND::TRUNCATE, SHORT_NAME, CUT_DOWN, nullptr},
    {KIND::RENAME, SHORT_NAME, 0, LONG_NAME},
    {KIND::MOVE, LONG_NAME, 0, MOVED_NAME},
    {KIND::MOVE, MOVED_NAME, 0, SHORT_NAME},
    {KIND::CREATE, CREATED, CREATED_LENGTH, nullptr},
    {KIND::REMOVE, CREATED, 0, nullptr},
    {KIND::CREATE, CREATED, CREATED_LENGTH, nullptr},
    {KIND::REPLACE, CREATED, 0, SAVE},
    {KIND::CREATE, NEW_SAVE, CREATED_LENGTH, nullptr},
    {KIND::REPLACE, NEW_SAVE, 0, SAVE},
};
constexpr ULONG SETUP_STEPS = 5, STEP_COUNT = sizeof(STEPS) / sizeof(STEPS[0]); // the folders, the untouched file and the save file; all of STEPS

constexpr ULONG SLICE_MS = 100; // how long one RunLoop call goes on working: the kernel logs a call that takes over 500 ms

ULONG Sequence;         // the number of the step in the log, from 1
ULONG NextStep;         // the index in STEPS of the step to run next
bool Stopped;           // a step failed: nothing more is done
ULONG Data[LONGER / 4]; // what a write puts in a file: its first word the number of the writing step, each other word a value of its place (FillData)

// --- The steps

// The words every write takes its bytes from, each different, so that a cluster in the wrong place shows; the test computes the same
// (tests/power_cut_test.py, DATA_WORDS). Once: filling the buffer for each write would take most of a step's time, with nothing changing on the disk.
void FillData() {
    for (ULONG i = 0; i < LONGER / 4; i++)
        Data[i] = i * 0x9E3779B1;
}

// Writes Length bytes to the open file: the first word is the number of this step, which tells the test which write a file's bytes are from.
NTSTATUS WriteData(HANDLE File, ULONG Length) {
    Data[0] = Sequence;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = 0;
    return NtWriteFile(File, nullptr, nullptr, nullptr, &iosb, Data, Length, &at);
}

// Creates the file or replaces the one there, as Disposition says, and writes Length bytes in one write.
NTSTATUS WriteFile(const char *Path, ULONG Disposition, ULONG Length) {
    HANDLE file;
    NTSTATUS status = oxos_file_create(Path, GENERIC_WRITE, 0, Disposition, FILE_NON_DIRECTORY_FILE, &file, 0);
    if (NT_SUCCESS(status)) {
        status = WriteData(file, Length);
        NtClose(file);
    }
    return status;
}

// A file through the SDK's whole-file write, which asks for Length bytes of space as it creates it.
NTSTATUS CreateFile(const char *Path, ULONG Length) {
    Data[0] = Sequence;
    return oxos_file_write(Path, Data, Length);
}

// Cuts the file down to Length bytes through its end-of-file information.
NTSTATUS TruncateFile(const char *Path, ULONG Length) {
    HANDLE file;
    NTSTATUS status = oxos_file_open(Path, GENERIC_WRITE, 0, FILE_NON_DIRECTORY_FILE, &file);
    if (NT_SUCCESS(status)) {
        IO_STATUS_BLOCK iosb;
        LARGE_INTEGER end;
        end.QuadPart = Length;
        status = NtSetInformationFile(file, &iosb, &end, sizeof(end), FileEndOfFileInformation);
        NtClose(file);
    }
    return status;
}

// The rename information a title passes to NtSetInformationFile (FileRenameInformation).
struct RENAME_INFORMATION {
    BOOLEAN ReplaceIfExists; // a file already under the new name is replaced
    HANDLE RootDirectory;    // none: FileName is a whole path
    OBJECT_STRING FileName;  // the new name
};

// Gives the file the whole NewPath and replaces the file there, as a title saving over its old file does (the SDK's rename never replaces).
NTSTATUS ReplaceFile(const char *Path, const char *NewPath) {
    HANDLE file;
    NTSTATUS status = oxos_file_open(Path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_NON_DIRECTORY_FILE, &file);
    if (NT_SUCCESS(status)) {
        USHORT length = (USHORT)strlen(NewPath);
        RENAME_INFORMATION rename = {TRUE, nullptr, {length, (USHORT)(length + 1), (PCHAR)NewPath}};
        IO_STATUS_BLOCK iosb;
        status = NtSetInformationFile(file, &iosb, &rename, sizeof(rename), FileRenameInformation);
        NtClose(file);
    }
    return status;
}

// One step's file operation, and its status.
NTSTATUS RunStep(const STEP &Step) {
    switch (Step.Kind) {
    case KIND::MAKE_FOLDER:
        return oxos_directory_create(Step.Path);
    case KIND::WRITE:
        return WriteFile(Step.Path, FILE_OVERWRITE_IF, Step.Length);
    case KIND::SUPERSEDE:
        return WriteFile(Step.Path, FILE_SUPERSEDE, Step.Length);
    case KIND::CREATE:
        return CreateFile(Step.Path, Step.Length);
    case KIND::TRUNCATE:
        return TruncateFile(Step.Path, Step.Length);
    case KIND::RENAME:
        return oxos_file_rename(Step.Path, strrchr(Step.NewPath, '\\') + 1);
    case KIND::MOVE:
        return oxos_file_rename(Step.Path, Step.NewPath);
    case KIND::REPLACE:
        return ReplaceFile(Step.Path, Step.NewPath);
    default: // KIND::REMOVE
        return oxos_file_delete(Step.Path);
    }
}

// --- The log and the loop

// One line for each step of STEPS, then "start".
void LogSteps() {
    for (ULONG i = 0; i < STEP_COUNT; i++) {
        const STEP &step = STEPS[i];
        const char *kind = KIND_NAMES[(ULONG)step.Kind], *path = step.Path + DRIVE_LENGTH;
        if (step.NewPath)
            oxos_log("step %lu %s %s %s", (unsigned long)i, kind, path, step.NewPath + DRIVE_LENGTH);
        else if (step.Length)
            oxos_log("step %lu %s %s %lu", (unsigned long)i, kind, path, (unsigned long)step.Length);
        else
            oxos_log("step %lu %s %s", (unsigned long)i, kind, path);
    }
    oxos_log("start");
}

// The test's orderly rounds (its settings end_after and end_with): after EndAfter steps the extension ends the boot itself, with a reset (EndWith 1) or a
// power-off (2), so that the kernel finishes its work on the disk as it does for the reset and the power button. 0: never, the test cuts the power.
ULONG EndAfter, EndWith;

// Nothing on the disk yet: the title waits for this call, the steps run in the loop.
BOOLEAN ExtensionStart(void) {
    oxos_set_log_target(OXOS_LOG_SERIAL);
    EndAfter = oxos_setting_number("end_after", 0);
    EndWith = oxos_setting_number("end_with", 1);
    FillData();
    LogSteps();
    return TRUE;
}

// Steps for SLICE_MS, one after the other, each after its line in the log.
void ExtensionRunLoop(void) {
    ULONG start = KeTickCount;
    if (EndAfter && Sequence >= EndAfter && !Stopped) {
        Stopped = true;
        oxos_log("end %lu", (unsigned long)EndWith);
        if (EndWith == 2)
            HalInitiateShutdown();
        else
            oxos_console_reset(OXOS_RESET_WARM);
        return;
    }
    while (!Stopped && KeTickCount - start < SLICE_MS) {
        oxos_log("%lu %lu", (unsigned long)++Sequence, (unsigned long)NextStep);
        NTSTATUS status = RunStep(STEPS[NextStep]);
        if (!NT_SUCCESS(status)) {
            oxos_log("%lu failed %#lx", (unsigned long)Sequence, (unsigned long)status);
            Stopped = true;
        }
        if (++NextStep == STEP_COUNT)
            NextStep = SETUP_STEPS;
    }
}

} // namespace

OXOS_DEFINE_EXTENSION(.Name = "power_cut", .Version = "1.0.0", .Start = ExtensionStart, .RunLoop = ExtensionRunLoop);
