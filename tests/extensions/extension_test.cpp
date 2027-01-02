// Test extension for the kernel extension loader (spec/oxos_internal/34 §9.3), run by tests/boot_test.py --extensions: it records in its state page what the
// kernel did, for the test to read back after quick reboots.
#include <oxos_sdk.h>
#include "trap_page.h"

static BOOLEAN ExtensionStart(void);
static void ExtensionRunLoop(void);
static void ExtensionTerminate(void);

OXOS_DEFINE_EXTENSION(.Name = "extension_test", .Version = "1.0.0", .Start = ExtensionStart, .RunLoop = ExtensionRunLoop, .Terminate = ExtensionTerminate);

#define SAVED_MAGIC 0x54534F58UL // "XOST"
#define OWN_STATE 0x00AB0000UL // the bits Start sets in its own entry (spec/oxos_internal/34 §4.5): the high 16 only, the kernel's stay
#define OWN_FILE "\\Device\\Harddisk0\\Partition2\\OXOS\\extensions\\extension_test.xos"

// The state page as boot_test.py reads it (words, in this order).
struct SAVED {
    ULONG Magic;
    ULONG Launches;           // Start calls since the cold boot
    ULONG Generation;         // oxos_launch_number() at the last Start
    ULONG GenerationMismatch; // a Start whose launch number was not Launches
    ULONG Terminates;         // ExtensionTerminate calls
    ULONG RunLoopCalls;       // ExtensionRunLoop calls, all launches
    ULONG LoopAfterTerminate; // ExtensionRunLoop calls after this launch's Terminate (must stay 0: the loop stops first)
    ULONG Loading;            // title-loading events
    ULONG Loaded;             // title-loaded events
    ULONG Exiting;            // title-exiting events
    LONG OpenCalls;           // the title's NtOpenFile calls through the hook (not its own: they start below it)
    ULONG LastTitleId;        // the title ID of the last title-loaded event
    ULONG SettingOk;          // oxos_setting("Answer") was "42" at every Start
    ULONG FileOk;             // oxos_file_read read the extension's own file
    ULONG FileOps;            // the file and folder functions' round trip at the first launch: 1 passed, else the first step that failed (2, 3, ...)
    ULONG OwnSettingsOk;      // the settings of extension_test.ini at every Start: "own" there, and "both" from there, not from oxos_extensions.ini
    ULONG DataOk;             // oxos_ini_section at the first launch: 1 passed, else the first step that failed (2, 3, ...)
    ULONG TrainerMark;        // the test title's XkTitleTrainerMark, read when it exits (the setting trainer_mark gives its address)
    ULONG TrainerLaunches;    // exits of the test title (the setting trainer_title) at which it was read
    ULONG ToastQueueOk;       // at every Start: a toast queued with an id, a three-line one refused (spec/oxos_internal/36 §5)
    ULONG ToastsShown;        // its toasts' shown events, all launches
    ULONG ToastsHidden;       // their hidden events
    ULONG ToastOthers;        // events with an id that is not this launch's toast (must stay 0: only the extension's own toasts)
    ULONG ListOk;             // oxos_extension_count/info at every launch (spec/oxos_internal/34 §4.5): 1 passed, else the first step that failed
    ULONG CppOk;              // C++ at every Start (spec/oxos_internal/34 §8.3): 1 passed, else the first step that failed
    ULONG DiskCheckOk;        // oxos_disk_check of C: at the first launch (spec/oxos_internal/61): 1 passed, else the first step that failed
    ULONG DiskCheckLost;      // the lost clusters it counted there (the test's own disk writer leaves a deleted file's clusters allocated)
    ULONG CodeOk;             // oxos_code_allocate and oxos_code_free at every Start (spec/oxos_internal/34 §8.2): 1 passed, else the first step that failed
    ULONG TrapOk;             // its trap handler beside chain's at every launch (spec/oxos_internal/50 §4.1): 1 passed, else the first step that failed
};

static SAVED *Saved;
static ULONG ToastId;         // this launch's toast
static BOOLEAN OwnFileOpened; // this launch's RunLoop opened the extension's own file
static BOOLEAN Terminated;    // this launch's Terminate has run
static TRAP_PAGE Trap;        // the page its trap handler answers for

static NTSTATUS NTAPI CountNtOpenFile(PHANDLE File, ACCESS_MASK Access, POBJECT_ATTRIBUTES Name, PIO_STATUS_BLOCK Iosb, ULONG Share, ULONG Options) {
    InterlockedIncrement(&Saved->OpenCalls);
    return oxos_next(NtOpenFile)(File, Access, Name, Iosb, Share, Options);
}

// UserData is the counter each event registered with.
static void CountLoading(const OXOS_TITLE_LOADING *Title, void *UserData) {
    ++*(ULONG *)UserData;
}

constexpr ULONG TRAP_VALUE = 0x50415254; // "TRAP", in the page its handler answers for

// Every extension has started, chain with a handler of its own: each got its own faults. Then its handler goes, which must leave chain's (chain checks it in
// its own title-loaded event, after this one). 1 when all is right, else the first step that is not.
static ULONG CheckTrapHandler(void) {
    if (Trap.Declined != 1) // chain's fault in its Start: asked first, and left it
        return 4;
    if (Trap.ReadAway() != TRAP_VALUE)
        return 5;
    if (oxos_trap_handler(TRAP_PAGE::Handle, nullptr) != (NTSTATUS)0x80000011) // STATUS_DEVICE_BUSY: one each
        return 6;
    return oxos_trap_handler(nullptr, nullptr) == STATUS_SUCCESS ? 1 : 7;
}

static void CountLoaded(const OXOS_TITLE_LOADED *Title, void *UserData) {
    ++*(ULONG *)UserData;
    if (Saved->TrapOk == 1)
        Saved->TrapOk = CheckTrapHandler();
    Saved->LastTitleId = Title->TitleId;
}

// The title-exiting event: the title is still in memory. In the test title (the setting trainer_title), the mark its trainer wrote before it started
// (oxos_trainers.xos ran it, the setting trainer_mark gives its address).
static void CountExiting(const OXOS_TITLE_EXITING *Title, void *UserData) {
    ++*(ULONG *)UserData;
    ULONG markAddress = strtoul(oxos_setting("trainer_mark") ? oxos_setting("trainer_mark") : "0", nullptr, 16);
    ULONG markTitle = strtoul(oxos_setting("trainer_title") ? oxos_setting("trainer_title") : "0", nullptr, 16);
    if (markAddress && Saved->LastTitleId == markTitle) {
        Saved->TrainerMark = *(volatile ULONG *)markAddress;
        Saved->TrainerLaunches++;
    }
}

static BOOLEAN SameText(const char *A, const char *B) {
    while (A && *A && *A == *B) {
        A++;
        B++;
    }
    return A && *A == *B;
}

// The file and folder functions (oxos_sdk.h §4), once: C:\OXOS\extension_test\ with a file and a folder in it, listed, renamed and deleted again. 1 when every
// step did what it should, else the number of the first one that did not.
#define TEST_FOLDER "\\Device\\Harddisk0\\Partition2\\OXOS\\extension_test"

// The folder's files are exactly the one named File, and its folders exactly the one named Folder.
static bool ListsOne(const char *File, const char *Folder) {
    char **names;
    uint32_t count;
    if (!NT_SUCCESS(oxos_file_list(TEST_FOLDER, names, count)))
        return false;
    bool ok = count == 1 && strcmp(names[0], File) == 0 && !names[1];
    oxos_list_free(names);
    if (!NT_SUCCESS(oxos_directory_list(TEST_FOLDER, names, count)))
        return false;
    ok &= count == 1 && strcmp(names[0], Folder) == 0;
    oxos_list_free(names);
    return ok;
}

static ULONG FileAndFolderRoundTrip(void) {
    ULONG size = 0;
    if (!NT_SUCCESS(oxos_directory_create(TEST_FOLDER)) || !oxos_directory_exists(TEST_FOLDER) || oxos_file_exists(TEST_FOLDER))
        return 2;
    if (oxos_directory_create(TEST_FOLDER) != (NTSTATUS)0xC0000035) // STATUS_OBJECT_NAME_COLLISION: it exists
        return 3;
    if (!NT_SUCCESS(oxos_file_write(TEST_FOLDER "\\a.txt", "hello", 5)) || !oxos_file_exists(TEST_FOLDER "\\a.txt") ||
        oxos_directory_exists(TEST_FOLDER "\\a.txt"))
        return 4;
    char data[64];
    if (!NT_SUCCESS(oxos_file_read(TEST_FOLDER "\\a.txt", data, sizeof(data), &size)) || size != 5 || memcmp(data, "hello", 5) != 0)
        return 5;
    if (!NT_SUCCESS(oxos_directory_create(TEST_FOLDER "\\sub")))
        return 6;
    if (!ListsOne("a.txt", "sub"))
        return 7;
    if (!NT_SUCCESS(oxos_file_rename(TEST_FOLDER "\\a.txt", "b.txt")) || oxos_file_exists(TEST_FOLDER "\\a.txt") ||
        !oxos_file_exists(TEST_FOLDER "\\b.txt"))
        return 8;
    if (!NT_SUCCESS(oxos_directory_rename(TEST_FOLDER "\\sub", "sub2")) || !oxos_directory_exists(TEST_FOLDER "\\sub2"))
        return 9;
    if (NT_SUCCESS(oxos_directory_delete(TEST_FOLDER))) // not empty
        return 10;
    if (!NT_SUCCESS(oxos_file_delete(TEST_FOLDER "\\b.txt")) || !NT_SUCCESS(oxos_directory_delete(TEST_FOLDER "\\sub2")) ||
        !NT_SUCCESS(oxos_directory_delete(TEST_FOLDER)) || oxos_directory_exists(TEST_FOLDER))
        return 11;
    return 1;
}

// oxos_ini_section on extension_test.ini, which boot_test.py writes with its settings, 300 sections of padding (past the first 16 KB and many reads), then
// the section looked for, whose keys have spaces.
static ULONG DataRoundTrip(void) {
    OXOS_INI_KEY *keys;
    uint32_t count;
    if (!NT_SUCCESS(oxos_ini_section("halo 2 cheats", keys, count)) || count != 2)
        return 2;
    BOOLEAN values = SameText(oxos_ini_value(keys, count, "Infinite Ammo"), "yes") && SameText(oxos_ini_value(keys, count, "never die"), "no");
    oxos_ini_free(keys);
    if (!values)
        return 3;
    if (oxos_ini_section("not there", keys, count) != (NTSTATUS)0xC0000034 || keys || count)
        return 4;
    if (oxos_setting("Infinite Ammo")) // data is not a setting
        return 5;
    return 1;
}

// Its own toast's events (oxos_on_toast): counted, and any other id counted apart.
static void CountToast(ULONG Id, OXOS_TOAST_EVENT Event, void *UserData) {
    if (Id != ToastId)
        Saved->ToastOthers++;
    else if (Event == OXOS_TOAST_SHOWN)
        Saved->ToastsShown++;
    else if (Event == OXOS_TOAST_HIDDEN)
        Saved->ToastsHidden++;
}

// A one-second toast for this launch, and one the kernel must refuse; TRUE when both went as they should.
static BOOLEAN QueueToasts() {
    OXOS_TOAST toast = {"extension_test", OXOS_TOAST_TOP_LEFT, 1, 0};
    OXOS_TOAST wrong = {"one\ntwo\nthree", OXOS_TOAST_TOP_LEFT, 1, 0};
    BOOLEAN queued = oxos_toast_enqueue(toast) == STATUS_SUCCESS && toast.ToastId != 0;
    ToastId = toast.ToastId;
    return queued && oxos_toast_enqueue(wrong) == (NTSTATUS)0xC000000D && wrong.ToastId == 0 && oxos_on_toast(CountToast, nullptr);
}

// C++ in an extension (spec/oxos_internal/34 §8.3): an abstract class, made with new and freed with delete (the SDK's, on the kernel's pool).
struct Shape {
    virtual ULONG Area() = 0;
    virtual ~Shape() {
    }
};

struct Square : Shape {
    ULONG Side; // its length
    explicit Square(ULONG Length) : Side(Length) {
    }
    ULONG Area() override {
        return Side * Side;
    }
};

// A frame over a page: it links because the SDK builds without stack probes (nothing calls __chkstk). Not called: its address keeps it in the link.
static ULONG BigFrame(ULONG Seed) {
    volatile UCHAR buffer[5000];
    buffer[0] = (UCHAR)Seed;
    buffer[sizeof(buffer) - 1] = (UCHAR)(Seed + 1);
    return buffer[0] + buffer[sizeof(buffer) - 1];
}

// 1 when C++ works in the extension, else the first step that did not.
static ULONG CheckCpp(void) {
    Shape *shape = new Square(7);
    if (!shape)
        return 2;
    ULONG area = shape->Area();
    delete shape;
    if (area != 49)
        return 3;
    ULONG (*volatile big)(ULONG) = BigFrame;
    return big ? 1 : 4;
}

// Memory for code (exports 418-419): two bytes over a page give two pages, code written across their border runs, and freed memory is given out again. 1 when
// it all works, else the first step that did not.
static ULONG CheckCodeMemory(void) {
    constexpr UCHAR CODE[] = {0xB8, 0x34, 0x12, 0x00, 0x00, 0xC3}; // mov eax, 0x1234; ret
    constexpr ULONG BYTES = 0x1002;
    auto code = (UCHAR *)oxos_code_allocate(BYTES);
    if (!code || ((ULONG)code & 0xFFF))
        return 2;
    UCHAR *entry = code + 0x1000 - 2; // two bytes in the first page, four in the second
    memcpy(entry, CODE, sizeof(CODE));
    if (((ULONG (*)(void))entry)() != 0x1234)
        return 3;
    oxos_code_free(code, BYTES);
    void *again = oxos_code_allocate(1);
    if (again != code)
        return 4;
    oxos_code_free(again, 1);
    return 1;
}

static BOOLEAN ExtensionStart(void) {
    // Its own state bits, and a try at the kernel's (they must stay): CheckExtensionList reads them back.
    oxos_extension_set_state(oxos_context, 0xFFFFFFFFUL, OWN_STATE | OXOS_EXTENSION_FAILED);
    Saved = (SAVED *)oxos_state();
    if (!Saved->Launches) { // the first launch: the page is all zero
        Saved->Magic = SAVED_MAGIC;
        Saved->SettingOk = 1;
        Saved->OwnSettingsOk = 1;
        Saved->ToastQueueOk = 1;
    }
    Saved->Launches++;
    if (!Saved->CppOk || Saved->CppOk == 1) // the first failure stays
        Saved->CppOk = CheckCpp();
    if (!Saved->CodeOk || Saved->CodeOk == 1)
        Saved->CodeOk = CheckCodeMemory();
    if (!Saved->TrapOk || Saved->TrapOk == 1)
        Saved->TrapOk = Trap.Take(TRAP_VALUE) != STATUS_SUCCESS ? 2 : Trap.ReadAway() != TRAP_VALUE ? 3 : 1;
    Saved->Generation = oxos_launch_number();
    if (oxos_launch_number() != Saved->Launches)
        Saved->GenerationMismatch++;
    if (!SameText(oxos_setting("Answer"), "42"))
        Saved->SettingOk = 0;
    if (!SameText(oxos_setting("own"), "file") || !SameText(oxos_setting("both"), "own ini wins"))
        Saved->OwnSettingsOk = 0;
    // Its own .xos, read whole: its first bytes. A buffer of 2 bytes is too small, and says how large the file is.
    UCHAR head[2];
    ULONG size;
    Saved->FileOk = oxos_file_read(OWN_FILE, head, sizeof(head), &size) == (NTSTATUS)0xC0000023 && size > 1024;
    if (Saved->Launches == 1) {
        Saved->FileOps = FileAndFolderRoundTrip();
        Saved->DataOk = DataRoundTrip();
    }
    oxos_on_title_loading(CountLoading, &Saved->Loading);
    oxos_on_title_loaded(CountLoaded, &Saved->Loaded);
    oxos_on_title_exiting(CountExiting, &Saved->Exiting);
    if (!QueueToasts())
        Saved->ToastQueueOk = 0;
    oxos_set_log_target(OXOS_LOG_SERIAL | OXOS_LOG_FILE); // asks for both: its section's logging_enabled = no must still keep every line out
    oxos_log("launch %lu, generation %lu", Saved->Launches, oxos_launch_number());
    return oxos_hook(NtOpenFile, CountNtOpenFile);
}

// Export 445 (data): OXOS's version text, as titles find it by ordinal (spec/oxos_internal/34 §9.1).
extern "C" __declspec(dllimport) const char oxos_version_text[];

// The list entry named Name, copied into *Info; FALSE when there is none.
static BOOLEAN FindListed(const char *Name, OXOS_EXTENSION_INFO *Info) {
    for (ULONG i = 0; i < oxos_extension_count(); i++) {
        Info->Size = sizeof(*Info);
        if (oxos_extension_info(i, Info) && strcmp(Info->Name, Name) == 0)
            return TRUE;
    }
    return FALSE;
}

// The extension list as boot_test.py's oxos_extensions.ini and folder make it: 1 when it is right, else the first step that is not.
static ULONG CheckExtensionList(void) {
    const ULONG ALL = OXOS_EXTENSION_INSTALLED | OXOS_EXTENSION_LISTED | OXOS_EXTENSION_ENABLED;
    OXOS_EXTENSION_INFO info;
    if (!FindListed("extension_test", &info) || info.State != (ALL | OXOS_EXTENSION_LOADED | OWN_STATE) || strcmp(info.Version, "1.0.0") != 0 ||
        strcmp(info.File, "extension_test.xos") != 0 || !info.Base || !info.ImageSize)
        return 2;
    if (!FindListed("failload", &info) || info.State != (ALL | OXOS_EXTENSION_FAILED) || info.Reason != OXOS_EXTENSION_FAILED_START_FALSE || info.Base)
        return 3;
    if (!FindListed("badversion", &info) || info.State != (ALL | OXOS_EXTENSION_FAILED) || info.Reason != OXOS_EXTENSION_FAILED_API_VERSION || info.Base)
        return 4;
    if (!FindListed("oldversion", &info) || info.State != (ALL | OXOS_EXTENSION_FAILED) || info.Reason != OXOS_EXTENSION_FAILED_API_VERSION || info.Base)
        return 9;
    if (!FindListed("legacyversion", &info) || info.State != (ALL | OXOS_EXTENSION_LOADED) || !info.Base)
        return 14;
    // A run-once extension stays LOADED; its image is there until the title is loaded, which may be before or after this round.
    if (!FindListed("run_once", &info) || info.State != (ALL | OXOS_EXTENSION_LOADED) || !info.Base != !info.ImageSize)
        return 15;
    if (!FindListed("run_once_loop", &info) || info.State != (ALL | OXOS_EXTENSION_FAILED) || info.Reason != OXOS_EXTENSION_FAILED_BAD_IMAGE || info.Base)
        return 16;
    if (!FindListed("switched off", &info) || info.State != (OXOS_EXTENSION_INSTALLED | OXOS_EXTENSION_LISTED) || strcmp(info.File, "disabled.xos") != 0)
        return 5;
    if (!FindListed("unlisted", &info) || info.State != OXOS_EXTENSION_INSTALLED || strcmp(info.File, "unlisted.xos") != 0)
        return 6;
    struct {
        OXOS_EXTENSION_INFO Head; // only Size and the first 4 bytes of Name asked for
        ULONG Guard;
    } small;
    memset(&small, 0xA5, sizeof(small));
    small.Head.Size = 8;
    if (!oxos_extension_info(0, &small.Head) || small.Head.Name[4] != (char)0xA5 || small.Guard != 0xA5A5A5A5)
        return 7;
    if (oxos_extension_info(oxos_extension_count(), &info) || oxos_extension_info(0, NULL))
        return 8;
    oxos_extension_set_status(oxos_context, "extension_test: all good"); // its own status line (export 442), and no one else's
    if (!FindListed("extension_test", &info) || strcmp(info.StatusText, "extension_test: all good") != 0)
        return 10;
    if (!FindListed("failload", &info) || info.StatusText[0])
        return 11;
    char longText[100];
    memset(longText, 'x', sizeof(longText) - 1);
    longText[sizeof(longText) - 1] = 0;
    oxos_extension_set_status(oxos_context, longText); // 63 characters kept
    if (!FindListed("extension_test", &info) || strlen(info.StatusText) != 63)
        return 12;
    if (strcmp(oxos_version_text, oxos_kernel_version()) != 0 || !oxos_version_text[0]) // export 445 is the text extensions get
        return 13;
    return 1;
}

// The disk check of C:, without a repair (export 417): it finds entries, and nothing wrong but the clusters the test's disk writer lost, which the test
// counts itself; a report too small is refused.
static ULONG CheckDiskCheck(void) {
    OXOS_DISK_CHECK_REPORT report = {sizeof(report)};
    if (oxos_disk_check("\\Device\\Harddisk0\\Partition2", 0, &report) != STATUS_SUCCESS)
        return 2;
    Saved->DiskCheckLost = report.LostClusters;
    // What it found wrong, a bit each above 0x100: no entries, second names, unmarked clusters, damage, a repair nobody asked for.
    ULONG wrong = (report.Entries ? 0 : 1) | (report.SecondNames ? 4 : 0) | (report.UnmarkedClusters ? 8 : 0) | (report.Damage ? 16 : 0) |
                  (report.Repaired ? 32 : 0);
    if (wrong)
        return 0x100 | wrong;
    report.Size = sizeof(report) - 4;
    if (oxos_disk_check("\\Device\\Harddisk0\\Partition2", 0, &report) != (NTSTATUS)0xC000000D) // STATUS_INVALID_PARAMETER
        return 4;
    return 1;
}

static void ExtensionRunLoop(void) {
    if (Terminated) {
        Saved->LoopAfterTerminate++;
        return;
    }
    if (!Saved->RunLoopCalls)
        Saved->DiskCheckOk = CheckDiskCheck();
    if (!Saved->RunLoopCalls || Saved->ListOk == 1) // every launch's first round; the first failure stays
        Saved->ListOk = CheckExtensionList();
    Saved->RunLoopCalls++;
    if (OwnFileOpened)
        return;
    // One NtOpenFile of its own once the chains are linked: it must pass chain.xos's hook (loaded after this one). Called as the kernel function itself, since
    // that is what hooks see (oxos_file_open and oxos_file_read open inside the kernel).
    OwnFileOpened = TRUE;
    OBJECT_STRING name = {(USHORT)strlen(OWN_FILE), (USHORT)(strlen(OWN_FILE) + 1), (PCHAR)OWN_FILE};
    OBJECT_ATTRIBUTES attributes = {nullptr, &name, OBJ_CASE_INSENSITIVE};
    IO_STATUS_BLOCK iosb;
    HANDLE file;
    if (NT_SUCCESS(NtOpenFile(&file, GENERIC_READ | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT)))
        NtClose(file);
}

static void ExtensionTerminate(void) {
    Terminated = TRUE;
    Saved->Terminates++;
}
