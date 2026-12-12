// tests/conformance_title: what the conformance title's check files share (conformance_title.cpp has the title's description).
//
// A check is a function that makes a few kernel calls and records what came back as 32-bit result words (statuses, counts, returned values, differences of
// MmQueryStatistics, bytes of small buffers, the SHA-1 of a sweep). It records only what is the same on every run under one kernel: no raw times (a rounded
// count instead), no addresses that depend on what was allocated before (their low bits, or the distance between two of them).
//
// A new check:
//   1. write `void CheckWhatItChecks()` in the file of its block (checks_memory.cpp, ...): the calls, a Record(...) per result word, and its own clean-up;
//   2. add its line to that file's table: {"block.what.case", "name_of_word_1,name_of_word_2,...", CheckWhatItChecks}; LATE after it when the check may
//      upset the kernel it runs on (those run after all the others), LAST when a kernel is known not to recover from it;
//   3. `make -C kernel conformance_reference STOCK_BIOS=... STOCK_MCPX_ROM=...` records the stock kernel's words, `make -C kernel test_conformance` compares;
//   4. a check whose words differ on OXOS gets its line in expected_differences.txt (what each kernel does); a check one kernel does not get through
//      (the runner names it) goes into skip_stock.txt or skip_oxos.txt.
// An id never changes once it is in the reference; a check whose calls change gets a new id.
#pragma once

#include <oxos_kernel.h>

// --- The kernel's structures the SDK header only names

struct _TIME_FIELDS {
    CSHORT Year, Month, Day, Hour, Minute, Second, Millisecond, Weekday;
};
struct _MEMORY_BASIC_INFORMATION {
    PVOID BaseAddress;
    PVOID AllocationBase;
    ULONG AllocationProtect;
    ULONG RegionSize;
    ULONG State;
    ULONG Protect;
    ULONG Type;
};
struct _EVENT_BASIC_INFORMATION {
    LONG EventType;
    LONG EventState;
};
struct _MUTANT_BASIC_INFORMATION {
    LONG CurrentCount;
    BOOLEAN OwnedByCaller;
    BOOLEAN AbandonedState;
};
struct _SEMAPHORE_BASIC_INFORMATION {
    LONG CurrentCount;
    LONG MaximumCount;
};
struct _TIMER_BASIC_INFORMATION {
    LARGE_INTEGER RemainingTime;
    BOOLEAN TimerState;
};
struct _IO_COMPLETION_BASIC_INFORMATION {
    LONG Depth;
};
// NtSetInformationFile with FileBasicInformation: a time of 0 and attributes of 0 leave what the file has.
struct FILE_BASIC_INFORMATION {
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    ULONG FileAttributes;
};
// NtSetInformationFile with FileRenameInformation: a plain name, or a path from RootDirectory or from the root.
struct FILE_RENAME_INFORMATION {
    BOOLEAN ReplaceIfExists;
    HANDLE RootDirectory;
    OBJECT_STRING FileName;
};

namespace conformance {

// --- Constants the SDK header does not have

constexpr NTSTATUS STATUS_USER_APC = 0xC0;
constexpr ULONG MEM_TOP_DOWN = 0x100000;
constexpr ULONG PAGE_GUARD = 0x100;
constexpr ULONG PAGE_SIZE = 0x1000;
constexpr ULONG OBJ_OPENIF = 0x80;
constexpr ULONG FILE_ATTRIBUTE_READONLY = 0x01, FILE_ATTRIBUTE_HIDDEN = 0x02, FILE_ATTRIBUTE_SYSTEM = 0x04;
constexpr ULONG FILE_WRITE_ATTRIBUTES = 0x100;
constexpr ULONG FILE_NO_INTERMEDIATE_BUFFERING = 0x08;
constexpr KPROCESSOR_MODE USER_MODE = 1;
constexpr LONG NOTIFICATION_EVENT = 0, SYNCHRONIZATION_EVENT = 1; // EVENT_TYPE; the timer types have the same values
// The handle that names the calling thread, and the directory handle titles create their named objects in.
inline const HANDLE CURRENT_THREAD = reinterpret_cast<HANDLE>(-2);
inline const HANDLE NAMED_OBJECTS_DIRECTORY = reinterpret_cast<HANDLE>(-4);

// --- Checks

// One check. Its id is `block.what.case`, in lower case; Words names its result words in the order they are recorded, separated by commas (a name ending in
// `text` holds four characters of a text).
struct CHECK {
    const char *Id;
    const char *Words;
    void (*Run)();
    ULONG Order = 0; // 0, LATE or LAST: the checks run in this order, and within it in the tables' order
};
// A check that may upset the kernel it runs on runs after those that do not (LATE); one after which a kernel is known not to work as before, after
// every other (LAST).
constexpr ULONG LATE = 1, LAST = 2;

// A block: the checks of one check file.
struct CHECK_BLOCK {
    const CHECK *Checks;
    ULONG Count;
};
extern const CHECK_BLOCK MemoryChecks, ObjectChecks, ThreadChecks, FileChecks, RuntimeChecks, SystemChecks;

// Keeps what the GPU's registers hold, for a check of checks_system.cpp: main calls it before anything else.
void CaptureEntryState();

// The next result word of the running check (words past the block's room are dropped and counted, so the runner reports them).
void Record(ULONG value);
// Five result words: a SHA-1 digest, most significant word first.
void RecordDigest(const ULONG digest[5]);
// Up to `words` result words holding the first bytes of a buffer (the first byte in a word's low 8 bits), zero padded.
void RecordBytes(const void *bytes, ULONG length, ULONG words);

// --- Helpers (title_helpers.cpp): the title's own code, so a kernel routine is never checked against itself

// SHA-1 of data that arrives in pieces.
class Sha1 {
public:
    Sha1();
    void Add(const void *data, ULONG length);
    // The digest of everything added, most significant word first. Nothing may be added afterwards.
    void Finish(ULONG digest[5]);

private:
    ULONG state[5];   // the five chaining words
    ULONG count;      // bytes added so far (sweeps stay far below 4 GB)
    UCHAR block[64];  // the bytes of the block being filled
    void HashBlock(const UCHAR *data);
};

// FNV-1a of bytes: a 32-bit fingerprint of a small buffer.
ULONG HashBytes(const void *bytes, ULONG length);

// A counted string over text (not copied), or over length bytes that may hold any value.
STRING MakeString(const char *text);
STRING MakeString(const char *bytes, ULONG length);

// A wait of this many milliseconds from now, as the kernel's relative time.
LARGE_INTEGER MakeInterval(LONG milliseconds);
// Sleeps without being alertable.
void SleepMilliseconds(LONG milliseconds);
// MmQueryStatistics' count of available physical pages.
ULONG CountAvailablePages();
// A difference of two KeQueryPerformanceCounter values in half milliseconds, rounded to the nearest.
ULONG ConvertCounterToHalfMilliseconds(LONGLONG counterTicks);
// The middle value of count samples (which it sorts), and the value that occurs most often among them (the lowest such).
ULONG FindMedian(ULONG *samples, ULONG count);
ULONG FindMostCommon(const ULONG *samples, ULONG count);

// Starts a thread that runs routine(context) and then ends; nullptr when the kernel refuses.
HANDLE StartThread(void (*routine)(void *context), void *context, bool suspended = false);
// Waits up to five seconds for the thread to end and closes its handle; the wait's status.
NTSTATUS JoinThread(HANDLE thread);
// A new event, not signalled; nullptr when the kernel refuses.
HANDLE CreateEvent(LONG type);
// Lets the calling thread take every user-mode APC queued to it.
void DrainUserApcs();

// --- Files (title_helpers.cpp). The checks write only under SCRATCH_FOLDER, on the hard disk's data partition, which the title empties before and after.

constexpr char DATA_PARTITION[] = "\\Device\\Harddisk0\\Partition1";
constexpr char SCRATCH_FOLDER[] = "\\Device\\Harddisk0\\Partition1\\oxos_conformance";
// The list of every status RtlNtStatusToDosError does not answer with its default, one "status=error" line each, for the runner to fetch from the disk.
constexpr char STATUS_LIST_FILE[] = "\\Device\\Harddisk0\\Partition1\\oxos_conformance_status_to_error.txt";

constexpr ACCESS_MASK READ_ACCESS = GENERIC_READ | SYNCHRONIZE;
constexpr ACCESS_MASK WRITE_ACCESS = GENERIC_WRITE | SYNCHRONIZE;
constexpr ACCESS_MASK ALL_ACCESS = GENERIC_READ | GENERIC_WRITE | DELETE | SYNCHRONIZE;
constexpr ULONG SHARE_ALL = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

// What an open or create answered: Handle is nullptr unless Status is a success.
struct OPEN_RESULT {
    NTSTATUS Status;
    ULONG Information;
    HANDLE Handle;
};

// The path of name under the scratch folder ("" is the folder itself). The text stays valid for the next 31 calls.
const char *MakeScratchPath(const char *name);
// NtCreateFile for synchronous use (FILE_SYNCHRONOUS_IO_NONALERT is added to options); root is the directory handle a relative path starts from.
OPEN_RESULT OpenPath(const STRING &path, ACCESS_MASK access, ULONG attributes, ULONG share, ULONG disposition, ULONG options, HANDLE root = nullptr,
                     ULONG objectAttributes = OBJ_CASE_INSENSITIVE);
OPEN_RESULT OpenPath(const char *path, ACCESS_MASK access, ULONG attributes, ULONG share, ULONG disposition, ULONG options);
// The same, closing the handle at once: the status alone.
NTSTATUS TryOpenPath(const char *path, ACCESS_MASK access, ULONG disposition, ULONG options);
// Closes a handle that is not nullptr and forgets it.
void CloseHandle(HANDLE &handle);
// Makes a folder, or a file holding length bytes of data; the create's status.
NTSTATUS MakeFolder(const char *path);
NTSTATUS MakeFile(const char *path, const void *data = nullptr, ULONG length = 0, ULONG attributes = FILE_ATTRIBUTE_NORMAL);
// Deletes a file or an empty folder, read-only or not; the status of the step that failed, or success.
NTSTATUS RemovePath(const STRING &path);
NTSTATUS RemovePath(const char *path);
// Deletes a folder and everything in it.
void RemoveTree(const char *path);
// A file's or folder's attributes, sizes and times by its path, zeroed when the kernel refuses; the query's status.
NTSTATUS QueryPath(const char *path, FILE_NETWORK_OPEN_INFORMATION &information);

} // namespace conformance
