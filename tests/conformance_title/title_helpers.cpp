// tests/conformance_title: what the checks share (conformance.h): a SHA-1 and a fingerprint of the title's own, so that no kernel routine is checked
// against itself, times and samples, threads, and the files of the scratch folder.
#include "conformance.h"

#include <cstdio>
#include <cstring>

namespace conformance {

// --- SHA-1 (FIPS 180-1) and the fingerprint

namespace {

ULONG RotateLeft(ULONG value, ULONG bits) {
    return (value << bits) | (value >> (32 - bits));
}

} // namespace

Sha1::Sha1() : state{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0}, count(0), block{} {}

void Sha1::HashBlock(const UCHAR *data) {
    ULONG w[80];
    for (ULONG i = 0; i < 16; i++)
        w[i] = static_cast<ULONG>(data[i * 4]) << 24 | static_cast<ULONG>(data[i * 4 + 1]) << 16 | static_cast<ULONG>(data[i * 4 + 2]) << 8 | data[i * 4 + 3];
    for (ULONG i = 16; i < 80; i++)
        w[i] = RotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    ULONG a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (ULONG i = 0; i < 80; i++) {
        ULONG f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }
        ULONG next = RotateLeft(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = RotateLeft(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void Sha1::Add(const void *data, ULONG length) {
    auto bytes = static_cast<const UCHAR *>(data);
    for (ULONG i = 0; i < length; i++) {
        block[count++ % 64] = bytes[i];
        if (count % 64 == 0)
            HashBlock(block);
    }
}

void Sha1::Finish(ULONG digest[5]) {
    ULONG bits = count * 8, bitsHigh = count >> 29;
    UCHAR padding = 0x80;
    Add(&padding, 1);
    padding = 0;
    while (count % 64 != 56)
        Add(&padding, 1);
    UCHAR length[8] = {static_cast<UCHAR>(bitsHigh >> 24), static_cast<UCHAR>(bitsHigh >> 16), static_cast<UCHAR>(bitsHigh >> 8),
                       static_cast<UCHAR>(bitsHigh),       static_cast<UCHAR>(bits >> 24),     static_cast<UCHAR>(bits >> 16),
                       static_cast<UCHAR>(bits >> 8),      static_cast<UCHAR>(bits)};
    Add(length, 8);
    for (ULONG i = 0; i < 5; i++)
        digest[i] = state[i];
}

ULONG HashBytes(const void *bytes, ULONG length) {
    auto data = static_cast<const UCHAR *>(bytes);
    ULONG hash = 0x811C9DC5;
    for (ULONG i = 0; i < length; i++)
        hash = (hash ^ data[i]) * 0x01000193;
    return hash;
}

// --- Strings, times and samples

STRING MakeString(const char *text) {
    return MakeString(text, std::strlen(text));
}

STRING MakeString(const char *bytes, ULONG length) {
    STRING string;
    string.Length = static_cast<USHORT>(length);
    string.MaximumLength = static_cast<USHORT>(length);
    string.Buffer = const_cast<PCHAR>(bytes);
    return string;
}

LARGE_INTEGER MakeInterval(LONG milliseconds) {
    LARGE_INTEGER interval;
    interval.QuadPart = -10000LL * milliseconds;
    return interval;
}

void SleepMilliseconds(LONG milliseconds) {
    LARGE_INTEGER interval = MakeInterval(milliseconds);
    KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

ULONG CountAvailablePages() {
    MM_STATISTICS statistics = {};
    statistics.Length = sizeof(statistics);
    MmQueryStatistics(&statistics);
    return statistics.AvailablePages;
}

ULONG ConvertCounterToHalfMilliseconds(LONGLONG counterTicks) {
    LONGLONG frequency = KeQueryPerformanceFrequency().QuadPart;
    if (frequency <= 0)
        return 0xFFFFFFFF;
    return static_cast<ULONG>((counterTicks * 2000 + frequency / 2) / frequency);
}

ULONG FindMedian(ULONG *samples, ULONG count) {
    for (ULONG i = 1; i < count; i++) {
        ULONG value = samples[i];
        ULONG at = i;
        for (; at > 0 && samples[at - 1] > value; at--)
            samples[at] = samples[at - 1];
        samples[at] = value;
    }
    return samples[count / 2];
}

ULONG FindMostCommon(const ULONG *samples, ULONG count) {
    ULONG best = 0, bestTimes = 0;
    for (ULONG i = 0; i < count; i++) {
        ULONG times = 0;
        for (ULONG j = 0; j < count; j++) {
            if (samples[j] == samples[i])
                times++;
        }
        if (times > bestTimes || (times == bestTimes && samples[i] < best)) {
            best = samples[i];
            bestTimes = times;
        }
    }
    return best;
}

// --- Threads and events

namespace {

// The stack of a check's thread: its routines call the kernel and little else.
constexpr ULONG THREAD_STACK_BYTES = 0x10000;

// Where a new thread starts: runs the check's routine, then ends the thread.
void NTAPI RunThread(PVOID startRoutine, PVOID startContext) {
    reinterpret_cast<void (*)(void *)>(startRoutine)(startContext);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

} // namespace

HANDLE StartThread(void (*routine)(void *context), void *context, bool suspended) {
    HANDLE thread = nullptr;
    PVOID start = reinterpret_cast<PVOID>(routine);
    NTSTATUS status = PsCreateSystemThreadEx(&thread, 0, THREAD_STACK_BYTES, 0, nullptr, start, context, suspended, FALSE, RunThread);
    return NT_SUCCESS(status) ? thread : nullptr;
}

NTSTATUS JoinThread(HANDLE thread) {
    LARGE_INTEGER timeout = MakeInterval(5000);
    NTSTATUS status = NtWaitForSingleObject(thread, FALSE, &timeout);
    NtClose(thread);
    return status;
}

HANDLE CreateEvent(LONG type) {
    HANDLE event = nullptr;
    return NT_SUCCESS(NtCreateEvent(&event, nullptr, type, FALSE)) ? event : nullptr;
}

void DrainUserApcs() {
    HANDLE event = CreateEvent(NOTIFICATION_EVENT);
    for (ULONG i = 0; i < 8 && event; i++) {
        LARGE_INTEGER timeout = MakeInterval(1);
        if (NtWaitForSingleObjectEx(event, USER_MODE, TRUE, &timeout) != STATUS_USER_APC)
            break;
    }
    CloseHandle(event);
}

// --- Files

namespace {

// The texts MakeScratchPath hands out, one after the other.
constexpr ULONG SCRATCH_PATHS = 32, SCRATCH_PATH_BYTES = 512;
char ScratchPaths[SCRATCH_PATHS][SCRATCH_PATH_BYTES];
ULONG NextScratchPath;

} // namespace

const char *MakeScratchPath(const char *name) {
    char *path = ScratchPaths[NextScratchPath++ % SCRATCH_PATHS];
    if (*name)
        std::snprintf(path, SCRATCH_PATH_BYTES, "%s\\%s", SCRATCH_FOLDER, name);
    else
        std::snprintf(path, SCRATCH_PATH_BYTES, "%s", SCRATCH_FOLDER);
    return path;
}

OPEN_RESULT OpenPath(const STRING &path, ACCESS_MASK access, ULONG attributes, ULONG share, ULONG disposition, ULONG options, HANDLE root,
                     ULONG objectAttributes) {
    STRING name = path;
    OBJECT_ATTRIBUTES object;
    InitializeObjectAttributes(&object, &name, objectAttributes, root, nullptr);
    IO_STATUS_BLOCK iosb = {};
    OPEN_RESULT result = {};
    result.Status = NtCreateFile(&result.Handle, access, &object, &iosb, nullptr, attributes, share, disposition, options | FILE_SYNCHRONOUS_IO_NONALERT);
    result.Information = iosb.Information;
    if (!NT_SUCCESS(result.Status))
        result.Handle = nullptr;
    return result;
}

OPEN_RESULT OpenPath(const char *path, ACCESS_MASK access, ULONG attributes, ULONG share, ULONG disposition, ULONG options) {
    return OpenPath(MakeString(path), access, attributes, share, disposition, options);
}

NTSTATUS TryOpenPath(const char *path, ACCESS_MASK access, ULONG disposition, ULONG options) {
    OPEN_RESULT result = OpenPath(path, access, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, disposition, options);
    CloseHandle(result.Handle);
    return result.Status;
}

void CloseHandle(HANDLE &handle) {
    if (handle)
        NtClose(handle);
    handle = nullptr;
}

NTSTATUS MakeFolder(const char *path) {
    OPEN_RESULT folder = OpenPath(path, READ_ACCESS, FILE_ATTRIBUTE_DIRECTORY, SHARE_ALL, FILE_OPEN_IF, FILE_DIRECTORY_FILE);
    CloseHandle(folder.Handle);
    return folder.Status;
}

NTSTATUS MakeFile(const char *path, const void *data, ULONG length, ULONG attributes) {
    OPEN_RESULT file = OpenPath(path, WRITE_ACCESS, attributes, SHARE_ALL, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE);
    if (!file.Handle)
        return file.Status;
    NTSTATUS status = file.Status;
    if (length) {
        IO_STATUS_BLOCK iosb = {};
        status = NtWriteFile(file.Handle, nullptr, nullptr, nullptr, &iosb, const_cast<void *>(data), length, nullptr);
    }
    CloseHandle(file.Handle);
    return status;
}

NTSTATUS RemovePath(const STRING &path) {
    OPEN_RESULT file = OpenPath(path, DELETE | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE, 0, SHARE_ALL, FILE_OPEN, 0);
    if (!file.Handle)
        return file.Status;
    IO_STATUS_BLOCK iosb = {};
    FILE_BASIC_INFORMATION basic = {};
    basic.FileAttributes = FILE_ATTRIBUTE_NORMAL; // a read-only file cannot be deleted
    NtSetInformationFile(file.Handle, &iosb, &basic, sizeof(basic), FileBasicInformation);
    BOOLEAN remove = TRUE;
    NTSTATUS status = NtSetInformationFile(file.Handle, &iosb, &remove, sizeof(remove), FileDispositionInformation);
    CloseHandle(file.Handle);
    return status;
}

NTSTATUS RemovePath(const char *path) {
    return RemovePath(MakeString(path));
}

void RemoveTree(const char *path) {
    // The names are gathered first: the folder changes while they are deleted. The checks nest folders at most MAX_DEPTH deep.
    constexpr ULONG NAME_BYTES = 64, MAX_NAMES = 96, MAX_DEPTH = 10;
    struct ENTRY {
        char Name[NAME_BYTES]; // the name's bytes, which may hold any value
        UCHAR Length;          // how many of them
        bool Folder;
    };
    static ENTRY entries[MAX_DEPTH][MAX_NAMES]; // the names of the folders being emptied, the outermost first
    static ULONG depth;                         // how many folders deep this call is
    if (depth >= MAX_DEPTH)
        return;
    ENTRY *list = entries[depth];
    ULONG count = 0;
    OPEN_RESULT folder = OpenPath(path, FILE_LIST_DIRECTORY | SYNCHRONIZE, 0, SHARE_ALL, FILE_OPEN, FILE_DIRECTORY_FILE);
    if (!folder.Handle)
        return;
    for (ULONG calls = 0; calls < 4 * MAX_NAMES && count < MAX_NAMES; calls++) {
        alignas(8) UCHAR buffer[1024];
        IO_STATUS_BLOCK iosb = {};
        NTSTATUS status =
            NtQueryDirectoryFile(folder.Handle, nullptr, nullptr, nullptr, &iosb, buffer, sizeof(buffer), FileDirectoryInformation, nullptr, FALSE);
        if (!NT_SUCCESS(status))
            break;
        for (auto entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(buffer); count < MAX_NAMES;) {
            if (entry->FileNameLength > 0 && entry->FileNameLength < NAME_BYTES) {
                std::memcpy(list[count].Name, entry->FileName, entry->FileNameLength);
                list[count].Length = static_cast<UCHAR>(entry->FileNameLength);
                list[count].Folder = (entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                count++;
            }
            if (entry->NextEntryOffset == 0)
                break;
            entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(reinterpret_cast<const UCHAR *>(entry) + entry->NextEntryOffset);
        }
    }
    CloseHandle(folder.Handle);
    for (ULONG i = 0; i < count; i++) {
        char child[SCRATCH_PATH_BYTES];
        ULONG length = static_cast<ULONG>(std::snprintf(child, sizeof(child), "%s\\", path));
        if (length + list[i].Length >= sizeof(child))
            continue;
        std::memcpy(child + length, list[i].Name, list[i].Length);
        child[length + list[i].Length] = 0;
        if (list[i].Folder) {
            depth++;
            RemoveTree(child);
            depth--;
        } else {
            RemovePath(MakeString(child, length + list[i].Length));
        }
    }
    RemovePath(path);
}

NTSTATUS QueryPath(const char *path, FILE_NETWORK_OPEN_INFORMATION &information) {
    STRING name = MakeString(path);
    OBJECT_ATTRIBUTES object;
    InitializeObjectAttributes(&object, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    std::memset(&information, 0, sizeof(information));
    NTSTATUS status = NtQueryFullAttributesFile(&object, &information);
    if (!NT_SUCCESS(status))
        std::memset(&information, 0, sizeof(information));
    return status;
}

} // namespace conformance
