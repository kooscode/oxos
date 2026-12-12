// tests/conformance_title: the file calls' checks (Nt*File): creating, sharing, reading and writing, listing folders, renaming, sizes, attributes, times
// and names on the hard disk's data partition (in the scratch folder), the volume's answers, deleting, the scatter and gather calls' refusals, device paths,
// and the answers for files of the disc the title started from.
#include "conformance.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <strings.h>

namespace conformance {
namespace {

constexpr ULONG FILE_DELETE_ON_CLOSE = 0x1000;

// Opens what is there, with the sharing given; the handle is nullptr when the kernel refuses.
OPEN_RESULT OpenExisting(const char *path, ACCESS_MASK access, ULONG share = SHARE_ALL, ULONG options = 0) {
    return OpenPath(path, access, FILE_ATTRIBUTE_NORMAL, share, FILE_OPEN, options);
}

// The status of opening what is there, the handle closed at once.
NTSTATUS TryOpenExisting(const char *path, ACCESS_MASK access, ULONG share = SHARE_ALL) {
    OPEN_RESULT result = OpenExisting(path, access, share);
    CloseHandle(result.Handle);
    return result.Status;
}

// A file's sizes and times by its handle, zeroed when the kernel refuses.
FILE_NETWORK_OPEN_INFORMATION QueryHandle(HANDLE file) {
    FILE_NETWORK_OPEN_INFORMATION information = {};
    IO_STATUS_BLOCK iosb = {};
    if (!NT_SUCCESS(NtQueryInformationFile(file, &iosb, &information, sizeof(information), FileNetworkOpenInformation)))
        information = {};
    return information;
}

// Two result words: a file's length and the room allocated for it.
void RecordSizes(HANDLE file) {
    FILE_NETWORK_OPEN_INFORMATION information = QueryHandle(file);
    Record(information.EndOfFile.LowPart);
    Record(information.AllocationSize.LowPart);
}

// A path's attributes, or the query's status when it fails.
ULONG QueryAttributes(const char *path) {
    FILE_NETWORK_OPEN_INFORMATION information;
    NTSTATUS status = QueryPath(path, information);
    return NT_SUCCESS(status) ? information.FileAttributes : static_cast<ULONG>(status);
}

// NtSetInformationFile with FileBasicInformation on a path; the status of the open when that fails, else of the call.
NTSTATUS SetBasicInformation(const char *path, const FILE_BASIC_INFORMATION &basic) {
    OPEN_RESULT file = OpenExisting(path, FILE_WRITE_ATTRIBUTES | SYNCHRONIZE);
    if (!file.Handle)
        return file.Status;
    IO_STATUS_BLOCK iosb = {};
    FILE_BASIC_INFORMATION copy = basic;
    NTSTATUS status = NtSetInformationFile(file.Handle, &iosb, &copy, sizeof(copy), FileBasicInformation);
    CloseHandle(file.Handle);
    return status;
}

// NtDeleteFile on a path.
NTSTATUS DeleteByPath(const char *path) {
    STRING name = MakeString(path);
    OBJECT_ATTRIBUTES object;
    InitializeObjectAttributes(&object, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    return NtDeleteFile(&object);
}

// --- Creating and opening

void CheckCreateDispositions() {
    MakeFolder(MakeScratchPath("create"));
    const char *path = MakeScratchPath("create\\file.bin");
    auto record = [path](ULONG disposition) {
        OPEN_RESULT file = OpenPath(path, ALL_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, disposition, FILE_NON_DIRECTORY_FILE);
        Record(file.Status);
        Record(file.Information);
        CloseHandle(file.Handle);
    };
    // Nothing there; then the file, made by the first of these.
    for (ULONG disposition : {FILE_OPEN, FILE_OVERWRITE})
        record(disposition);
    for (ULONG disposition : {FILE_CREATE, FILE_CREATE, FILE_OPEN, FILE_OPEN_IF, FILE_OVERWRITE, FILE_OVERWRITE_IF, FILE_SUPERSEDE})
        record(disposition);
    // The three that make a file when there is none.
    for (ULONG disposition : {FILE_OPEN_IF, FILE_OVERWRITE_IF, FILE_SUPERSEDE}) {
        RemovePath(path);
        record(disposition);
    }
    OPEN_RESULT file = OpenPath(path, ALL_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, 6, FILE_NON_DIRECTORY_FILE);
    Record(file.Status);
    CloseHandle(file.Handle);
}

void CheckCreateOptions() {
    MakeFolder(MakeScratchPath("options"));
    const char *file = MakeScratchPath("options\\file.bin");
    const char *folder = MakeScratchPath("options\\folder");
    MakeFile(file);
    MakeFolder(folder);
    Record(TryOpenPath(file, READ_ACCESS, FILE_OPEN, FILE_DIRECTORY_FILE));
    Record(TryOpenPath(folder, READ_ACCESS, FILE_OPEN, FILE_NON_DIRECTORY_FILE));
    Record(TryOpenPath(folder, READ_ACCESS, FILE_OPEN, 0));
    Record(TryOpenPath(folder, WRITE_ACCESS, FILE_OPEN, FILE_DIRECTORY_FILE));
    OPEN_RESULT made = OpenPath(MakeScratchPath("options\\made"), READ_ACCESS, FILE_ATTRIBUTE_DIRECTORY, SHARE_ALL, FILE_CREATE, FILE_DIRECTORY_FILE);
    Record(made.Status);
    Record(made.Information);
    CloseHandle(made.Handle);
    Record(TryOpenPath(MakeScratchPath("options\\made"), READ_ACCESS, FILE_CREATE, FILE_DIRECTORY_FILE));
    Record(TryOpenPath(MakeScratchPath("options\\missing\\file.bin"), READ_ACCESS, FILE_OPEN, 0));
    Record(TryOpenPath(MakeScratchPath("options\\file.bin\\below"), READ_ACCESS, FILE_OPEN, 0));
    Record(TryOpenPath(MakeScratchPath("options\\file.bin\\"), READ_ACCESS, FILE_OPEN, 0));
    Record(TryOpenPath(MakeScratchPath("options\\folder\\"), READ_ACCESS, FILE_OPEN, 0));
    Record(TryOpenPath(MakeScratchPath("options\\both.bin"), ALL_ACCESS, FILE_CREATE, FILE_DIRECTORY_FILE | FILE_NON_DIRECTORY_FILE));

    // Paths from a folder's handle.
    OPEN_RESULT root = OpenExisting(MakeScratchPath("options"), FILE_LIST_DIRECTORY | SYNCHRONIZE, SHARE_ALL, FILE_DIRECTORY_FILE);
    for (const char *name : {"file.bin", "", "\\file.bin", "folder\\..\\file.bin", "."}) {
        OPEN_RESULT relative = OpenPath(MakeString(name), READ_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, FILE_OPEN, 0, root.Handle);
        Record(relative.Status);
        CloseHandle(relative.Handle);
    }
    CloseHandle(root.Handle);

    // Deleted when closed.
    const char *temporary = MakeScratchPath("options\\temporary.bin");
    Record(TryOpenPath(temporary, ALL_ACCESS, FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_DELETE_ON_CLOSE));
    Record(TryOpenExisting(temporary, READ_ACCESS));
    Record(TryOpenPath(temporary, WRITE_ACCESS, FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_DELETE_ON_CLOSE));
    Record(TryOpenExisting(temporary, READ_ACCESS));
}

void CheckCreateSharing() {
    MakeFolder(MakeScratchPath("sharing"));
    const char *path = MakeScratchPath("sharing\\file.bin");
    MakeFile(path, "12345678", 8);

    // Held for writing, shared with nobody.
    OPEN_RESULT holder = OpenExisting(path, WRITE_ACCESS, 0);
    Record(holder.Status);
    Record(TryOpenExisting(path, READ_ACCESS));
    Record(TryOpenExisting(path, FILE_READ_ATTRIBUTES | SYNCHRONIZE));
    CloseHandle(holder.Handle);

    // Held for reading, shared for reading.
    holder = OpenExisting(path, READ_ACCESS, FILE_SHARE_READ);
    Record(TryOpenExisting(path, READ_ACCESS, FILE_SHARE_READ));
    Record(TryOpenExisting(path, WRITE_ACCESS));
    Record(TryOpenExisting(path, READ_ACCESS, 0));
    Record(TryOpenExisting(path, DELETE | SYNCHRONIZE));
    CloseHandle(holder.Handle);

    // Held open with everything shared: an overwrite and a supersede through a second handle.
    holder = OpenExisting(path, GENERIC_READ | WRITE_ACCESS);
    for (ULONG disposition : {FILE_OVERWRITE, FILE_SUPERSEDE}) {
        OPEN_RESULT second = OpenPath(path, WRITE_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, disposition, FILE_NON_DIRECTORY_FILE);
        Record(second.Status);
        Record(second.Information);
        CloseHandle(second.Handle);
        Record(QueryHandle(holder.Handle).EndOfFile.LowPart);
    }
    CloseHandle(holder.Handle);
}

// FILE_OVERWRITE_IF of a file held open with everything shared (io.create.sharing has FILE_OVERWRITE and FILE_SUPERSEDE), and again once the file is
// closed: the status, the Information and the file's length each time.
void CheckOverwriteIfWhileOpen() {
    MakeFolder(MakeScratchPath("overwrite_if"));
    const char *path = MakeScratchPath("overwrite_if\\file.bin");
    MakeFile(path, "12345678", 8);
    OPEN_RESULT holder = OpenExisting(path, GENERIC_READ | WRITE_ACCESS);
    Record(holder.Status);
    OPEN_RESULT second = OpenPath(path, WRITE_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE);
    Record(second.Status);
    Record(second.Information);
    CloseHandle(second.Handle);
    Record(QueryHandle(holder.Handle).EndOfFile.LowPart);
    CloseHandle(holder.Handle);
    second = OpenPath(path, GENERIC_READ | WRITE_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE);
    Record(second.Status);
    Record(second.Information);
    Record(second.Handle ? QueryHandle(second.Handle).EndOfFile.LowPart : 0xFFFFFFFF);
    CloseHandle(second.Handle);
}

// --- Reading and writing

void CheckReadWrite() {
    MakeFolder(MakeScratchPath("data"));
    const char *path = MakeScratchPath("data\\file.bin");
    OPEN_RESULT file = OpenPath(path, GENERIC_READ | WRITE_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, FILE_CREATE, FILE_NON_DIRECTORY_FILE);
    Record(file.Status);
    if (!file.Handle)
        return;
    char buffer[32] = {};
    IO_STATUS_BLOCK iosb = {};
    char text[] = "hello";
    Record(NtWriteFile(file.Handle, nullptr, nullptr, nullptr, &iosb, text, 5, nullptr));
    Record(iosb.Information);
    LARGE_INTEGER position = {};
    NtQueryInformationFile(file.Handle, &iosb, &position, sizeof(position), FilePositionInformation);
    Record(position.LowPart);

    // More than is there, from the start; then from the end.
    LARGE_INTEGER offset = {};
    iosb = {};
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 10, &offset));
    Record(iosb.Information);
    iosb.Information = 0x5555;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 10, nullptr));
    Record(iosb.Information);
    offset.QuadPart = 100;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 10, &offset));

    // The two offsets that are not offsets: the end of the file, and the file's position.
    offset.LowPart = 0xFFFFFFFF;
    offset.HighPart = -1;
    Record(NtWriteFile(file.Handle, nullptr, nullptr, nullptr, &iosb, text, 3, &offset));
    Record(QueryHandle(file.Handle).EndOfFile.LowPart);
    offset.LowPart = 0xFFFFFFFE;
    offset.HighPart = -1;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 10, &offset));
    offset.QuadPart = -5;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 10, &offset));

    // Nothing asked for.
    offset.QuadPart = 0;
    iosb.Information = 0x5555;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 0, &offset));
    Record(iosb.Information);
    Record(NtWriteFile(file.Handle, nullptr, nullptr, nullptr, &iosb, text, 0, &offset));
    offset.QuadPart = 8;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 0, &offset));
    CloseHandle(file.Handle);

    // Handles without the access the call needs.
    OPEN_RESULT readOnly = OpenExisting(path, READ_ACCESS);
    Record(NtWriteFile(readOnly.Handle, nullptr, nullptr, nullptr, &iosb, text, 5, nullptr));
    CloseHandle(readOnly.Handle);
    OPEN_RESULT writeOnly = OpenExisting(path, WRITE_ACCESS);
    Record(NtReadFile(writeOnly.Handle, nullptr, nullptr, nullptr, &iosb, buffer, 5, nullptr));
    CloseHandle(writeOnly.Handle);
}

void CheckFlush() {
    MakeFolder(MakeScratchPath("flush"));
    const char *path = MakeScratchPath("flush\\file.bin");
    MakeFile(path, "12345678", 8);
    OPEN_RESULT file = OpenExisting(path, READ_ACCESS);
    IO_STATUS_BLOCK iosb = {};
    iosb.Status = 0x5555;
    Record(NtFlushBuffersFile(file.Handle, &iosb));
    Record(iosb.Status);
    CloseHandle(file.Handle);
    file = OpenExisting(path, WRITE_ACCESS);
    Record(NtFlushBuffersFile(file.Handle, &iosb));
    CloseHandle(file.Handle);
    file = OpenExisting(MakeScratchPath("flush"), FILE_LIST_DIRECTORY | SYNCHRONIZE, SHARE_ALL, FILE_DIRECTORY_FILE);
    Record(NtFlushBuffersFile(file.Handle, &iosb));
    CloseHandle(file.Handle);
    file = OpenExisting(DATA_PARTITION, READ_ACCESS);
    Record(file.Status);
    if (file.Handle)
        Record(NtFlushBuffersFile(file.Handle, &iosb));
    else
        Record(0xFFFFFFFF);
    CloseHandle(file.Handle);
    Record(NtFlushBuffersFile(reinterpret_cast<HANDLE>(0x12345678), &iosb));
    file = OpenExisting("\\??\\D:\\default.xbe", READ_ACCESS, FILE_SHARE_READ);
    if (file.Handle)
        Record(NtFlushBuffersFile(file.Handle, &iosb));
    else
        Record(0xFFFFFFFF);
    CloseHandle(file.Handle);
}

// --- Listing folders

// The names the listing checks make: the folder `sub`, the others files.
constexpr const char *LISTED_NAMES[] = {"alpha.txt", "beta", "a.b.c", "gamma.dat", "sub", "x", "delta.t"};
constexpr ULONG LISTED_COUNT = sizeof(LISTED_NAMES) / sizeof(LISTED_NAMES[0]);

// A listing's buffer: room for many entries.
constexpr ULONG LISTING_BYTES = 1024;

void MakeListedFolder(const char *folder) {
    MakeFolder(folder);
    for (const char *name : LISTED_NAMES) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s\\%s", folder, name);
        if (std::strcmp(name, "sub") == 0)
            MakeFolder(path);
        else
            MakeFile(path, "12345", 5);
    }
}

OPEN_RESULT OpenFolder(const char *folder) {
    return OpenExisting(folder, FILE_LIST_DIRECTORY | SYNCHRONIZE, SHARE_ALL, FILE_DIRECTORY_FILE);
}

// One NtQueryDirectoryFile call for names; pattern nullptr passes no pattern.
NTSTATUS QueryFolder(HANDLE folder, void *buffer, ULONG length, IO_STATUS_BLOCK &iosb, const char *pattern = nullptr, bool restart = false,
                     ULONG informationClass = FileDirectoryInformation) {
    STRING mask = MakeString(pattern ? pattern : "");
    iosb = {};
    return NtQueryDirectoryFile(folder, nullptr, nullptr, nullptr, &iosb, buffer, length, informationClass, pattern ? &mask : nullptr, restart);
}

// The entries a listing buffer holds, at most `most`.
ULONG CountEntries(const UCHAR *buffer, ULONG most) {
    ULONG count = 1;
    for (auto entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(buffer); entry->NextEntryOffset && count < most; count++)
        entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(reinterpret_cast<const UCHAR *>(entry) + entry->NextEntryOffset);
    return count;
}

// What a pattern lists in the folder of the listed names: the first query's status when it fails; else a bit for each listed name returned (bit 0 for the
// first), the count of other names in bits 8-15, and the count of all entries returned in bits 16 and up.
ULONG ListWithPattern(const char *folder, const char *pattern) {
    OPEN_RESULT handle = OpenFolder(folder);
    if (!handle.Handle)
        return static_cast<ULONG>(handle.Status);
    ULONG names = 0, others = 0, total = 0;
    for (ULONG call = 0; call < 4 * LISTED_COUNT; call++) {
        alignas(8) UCHAR buffer[LISTING_BYTES];
        IO_STATUS_BLOCK iosb;
        NTSTATUS status = QueryFolder(handle.Handle, buffer, sizeof(buffer), iosb, pattern);
        if (!NT_SUCCESS(status)) {
            if (call == 0) {
                CloseHandle(handle.Handle);
                return static_cast<ULONG>(status);
            }
            break;
        }
        for (auto entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(buffer);;) {
            ULONG index = 0;
            for (; index < LISTED_COUNT; index++) {
                if (entry->FileNameLength == std::strlen(LISTED_NAMES[index]) && strncasecmp(entry->FileName, LISTED_NAMES[index], entry->FileNameLength) == 0)
                    break;
            }
            if (index < LISTED_COUNT)
                names |= 1u << index;
            else
                others++;
            total++;
            if (entry->NextEntryOffset == 0 || total >= 64)
                break;
            entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(reinterpret_cast<const UCHAR *>(entry) + entry->NextEntryOffset);
        }
    }
    CloseHandle(handle.Handle);
    return names | others << 8 | total << 16;
}

void CheckDirectoryPatterns() {
    const char *folder = MakeScratchPath("patterns");
    MakeListedFolder(folder);
    for (const char *pattern : {static_cast<const char *>(nullptr), "", "*", "*.*", "?", "*.txt", "a*", "beta", "BETA", "*.", "a*c", "????", "*a*", "nomatch",
                                "*.t", "*.*.*", "a.b.c", "*.t*", "?.?.?", "beta.", "*x", "<.txt", "s>b"})
        Record(ListWithPattern(folder, pattern));
}

void CheckDirectoryEnumeration() {
    const char *folder = MakeScratchPath("listing");
    MakeListedFolder(folder);
    alignas(8) UCHAR buffer[LISTING_BYTES];
    alignas(8) UCHAR again[LISTING_BYTES];
    IO_STATUS_BLOCK iosb;
    OPEN_RESULT handle = OpenFolder(folder);
    Record(handle.Status);
    if (!handle.Handle)
        return;

    // The first call, then calls until the kernel says there is no more.
    Record(QueryFolder(handle.Handle, buffer, sizeof(buffer), iosb));
    Record(iosb.Information);
    auto first = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(buffer);
    Record(first->NextEntryOffset);
    Record(CountEntries(buffer, 64));
    ULONG entries = CountEntries(buffer, 64);
    NTSTATUS status = STATUS_SUCCESS;
    for (ULONG call = 0; call < 4 * LISTED_COUNT; call++) {
        status = QueryFolder(handle.Handle, again, sizeof(again), iosb);
        if (!NT_SUCCESS(status))
            break;
        entries += CountEntries(again, 64);
    }
    Record(entries);
    Record(status);
    Record(QueryFolder(handle.Handle, again, sizeof(again), iosb));

    // From the start again.
    Record(QueryFolder(handle.Handle, again, sizeof(again), iosb, nullptr, true));
    auto restarted = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(again);
    Record(restarted->FileNameLength == first->FileNameLength && std::memcmp(restarted->FileName, first->FileName, first->FileNameLength) == 0);
    CloseHandle(handle.Handle);

    // Buffers with too little room: for the entry without its name, for the name's last character, for anything.
    constexpr ULONG NAME_OFFSET = offsetof(FILE_DIRECTORY_INFORMATION, FileName);
    for (ULONG length : {NAME_OFFSET, NAME_OFFSET + 1, 8ul, 0ul}) {
        handle = OpenFolder(folder);
        std::memset(buffer, 0xAA, sizeof(buffer));
        Record(QueryFolder(handle.Handle, buffer, length, iosb));
        Record(iosb.Information);
        CloseHandle(handle.Handle);
    }

    // Other classes, and a handle that is no folder's.
    for (ULONG informationClass : {static_cast<ULONG>(FileFullDirectoryInformation), static_cast<ULONG>(FileBothDirectoryInformation),
                                   static_cast<ULONG>(FileNamesInformation), 99ul}) {
        handle = OpenFolder(folder);
        Record(QueryFolder(handle.Handle, buffer, sizeof(buffer), iosb, nullptr, false, informationClass));
        CloseHandle(handle.Handle);
    }
    char path[512];
    std::snprintf(path, sizeof(path), "%s\\beta", folder);
    handle = OpenExisting(path, READ_ACCESS);
    Record(QueryFolder(handle.Handle, buffer, sizeof(buffer), iosb));
    CloseHandle(handle.Handle);
    Record(QueryFolder(reinterpret_cast<HANDLE>(0x12345678), buffer, sizeof(buffer), iosb));
}

void CheckDirectoryRecord() {
    const char *folder = MakeScratchPath("record");
    MakeListedFolder(folder);
    alignas(8) UCHAR buffer[LISTING_BYTES];
    IO_STATUS_BLOCK iosb;
    for (const char *name : {"alpha.txt", "sub"}) {
        OPEN_RESULT handle = OpenFolder(folder);
        std::memset(buffer, 0, sizeof(buffer));
        Record(QueryFolder(handle.Handle, buffer, sizeof(buffer), iosb, name));
        auto entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(buffer);
        Record(iosb.Information);
        Record(entry->NextEntryOffset);
        Record(entry->FileIndex);
        Record(entry->EndOfFile.LowPart);
        Record(entry->AllocationSize.LowPart);
        Record(entry->FileAttributes);
        Record(entry->FileNameLength);
        Record(entry->CreationTime.QuadPart == entry->LastWriteTime.QuadPart);
        Record(entry->LastAccessTime.QuadPart == entry->LastWriteTime.QuadPart);
        Record(entry->ChangeTime.QuadPart == entry->LastWriteTime.QuadPart);
        Record(entry->LastWriteTime.QuadPart != 0);
        CloseHandle(handle.Handle);
    }
}

// --- Renaming

// Renames what is at `from` through a handle of its own; the status of the open when that fails, else of the call.
NTSTATUS Rename(const char *from, const STRING &to, bool replace, HANDLE root = nullptr) {
    OPEN_RESULT file = OpenExisting(from, DELETE | SYNCHRONIZE);
    if (!file.Handle)
        return file.Status;
    FILE_RENAME_INFORMATION rename = {};
    rename.ReplaceIfExists = replace;
    rename.RootDirectory = root;
    rename.FileName = to;
    IO_STATUS_BLOCK iosb = {};
    NTSTATUS status = NtSetInformationFile(file.Handle, &iosb, &rename, sizeof(rename), FileRenameInformation);
    CloseHandle(file.Handle);
    return status;
}

void CheckRename() {
    MakeFolder(MakeScratchPath("rename"));
    MakeFolder(MakeScratchPath("rename\\other"));
    MakeFolder(MakeScratchPath("rename\\tree"));
    MakeFolder(MakeScratchPath("rename\\tree\\sub"));
    for (const char *name : {"a.bin", "s1.bin", "s2.bin", "s3.bin", "s4.bin", "s5.bin", "s6.bin", "s7.bin", "s8.bin", "s9.bin", "s10.bin", "s11.bin", "c.bin",
                             "e.bin"}) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s\\rename\\%s", SCRATCH_FOLDER, name);
        MakeFile(path, name, 2);
    }
    MakeFile(MakeScratchPath("rename\\d.bin"), "d", 1, FILE_ATTRIBUTE_READONLY);

    // A new name in the same folder.
    Record(Rename(MakeScratchPath("rename\\a.bin"), MakeString("b.bin"), false));
    Record(TryOpenExisting(MakeScratchPath("rename\\a.bin"), READ_ACCESS));
    Record(TryOpenExisting(MakeScratchPath("rename\\b.bin"), READ_ACCESS));

    // Names that are taken: by a file, by the file itself in other letter case, by a read-only file, by a file that is open, by a folder.
    Record(Rename(MakeScratchPath("rename\\s1.bin"), MakeString("c.bin"), false));
    Record(Rename(MakeScratchPath("rename\\s1.bin"), MakeString("c.bin"), true));
    Record(Rename(MakeScratchPath("rename\\s2.bin"), MakeString("S2.BIN"), false));
    Record(Rename(MakeScratchPath("rename\\s3.bin"), MakeString("d.bin"), true));
    Record(QueryAttributes(MakeScratchPath("rename\\d.bin")));
    OPEN_RESULT holder = OpenExisting(MakeScratchPath("rename\\e.bin"), READ_ACCESS);
    Record(Rename(MakeScratchPath("rename\\s4.bin"), MakeString("e.bin"), true));
    CloseHandle(holder.Handle);
    Record(Rename(MakeScratchPath("rename\\s5.bin"), MakeString("other"), true));

    // Into another folder: by a full path, by a folder's handle, by a path that starts nowhere.
    Record(Rename(MakeScratchPath("rename\\s6.bin"), MakeString(MakeScratchPath("rename\\other\\moved.bin")), false));
    Record(TryOpenExisting(MakeScratchPath("rename\\other\\moved.bin"), READ_ACCESS));
    OPEN_RESULT other = OpenFolder(MakeScratchPath("rename\\other"));
    Record(Rename(MakeScratchPath("rename\\s7.bin"), MakeString("by_handle.bin"), false, other.Handle));
    CloseHandle(other.Handle);
    Record(TryOpenExisting(MakeScratchPath("rename\\other\\by_handle.bin"), READ_ACCESS));
    Record(Rename(MakeScratchPath("rename\\s8.bin"), MakeString("other\\relative.bin"), false));
    Record(Rename(MakeScratchPath("rename\\s9.bin"), MakeString(MakeScratchPath("rename\\missing\\x.bin")), false));

    // Folders: into itself, and a new name.
    Record(Rename(MakeScratchPath("rename\\tree"), MakeString(MakeScratchPath("rename\\tree\\sub\\tree")), false));
    Record(Rename(MakeScratchPath("rename\\tree"), MakeString("tree_renamed"), false));
    Record(TryOpenExisting(MakeScratchPath("rename\\tree_renamed\\sub"), FILE_LIST_DIRECTORY | SYNCHRONIZE));

    // Names no file can have; the empty one last.
    Record(Rename(MakeScratchPath("rename\\s10.bin"), MakeString("bad*name"), false));
    Record(Rename(MakeScratchPath("rename\\s11.bin"), MakeString(""), false));
    Record(TryOpenExisting(MakeScratchPath("rename\\s11.bin"), READ_ACCESS));
}

// --- Sizes

void CheckSetSizes() {
    constexpr ULONG FILE_ALLOCATION_INFORMATION_CLASS = 19, FILE_END_OF_FILE_INFORMATION_CLASS = 20;
    MakeFolder(MakeScratchPath("sizes"));
    const char *path = MakeScratchPath("sizes\\file.bin");
    MakeFile(path, "0123456789", 10);
    OPEN_RESULT file = OpenExisting(path, GENERIC_READ | WRITE_ACCESS);
    Record(file.Status);
    if (!file.Handle)
        return;
    RecordSizes(file.Handle);
    IO_STATUS_BLOCK iosb = {};
    auto setSize = [&](ULONG informationClass, LONGLONG bytes) {
        LARGE_INTEGER size;
        size.QuadPart = bytes;
        Record(NtSetInformationFile(file.Handle, &iosb, &size, sizeof(size), informationClass));
        RecordSizes(file.Handle);
    };
    setSize(FILE_END_OF_FILE_INFORMATION_CLASS, 4);
    setSize(FILE_END_OF_FILE_INFORMATION_CLASS, 0x5000);
    setSize(FILE_ALLOCATION_INFORMATION_CLASS, 0xC000);
    setSize(FILE_ALLOCATION_INFORMATION_CLASS, 0x1000);
    setSize(FILE_ALLOCATION_INFORMATION_CLASS, 0);

    // The position: set past the end, then a read from there.
    LARGE_INTEGER position;
    position.QuadPart = 0x100;
    Record(NtSetInformationFile(file.Handle, &iosb, &position, sizeof(position), FilePositionInformation));
    position.QuadPart = 0;
    NtQueryInformationFile(file.Handle, &iosb, &position, sizeof(position), FilePositionInformation);
    Record(position.LowPart);
    char byte = 0;
    Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &iosb, &byte, 1, nullptr));
    position.QuadPart = -1;
    Record(NtSetInformationFile(file.Handle, &iosb, &position, sizeof(position), FilePositionInformation));
    CloseHandle(file.Handle);

    // A handle opened for reading.
    file = OpenExisting(path, READ_ACCESS);
    LARGE_INTEGER size;
    size.QuadPart = 2;
    Record(NtSetInformationFile(file.Handle, &iosb, &size, sizeof(size), FILE_END_OF_FILE_INFORMATION_CLASS));
    CloseHandle(file.Handle);
}

void CheckQueryInformationClasses() {
    MakeFolder(MakeScratchPath("classes"));
    const char *path = MakeScratchPath("classes\\file.bin");
    MakeFile(path, "0123456789", 10);
    OPEN_RESULT file = OpenExisting(path, READ_ACCESS);
    Record(file.Status);
    if (!file.Handle)
        return;
    // Basic, standard, internal, extended attributes, name, position, mode, alignment, all, network open, attribute tag; and two that do not exist.
    for (ULONG informationClass : {4ul, 5ul, 6ul, 7ul, 9ul, 14ul, 16ul, 17ul, 18ul, 34ul, 35ul, 0ul, 99ul}) {
        alignas(8) UCHAR buffer[1024] = {};
        IO_STATUS_BLOCK iosb = {};
        Record(NtQueryInformationFile(file.Handle, &iosb, buffer, sizeof(buffer), informationClass));
        Record(iosb.Information);
    }
    // Room for less than the answer.
    for (ULONG informationClass : {14ul, 34ul}) {
        alignas(8) UCHAR buffer[64] = {};
        IO_STATUS_BLOCK iosb = {};
        Record(NtQueryInformationFile(file.Handle, &iosb, buffer, 4, informationClass));
    }
    CloseHandle(file.Handle);
}

// --- Attributes and times

void CheckAttributes() {
    MakeFolder(MakeScratchPath("attributes"));
    const char *path = MakeScratchPath("attributes\\file.bin");
    const char *folder = MakeScratchPath("attributes\\folder");
    MakeFolder(folder);

    // What a new file gets.
    constexpr ULONG ARCHIVE = 0x20, NORMAL = FILE_ATTRIBUTE_NORMAL, DIRECTORY = FILE_ATTRIBUTE_DIRECTORY;
    for (ULONG attributes : {0ul, NORMAL, FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN, DIRECTORY, ARCHIVE, 0x4000ul}) {
        OPEN_RESULT file = OpenPath(path, WRITE_ACCESS, attributes, SHARE_ALL, FILE_CREATE, FILE_NON_DIRECTORY_FILE);
        if (file.Handle)
            Record(QueryHandle(file.Handle).FileAttributes);
        else
            Record(file.Status);
        CloseHandle(file.Handle);
        RemovePath(path);
    }

    // After a write.
    MakeFile(path, "12345", 5);
    Record(QueryAttributes(path));

    // Set afterwards.
    for (ULONG attributes : {FILE_ATTRIBUTE_SYSTEM, 0ul, NORMAL, DIRECTORY, FILE_ATTRIBUTE_READONLY | ARCHIVE, NORMAL | FILE_ATTRIBUTE_HIDDEN}) {
        FILE_BASIC_INFORMATION basic = {};
        basic.FileAttributes = attributes;
        Record(SetBasicInformation(path, basic));
        Record(QueryAttributes(path));
    }

    // A folder's.
    Record(QueryAttributes(folder));
    FILE_BASIC_INFORMATION basic = {};
    basic.FileAttributes = FILE_ATTRIBUTE_READONLY;
    Record(SetBasicInformation(folder, basic));
    Record(QueryAttributes(folder));
    basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    Record(SetBasicInformation(folder, basic));
    Record(QueryAttributes(folder));
}

// How far a stored time is from the one asked for, in the kernel's 100-nanosecond units; 0x80000000 when further than the word holds.
ULONG MeasureTimeDifference(LARGE_INTEGER stored, LONGLONG requested) {
    LONGLONG difference = stored.QuadPart - requested;
    if (difference > 0x7FFFFFFF || difference < -0x7FFFFFFF)
        return 0x80000000;
    return static_cast<ULONG>(static_cast<LONG>(difference));
}

void CheckTimes() {
    // 2003-02-01 01:02:03, 2005-06-15 12:34:57.123, 2004-03-04 05:06:08, 1999-12-31 23:59:58 and 2200-01-01 00:00:00, as the kernel counts time.
    constexpr LONGLONG CREATED = 0x01C2C98D880E3780, WRITTEN = 0x01C571A6A37BB330, ACCESSED = 0x01C401A66726A000;
    constexpr LONGLONG BEFORE_2000 = 0x01BF53EB243C1300, YEAR_2200 = 0x029F8E129EF10000;
    MakeFolder(MakeScratchPath("times"));
    const char *path = MakeScratchPath("times\\file.bin");
    MakeFile(path, "12345", 5);
    FILE_BASIC_INFORMATION basic = {};
    basic.CreationTime.QuadPart = CREATED;
    basic.LastWriteTime.QuadPart = WRITTEN;
    basic.LastAccessTime.QuadPart = ACCESSED;
    Record(SetBasicInformation(path, basic));
    FILE_NETWORK_OPEN_INFORMATION information;
    Record(QueryPath(path, information));
    Record(MeasureTimeDifference(information.CreationTime, CREATED));
    Record(MeasureTimeDifference(information.LastWriteTime, WRITTEN));
    Record(MeasureTimeDifference(information.LastAccessTime, ACCESSED));
    Record(MeasureTimeDifference(information.ChangeTime, WRITTEN));
    LARGE_INTEGER storedWrite = information.LastWriteTime;

    // The time that asks the kernel to leave the file's write time alone, then a write.
    basic = {};
    basic.LastWriteTime.QuadPart = -1;
    Record(SetBasicInformation(path, basic));
    QueryPath(path, information);
    Record(information.LastWriteTime.QuadPart == storedWrite.QuadPart);
    OPEN_RESULT file = OpenExisting(path, WRITE_ACCESS);
    IO_STATUS_BLOCK iosb = {};
    char byte = 'x';
    NtWriteFile(file.Handle, nullptr, nullptr, nullptr, &iosb, &byte, 1, nullptr);
    CloseHandle(file.Handle);
    QueryPath(path, information);
    Record(information.LastWriteTime.QuadPart == storedWrite.QuadPart);
    Record(MeasureTimeDifference(information.CreationTime, CREATED));

    // Years the disk's format may not hold.
    for (LONGLONG time : {BEFORE_2000, YEAR_2200, static_cast<LONGLONG>(1), static_cast<LONGLONG>(-2)}) {
        basic = {};
        basic.LastWriteTime.QuadPart = time;
        Record(SetBasicInformation(path, basic));
        QueryPath(path, information);
        Record(MeasureTimeDifference(information.LastWriteTime, time));
    }
}

// --- Names

void CheckOneByteNames() {
    MakeFolder(MakeScratchPath("names"));
    char path[512];
    ULONG prefix = static_cast<ULONG>(std::snprintf(path, sizeof(path), "%s\\names\\", SCRATCH_FOLDER));
    ULONG accepted[8] = {};
    ULONG acceptedCount = 0;
    NTSTATUS firstRefusal = 0, otherRefusal = 0;
    for (ULONG byte = 1; byte < 256; byte++) {
        if (byte == '\\')
            continue;
        path[prefix] = static_cast<char>(byte);
        STRING name = MakeString(path, prefix + 1);
        OPEN_RESULT file = OpenPath(name, ALL_ACCESS, FILE_ATTRIBUTE_NORMAL, SHARE_ALL, FILE_CREATE, FILE_NON_DIRECTORY_FILE);
        if (file.Handle) {
            accepted[byte / 32] |= 1u << (byte % 32);
            acceptedCount++;
            CloseHandle(file.Handle);
            RemovePath(name);
        } else if (!firstRefusal) {
            firstRefusal = file.Status;
        } else if (file.Status != firstRefusal && !otherRefusal) {
            otherRefusal = file.Status;
        }
    }
    Record(acceptedCount);
    for (ULONG word : accepted)
        Record(word);
    Record(firstRefusal);
    Record(otherRefusal);
}

void CheckNameForms() {
    MakeFolder(MakeScratchPath("forms"));
    constexpr const char *NAMES[] = {
        "f23456789012345678901234567890123456789.42", "f234567890123456789012345678901234567890.43", "trail.", "trail ", " lead", ".lead", "..",
        "a..b",  "a*b",  "a?b",  "a:b",  "a\"b",  "a<b",  "a|b",  "a/b",  "a+b,c;d=e",  "COM1",  "NUL",  "\xE9t\xE9",  "\x80\xFF",
    };
    for (const char *name : NAMES) {
        char path[512];
        std::snprintf(path, sizeof(path), "%s\\forms\\%s", SCRATCH_FOLDER, name);
        NTSTATUS status = TryOpenPath(path, ALL_ACCESS, FILE_CREATE, FILE_NON_DIRECTORY_FILE);
        Record(status);
        if (NT_SUCCESS(status))
            RemovePath(path);
    }
    Record(TryOpenPath(MakeScratchPath("forms\\\\twice.bin"), ALL_ACCESS, FILE_CREATE, FILE_NON_DIRECTORY_FILE));

    // Folders of forty characters inside each other, until the kernel refuses the path.
    char deep[512];
    ULONG length = static_cast<ULONG>(std::snprintf(deep, sizeof(deep), "%s\\forms", SCRATCH_FOLDER));
    ULONG depth = 0;
    NTSTATUS refusal = STATUS_SUCCESS;
    for (; depth < 8; depth++) {
        deep[length++] = '\\';
        std::memset(deep + length, 'a' + depth, 40);
        length += 40;
        deep[length] = 0;
        refusal = TryOpenPath(deep, READ_ACCESS, FILE_CREATE, FILE_DIRECTORY_FILE);
        if (!NT_SUCCESS(refusal))
            break;
    }
    Record(depth);
    Record(depth < 8 ? length : 0);
    Record(depth < 8 ? static_cast<ULONG>(refusal) : 0);
}

// --- The volume

void CheckVolumeClasses() {
    OPEN_RESULT folder = OpenFolder(MakeScratchPath(""));
    Record(folder.Status);
    if (!folder.Handle)
        return;
    // Volume, label, size, device, attribute, control, full size, object id; and two that do not exist.
    for (ULONG informationClass : {1ul, 2ul, 3ul, 4ul, 5ul, 6ul, 7ul, 8ul, 0ul, 99ul}) {
        alignas(8) UCHAR buffer[512] = {};
        IO_STATUS_BLOCK iosb = {};
        Record(NtQueryVolumeInformationFile(folder.Handle, &iosb, buffer, sizeof(buffer), informationClass));
        Record(iosb.Information);
    }
    CloseHandle(folder.Handle);
}

void CheckVolumeValues() {
    OPEN_RESULT folder = OpenFolder(MakeScratchPath(""));
    Record(folder.Status);
    if (!folder.Handle)
        return;
    alignas(8) ULONG words[128];
    IO_STATUS_BLOCK iosb = {};
    // Size: total and available units (64 bits each), sectors per unit, bytes per sector.
    std::memset(words, 0, sizeof(words));
    NtQueryVolumeInformationFile(folder.Handle, &iosb, words, sizeof(words), 3);
    Record(words[0]);
    Record(words[1]);
    Record(words[4]);
    Record(words[5]);
    // Attribute: flags, the longest name, the file system's name and its length.
    std::memset(words, 0, sizeof(words));
    NtQueryVolumeInformationFile(folder.Handle, &iosb, words, sizeof(words), 5);
    Record(words[0]);
    Record(words[1]);
    Record(words[2]);
    Record(words[3]);
    Record(words[4]);
    // Volume: the label's length and the byte after it; device: type and characteristics.
    std::memset(words, 0, sizeof(words));
    NtQueryVolumeInformationFile(folder.Handle, &iosb, words, sizeof(words), 1);
    Record(words[3]);
    Record(words[4] & 0xFF);
    std::memset(words, 0, sizeof(words));
    NtQueryVolumeInformationFile(folder.Handle, &iosb, words, sizeof(words), 4);
    Record(words[0]);
    Record(words[1]);
    CloseHandle(folder.Handle);
}

void CheckVolumeBufferLengths() {
    OPEN_RESULT folder = OpenFolder(MakeScratchPath(""));
    Record(folder.Status);
    if (!folder.Handle)
        return;
    struct REQUEST {
        ULONG Class, Length;
    };
    constexpr REQUEST REQUESTS[] = {{1, 0x17}, {1, 0x18}, {1, 0x14}, {3, 0x17}, {3, 0x18}, {4, 7}, {4, 8}, {5, 12}, {5, 15}, {5, 16}, {5, 20}, {1, 0}};
    for (const REQUEST &request : REQUESTS) {
        alignas(8) UCHAR buffer[512] = {};
        IO_STATUS_BLOCK iosb = {};
        Record(NtQueryVolumeInformationFile(folder.Handle, &iosb, buffer, request.Length, request.Class));
    }
    CloseHandle(folder.Handle);
    alignas(8) UCHAR buffer[512] = {};
    IO_STATUS_BLOCK iosb = {};
    Record(NtQueryVolumeInformationFile(reinterpret_cast<HANDLE>(0x12345678), &iosb, buffer, sizeof(buffer), 99));
    Record(NtQueryVolumeInformationFile(reinterpret_cast<HANDLE>(0x12345678), &iosb, buffer, sizeof(buffer), 3));
}

// --- Deleting

void CheckDeleteFile() {
    MakeFolder(MakeScratchPath("delete"));
    MakeFolder(MakeScratchPath("delete\\empty"));
    MakeFolder(MakeScratchPath("delete\\full"));
    MakeFile(MakeScratchPath("delete\\full\\file.bin"), "1", 1);
    const char *held = MakeScratchPath("delete\\held.bin");
    const char *readOnly = MakeScratchPath("delete\\readonly.bin");
    MakeFile(held, "1", 1);
    MakeFile(readOnly, "1", 1, FILE_ATTRIBUTE_READONLY);
    Record(DeleteByPath(MakeScratchPath("delete\\missing.bin")));
    Record(DeleteByPath(MakeScratchPath("delete\\missing\\file.bin")));

    // A file that is open: without, then with, sharing that allows the delete.
    OPEN_RESULT holder = OpenExisting(held, READ_ACCESS, FILE_SHARE_READ | FILE_SHARE_WRITE);
    Record(DeleteByPath(held));
    CloseHandle(holder.Handle);
    holder = OpenExisting(held, READ_ACCESS);
    Record(DeleteByPath(held));
    Record(TryOpenExisting(held, READ_ACCESS));
    CloseHandle(holder.Handle);
    Record(TryOpenExisting(held, READ_ACCESS));

    Record(DeleteByPath(readOnly));
    Record(TryOpenExisting(readOnly, READ_ACCESS));
    Record(DeleteByPath(MakeScratchPath("delete\\full")));
    Record(TryOpenExisting(MakeScratchPath("delete\\full\\file.bin"), READ_ACCESS));
    Record(DeleteByPath(MakeScratchPath("delete\\empty")));
    Record(TryOpenExisting(MakeScratchPath("delete\\empty"), FILE_LIST_DIRECTORY | SYNCHRONIZE));

    // Attributes by path.
    FILE_NETWORK_OPEN_INFORMATION information;
    Record(QueryPath(MakeScratchPath("delete\\missing.bin"), information));
    Record(QueryPath(MakeScratchPath("delete\\missing\\file.bin"), information));
    Record(QueryPath(MakeScratchPath("delete\\full"), information));
    Record(information.FileAttributes);
    Record(information.EndOfFile.LowPart);
}

// --- Scatter and gather

// Every call here is one the kernel should refuse; where a kernel does not, the transfer is one page between the scratch file and a buffer of the title's.
void CheckScatterGatherRefusals() {
    MakeFolder(MakeScratchPath("scatter"));
    const char *path = MakeScratchPath("scatter\\file.bin");
    static char contents[4 * PAGE_SIZE]; // the scratch file's contents: zeros
    MakeFile(path, contents, sizeof(contents));

    // A page for the data and a page for the segment array, whose every entry names the data page.
    PVOID pages = nullptr;
    SIZE_T size = 2 * PAGE_SIZE;
    NTSTATUS status = NtAllocateVirtualMemory(&pages, 0, &size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    Record(status);
    if (!NT_SUCCESS(status))
        return;
    auto segments = reinterpret_cast<PVOID *>(static_cast<UCHAR *>(pages) + PAGE_SIZE);
    for (ULONG i = 0; i < PAGE_SIZE / sizeof(PVOID); i++)
        segments[i] = pages;
    auto array = reinterpret_cast<PFILE_SEGMENT_ELEMENT>(segments);
    IO_STATUS_BLOCK iosb = {};
    LARGE_INTEGER offset = {};
    HANDLE garbage = reinterpret_cast<HANDLE>(0x12345678);
    Record(NtReadFileScatter(garbage, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE, &offset));
    Record(NtWriteFileGather(garbage, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE, &offset));

    // A handle opened for buffered I/O.
    OPEN_RESULT buffered = OpenExisting(path, GENERIC_READ | WRITE_ACCESS);
    Record(NtReadFileScatter(buffered.Handle, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE, &offset));
    Record(NtWriteFileGather(buffered.Handle, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE, &offset));
    CloseHandle(buffered.Handle);

    // Handles opened without buffering: a length that is no whole page, and the wrong access.
    OPEN_RESULT direct = OpenExisting(path, GENERIC_READ | WRITE_ACCESS, SHARE_ALL, FILE_NO_INTERMEDIATE_BUFFERING);
    Record(direct.Status);
    Record(NtReadFileScatter(direct.Handle, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE / 2 + 1, &offset));
    Record(NtWriteFileGather(direct.Handle, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE / 2 + 1, &offset));
    CloseHandle(direct.Handle);
    OPEN_RESULT readOnly = OpenExisting(path, READ_ACCESS, SHARE_ALL, FILE_NO_INTERMEDIATE_BUFFERING);
    Record(NtWriteFileGather(readOnly.Handle, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE, &offset));
    CloseHandle(readOnly.Handle);
    OPEN_RESULT writeOnly = OpenExisting(path, WRITE_ACCESS, SHARE_ALL, FILE_NO_INTERMEDIATE_BUFFERING);
    Record(NtReadFileScatter(writeOnly.Handle, nullptr, nullptr, nullptr, &iosb, array, PAGE_SIZE, &offset));
    CloseHandle(writeOnly.Handle);
    size = 0;
    NtFreeVirtualMemory(&pages, &size, MEM_RELEASE);
}

// --- Device paths and the disc

void CheckDevicePaths() {
    struct REQUEST {
        const char *Path;
        ULONG Attributes;
    };
    constexpr REQUEST REQUESTS[] = {
        {"\\??\\D:\\default.xbe", OBJ_CASE_INSENSITIVE},
        {"\\??\\D:\\\\default.xbe", OBJ_CASE_INSENSITIVE},
        {"\\\\??\\D:\\default.xbe", OBJ_CASE_INSENSITIVE},
        {"\\??\\d:\\DEFAULT.XBE", OBJ_CASE_INSENSITIVE},
        {"\\??\\D:\\DEFAULT.XBE", 0},
        {"\\Device\\CdRom0\\default.xbe", OBJ_CASE_INSENSITIVE},
        {"\\device\\cdrom0\\default.xbe", 0},
        {"\\Device\\CdRom0", OBJ_CASE_INSENSITIVE},
        {"\\Device\\CdRom0\\", OBJ_CASE_INSENSITIVE},
        {"\\Device\\Harddisk0\\Partition1", OBJ_CASE_INSENSITIVE},
        {"\\Device\\Harddisk0\\Partition1\\", OBJ_CASE_INSENSITIVE},
        {"\\Device\\Harddisk0\\Partition20\\file.bin", OBJ_CASE_INSENSITIVE},
        {"\\Device\\Harddisk1\\Partition1\\file.bin", OBJ_CASE_INSENSITIVE},
        {"\\Device\\OxosConformanceNoDevice\\file.bin", OBJ_CASE_INSENSITIVE},
        {"D:\\default.xbe", OBJ_CASE_INSENSITIVE},
        {"default.xbe", OBJ_CASE_INSENSITIVE},
        {"", OBJ_CASE_INSENSITIVE},
        {"\\", OBJ_CASE_INSENSITIVE},
        {"\\Device", OBJ_CASE_INSENSITIVE},
        {"\\??\\Q:\\file.bin", OBJ_CASE_INSENSITIVE},
    };
    for (const REQUEST &request : REQUESTS) {
        OPEN_RESULT file = OpenPath(MakeString(request.Path), READ_ACCESS, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OPEN, 0, nullptr, request.Attributes);
        Record(file.Status);
        CloseHandle(file.Handle);
    }
}

// The disc the runner makes has default.xbe, skip_checks.txt and three files named disc_a.txt, disc_b.txt and disc_c.txt.
void CheckDiscFileAnswers() {
    const char *path = "\\??\\D:\\default.xbe";
    FILE_NETWORK_OPEN_INFORMATION information;
    Record(QueryPath(path, information));
    Record(information.FileAttributes);
    Record(information.AllocationSize.LowPart - information.EndOfFile.LowPart);
    Record(information.CreationTime.QuadPart == information.LastWriteTime.QuadPart);

    // Opens that would write.
    Record(TryOpenExisting(path, WRITE_ACCESS, FILE_SHARE_READ));
    Record(TryOpenExisting(path, DELETE | SYNCHRONIZE, FILE_SHARE_READ));
    Record(TryOpenPath(path, READ_ACCESS, FILE_OPEN_IF, 0));
    Record(TryOpenPath(path, READ_ACCESS, FILE_OVERWRITE, 0));
    Record(TryOpenPath(path, READ_ACCESS, FILE_CREATE, 0));
    Record(TryOpenPath("\\??\\D:\\missing.bin", READ_ACCESS, FILE_OPEN, 0));
    Record(TryOpenPath("\\??\\D:\\missing.bin", READ_ACCESS, FILE_OPEN_IF, 0));
    Record(TryOpenPath("\\??\\D:\\missing.bin", READ_ACCESS, FILE_CREATE, 0));
    Record(DeleteByPath(path));

    // The volume's answers through a file's handle.
    OPEN_RESULT file = OpenExisting(path, READ_ACCESS, FILE_SHARE_READ);
    Record(file.Status);
    if (file.Handle) {
        alignas(8) ULONG words[64];
        IO_STATUS_BLOCK iosb = {};
        std::memset(words, 0, sizeof(words));
        Record(NtQueryVolumeInformationFile(file.Handle, &iosb, words, 16, 5));
        std::memset(words, 0, sizeof(words));
        Record(NtQueryVolumeInformationFile(file.Handle, &iosb, words, sizeof(words), 5));
        Record(words[0]);
        Record(words[1]);
        Record(words[2]);
        Record(words[3]);
        std::memset(words, 0, sizeof(words));
        Record(NtQueryVolumeInformationFile(file.Handle, &iosb, words, sizeof(words), 3));
        Record(words[4]);
        Record(words[5]);
        IO_STATUS_BLOCK readStatus = {};
        char byte = 0;
        LARGE_INTEGER offset;
        offset.QuadPart = information.EndOfFile.QuadPart;
        Record(NtReadFile(file.Handle, nullptr, nullptr, nullptr, &readStatus, &byte, 1, &offset));
        CloseHandle(file.Handle);
    }

    // The order the disc's folder lists its five files in: a hex digit each (1 default.xbe, 2 to 4 disc_a to disc_c, 5 skip_checks.txt, F another name).
    OPEN_RESULT root = OpenFolder("\\??\\D:\\");
    Record(root.Status);
    ULONG order = 0, entries = 0;
    for (ULONG call = 0; root.Handle && call < 16; call++) {
        alignas(8) UCHAR buffer[LISTING_BYTES];
        IO_STATUS_BLOCK iosb;
        if (!NT_SUCCESS(QueryFolder(root.Handle, buffer, sizeof(buffer), iosb)))
            break;
        for (auto entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(buffer); entries < 8; entries++) {
            ULONG digit = 0xF;
            if (entry->FileNameLength == 11 && strncasecmp(entry->FileName, "default.xbe", 11) == 0)
                digit = 1;
            else if (entry->FileNameLength == 10 && strncasecmp(entry->FileName, "disc_", 5) == 0)
                digit = 2 + ((entry->FileName[5] | 0x20) - 'a');
            else if (entry->FileNameLength == 15 && strncasecmp(entry->FileName, "skip_checks.txt", 15) == 0)
                digit = 5;
            order = order << 4 | (digit & 0xF);
            if (entry->NextEntryOffset == 0) {
                entries++;
                break;
            }
            entry = reinterpret_cast<const FILE_DIRECTORY_INFORMATION *>(reinterpret_cast<const UCHAR *>(entry) + entry->NextEntryOffset);
        }
    }
    Record(order);
    Record(entries);
    CloseHandle(root.Handle);
}

const CHECK CHECKS[] = {
    {"io.create.dispositions",
     "open_missing_status,open_missing_information,overwrite_missing_status,overwrite_missing_information,create_status,create_information,"
     "create_existing_status,create_existing_information,open_status,open_information,open_if_status,open_if_information,overwrite_status,"
     "overwrite_information,overwrite_if_status,overwrite_if_information,supersede_status,supersede_information,open_if_missing_status,"
     "open_if_missing_information,overwrite_if_missing_status,overwrite_if_missing_information,supersede_missing_status,supersede_missing_information,"
     "disposition_6_status",
     CheckCreateDispositions},
    {"io.create.options",
     "file_as_folder,folder_as_file,folder_no_option,folder_for_writing,make_folder_status,make_folder_information,make_folder_again,missing_folder,"
     "file_as_path_component,file_trailing_separator,folder_trailing_separator,both_kinds,relative_file,relative_empty_name,relative_leading_separator,"
     "relative_dot_dot,relative_dot,delete_on_close_status,gone_after_close,delete_on_close_without_delete_access,gone_after_second_close",
     CheckCreateOptions},
    {"io.create.sharing",
     "hold_unshared_status,read_while_unshared_write,attributes_while_unshared_write,read_while_shared_read,write_while_shared_read,unshared_while_held,"
     "delete_access_while_shared_read,overwrite_while_open_status,overwrite_while_open_information,length_after_overwrite,supersede_while_open_status,"
     "supersede_while_open_information,length_after_supersede",
     CheckCreateSharing},
    {"io.create.overwrite_if_while_open",
     "hold_status,while_open_status,while_open_information,length_while_open,once_closed_status,once_closed_information,length_once_closed",
     CheckOverwriteIfWhileOpen},
    {"io.read_write.basics",
     "create_status,write_status,write_information,position_after_write,read_status,read_information,read_at_end_status,read_at_end_information,"
     "read_past_end_status,write_to_end_status,length_after_write_to_end,read_at_position_status,negative_offset_status,read_nothing_status,"
     "read_nothing_information,write_nothing_status,read_nothing_at_end_status,write_read_only_handle_status,read_write_only_handle_status",
     CheckReadWrite},
    {"io.flush",
     "read_handle_status,read_handle_block_status,write_handle_status,folder_handle_status,volume_open_status,volume_handle_status,invalid_handle_status,"
     "disc_file_status",
     CheckFlush},
    {"io.directory.patterns",
     "no_pattern,empty,star,star_dot_star,question,star_dot_txt,a_star,beta,beta_upper_case,star_dot,a_star_c,four_questions,star_a_star,no_match,"
     "star_dot_t,star_dot_star_dot_star,a_dot_b_dot_c,star_dot_t_star,question_dot_question_dot_question,beta_dot,star_x,less_than_dot_txt,"
     "s_greater_than_b",
     CheckDirectoryPatterns},
    {"io.directory.enumeration",
     "open_status,first_status,first_information,first_next_entry_offset,entries_in_first_call,entries_in_all,end_status,after_end_status,restart_status,"
     "restart_gives_first_again,no_room_for_name_status,no_room_for_name_information,room_for_one_character_status,room_for_one_character_information,"
     "eight_bytes_status,eight_bytes_information,zero_bytes_status,zero_bytes_information,full_class_status,both_class_status,names_class_status,"
     "class_99_status,file_handle_status,invalid_handle_status",
     CheckDirectoryEnumeration},
    {"io.directory.record",
     "file_status,file_information,file_next_entry_offset,file_index,file_length,file_allocation,file_attributes,file_name_length,"
     "file_creation_equals_write,file_access_equals_write,file_change_equals_write,file_write_time_set,folder_status,folder_information,"
     "folder_next_entry_offset,folder_index,folder_length,folder_allocation,folder_attributes,folder_name_length,folder_creation_equals_write,"
     "folder_access_equals_write,folder_change_equals_write,folder_write_time_set",
     CheckDirectoryRecord},
    {"io.rename",
     "plain_status,old_name_open,new_name_open,taken_status,taken_replace_status,other_case_status,read_only_target_replace_status,"
     "read_only_target_attributes,open_target_replace_status,folder_target_replace_status,full_path_status,full_path_open,by_folder_handle_status,"
     "by_folder_handle_open,relative_path_status,missing_folder_status,folder_into_itself_status,folder_status,folder_contents_open,"
     "invalid_name_status,empty_name_status,open_after_empty_name",
     CheckRename},
    {"io.set_information.sizes",
     "open_status,length,allocation,shrink_status,length_after_shrink,allocation_after_shrink,grow_status,length_after_grow,allocation_after_grow,"
     "allocate_more_status,length_after_allocate_more,allocation_after_allocate_more,allocate_less_status,length_after_allocate_less,"
     "allocation_after_allocate_less,allocate_zero_status,length_after_allocate_zero,allocation_after_allocate_zero,set_position_status,position,"
     "read_at_position_status,negative_position_status,read_handle_status",
     CheckSetSizes},
    {"io.query_information.classes",
     "open_status,basic_status,basic_information,standard_status,standard_information,internal_status,internal_information,ea_status,ea_information,"
     "name_status,name_information,position_status,position_information,mode_status,mode_information,alignment_status,alignment_information,all_status,"
     "all_information,network_open_status,network_open_information,attribute_tag_status,attribute_tag_information,class_0_status,class_0_information,"
     "class_99_status,class_99_information,position_short_status,network_open_short_status",
     CheckQueryInformationClasses},
    {"io.attributes",
     "created_with_0,created_with_normal,created_with_readonly_hidden,created_with_directory,created_with_archive,created_with_4000,after_write,"
     "set_system_status,after_set_system,set_0_status,after_set_0,set_normal_status,after_set_normal,set_directory_status,after_set_directory,"
     "set_readonly_archive_status,after_set_readonly_archive,set_normal_hidden_status,after_set_normal_hidden,folder,folder_set_readonly_status,"
     "folder_after_readonly,folder_set_normal_status,folder_after_normal",
     CheckAttributes},
    {"io.times",
     "set_status,query_status,creation_difference,write_difference,access_difference,change_minus_written_difference,keep_write_time_status,"
     "write_time_kept,write_time_kept_after_write,creation_difference_after_write,before_2000_status,before_2000_difference,year_2200_status,"
     "year_2200_difference,time_1_status,time_1_difference,time_minus_2_status,time_minus_2_difference",
     CheckTimes},
    {"io.names.one_byte",
     "accepted,bytes_00_1f,bytes_20_3f,bytes_40_5f,bytes_60_7f,bytes_80_9f,bytes_a0_bf,bytes_c0_df,bytes_e0_ff,first_refusal_status,other_refusal_status",
     CheckOneByteNames},
    {"io.names.forms",
     "length_42,length_43,trailing_dot,trailing_space,leading_space,leading_dot,dot_dot,two_dots_inside,star,question,colon,quote,less_than,bar,slash,"
     "plus_comma_semicolon_equals,com1,nul,e_acute,bytes_80_ff,two_separators,folders_nested,refused_path_length,refusal_status",
     CheckNameForms},
    {"io.volume.classes",
     "open_status,volume_status,volume_information,label_status,label_information,size_status,size_information,device_status,device_information,"
     "attribute_status,attribute_information,control_status,control_information,full_size_status,full_size_information,object_id_status,"
     "object_id_information,class_0_status,class_0_information,class_99_status,class_99_information",
     CheckVolumeClasses},
    {"io.volume.values",
     "open_status,total_units,total_units_high,sectors_per_unit,bytes_per_sector,attribute_flags,longest_name,file_system_name_length,"
     "file_system_name_text,after_name_text,label_length,byte_after_label_length,device_type,device_characteristics",
     CheckVolumeValues},
    {"io.volume.buffer_lengths",
     "open_status,volume_17,volume_18,volume_14,size_17,size_18,device_7,device_8,attribute_12,attribute_15,attribute_16,attribute_20,volume_0,"
     "invalid_handle_class_99,invalid_handle_size",
     CheckVolumeBufferLengths},
    {"io.delete_file",
     "missing_status,missing_folder_status,open_not_shared_for_delete_status,open_shared_for_delete_status,open_while_delete_pending,open_after_close,"
     "read_only_status,read_only_open_after,full_folder_status,full_folder_file_open_after,empty_folder_status,empty_folder_open_after,"
     "attributes_missing_status,attributes_missing_folder_status,attributes_folder_status,folder_attributes,folder_length",
     CheckDeleteFile},
    {"io.scatter_gather.refusals",
     "pages_status,read_invalid_handle,write_invalid_handle,read_buffered_handle,write_buffered_handle,unbuffered_open_status,read_half_page,"
     "write_half_page,write_read_only_handle,read_write_only_handle",
     CheckScatterGatherRefusals},
    {"io.device_paths",
     "d_drive_file,two_separators,two_leading_separators,other_case_insensitive,other_case_sensitive,device_file,device_other_case_sensitive,disc_volume,"
     "disc_root,partition_volume,partition_root,partition_20,second_disk,missing_device,no_object_directory,bare_name,empty,root_directory,"
     "device_directory,missing_drive_letter",
     CheckDevicePaths},
    {"io.disc_file.answers",
     "query_status,attributes,allocation_minus_length,creation_equals_write,open_for_writing,open_for_delete,open_if_existing,overwrite_existing,"
     "create_existing,open_missing,open_if_missing,create_missing,delete_file,open_status,attribute_16_bytes_status,attribute_status,attribute_flags,"
     "longest_name,file_system_name_length,file_system_name_text,size_status,sectors_per_unit,bytes_per_sector,read_at_end_status,root_open_status,"
     "listing_order,listing_entries",
     CheckDiscFileAnswers},
};

} // namespace

const CHECK_BLOCK FileChecks = {CHECKS, sizeof(CHECKS) / sizeof(CHECKS[0])};

} // namespace conformance
