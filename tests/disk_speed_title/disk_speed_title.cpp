// Disk speed title (spec/oxos_internal/57 §8): writes E:\oxos_disk_speed.bin (256 MB, 1 MB per unbuffered write, then a flush), reads it back the same
// way, checks every word, deletes it, and writes one line to E:\oxos_disk_speed.txt (and DbgPrint): the write and read rates and whether the data came
// back. Then it starts the dashboard. Only the file system calls are timed, not filling or checking the data. Works under any kernel.
#include <oxos_kernel.h>
#include <xodk/title/title.hpp>

#include <cstdio>
#include <cstring>

namespace {

constexpr ULONG FILE_MEGABYTES = 256, BLOCK_BYTES = 1 << 20;
constexpr ULONG NO_INTERMEDIATE_BUFFERING = 0x08, SEQUENTIAL_ONLY = 0x04; // NtCreateFile options: straight to the disk, read in order
constexpr char DATA_FILE[] = "\\Device\\Harddisk0\\Partition1\\oxos_disk_speed.bin";
constexpr char RESULT_FILE[] = "\\Device\\Harddisk0\\Partition1\\oxos_disk_speed.txt";

alignas(4096) ULONG Block[BLOCK_BYTES / 4]; // one megabyte of data, page-aligned for unbuffered transfers

// Opens Path for writing (created anew) or reading, with Options added.
NTSTATUS OpenFile(const char *Path, bool Write, ULONG Options, HANDLE *Handle) {
    ANSI_STRING name;
    RtlInitAnsiString(&name, Path);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    return NtCreateFile(Handle, (Write ? GENERIC_WRITE : GENERIC_READ) | SYNCHRONIZE, &attributes, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL, 0,
                        Write ? FILE_OVERWRITE_IF : FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | Options);
}

// The words of block Index: each different, so a block read from the wrong place shows.
void FillBlock(ULONG Index) {
    for (ULONG i = 0; i < BLOCK_BYTES / 4; i++) {
        Block[i] = (Index * (BLOCK_BYTES / 4) + i) ^ 0x5A5AA5A5u;
    }
}

// Whether Block holds block Index's words.
bool BlockMatches(ULONG Index) {
    for (ULONG i = 0; i < BLOCK_BYTES / 4; i++) {
        if (Block[i] != ((Index * (BLOCK_BYTES / 4) + i) ^ 0x5A5AA5A5u))
            return false;
    }
    return true;
}

// Performance counter ticks since Start.
ULONGLONG TicksSince(LARGE_INTEGER Start) {
    return (ULONGLONG)(KeQueryPerformanceCounter().QuadPart - Start.QuadPart);
}

// Megabytes per second times ten, for Bytes in Ticks.
ULONG RateTenths(ULONGLONG Bytes, ULONGLONG Ticks) {
    ULONGLONG frequency = (ULONGLONG)KeQueryPerformanceFrequency().QuadPart;
    return Ticks ? (ULONG)(Bytes * 10 * frequency / Ticks / 1000000) : 0;
}

// Writes the file and returns the ticks the writes and the flush took; *Status gets the first failure.
ULONGLONG WriteDataFile(NTSTATUS *Status) {
    HANDLE handle;
    *Status = OpenFile(DATA_FILE, true, NO_INTERMEDIATE_BUFFERING | SEQUENTIAL_ONLY, &handle);
    if (!NT_SUCCESS(*Status))
        return 0;
    ULONGLONG ticks = 0;
    IO_STATUS_BLOCK iosb;
    for (ULONG i = 0; i < FILE_MEGABYTES && NT_SUCCESS(*Status); i++) {
        FillBlock(i);
        LARGE_INTEGER start = KeQueryPerformanceCounter();
        *Status = NtWriteFile(handle, nullptr, nullptr, nullptr, &iosb, Block, BLOCK_BYTES, nullptr);
        ticks += TicksSince(start);
    }
    LARGE_INTEGER start = KeQueryPerformanceCounter();
    NTSTATUS flushed = NtFlushBuffersFile(handle, &iosb);
    ticks += TicksSince(start);
    if (NT_SUCCESS(*Status))
        *Status = flushed;
    NtClose(handle);
    return ticks;
}

// Reads the file back and returns the ticks the reads took; *Status gets the first failure, *BadBlocks the blocks that came back different.
ULONGLONG ReadDataFile(NTSTATUS *Status, ULONG *BadBlocks) {
    HANDLE handle;
    *BadBlocks = 0;
    *Status = OpenFile(DATA_FILE, false, NO_INTERMEDIATE_BUFFERING | SEQUENTIAL_ONLY, &handle);
    if (!NT_SUCCESS(*Status))
        return 0;
    ULONGLONG ticks = 0;
    IO_STATUS_BLOCK iosb;
    for (ULONG i = 0; i < FILE_MEGABYTES && NT_SUCCESS(*Status); i++) {
        std::memset(Block, 0, BLOCK_BYTES);
        LARGE_INTEGER start = KeQueryPerformanceCounter();
        *Status = NtReadFile(handle, nullptr, nullptr, nullptr, &iosb, Block, BLOCK_BYTES, nullptr);
        ticks += TicksSince(start);
        if (NT_SUCCESS(*Status) && !BlockMatches(i))
            (*BadBlocks)++;
    }
    NtClose(handle);
    return ticks;
}

// Deletes the data file.
void DeleteDataFile() {
    ANSI_STRING name;
    RtlInitAnsiString(&name, DATA_FILE);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    NtDeleteFile(&attributes);
}

// Writes Line to the result file (replacing it).
void WriteResult(const char *Line) {
    HANDLE handle;
    if (!NT_SUCCESS(OpenFile(RESULT_FILE, true, 0, &handle)))
        return;
    IO_STATUS_BLOCK iosb;
    NtWriteFile(handle, nullptr, nullptr, nullptr, &iosb, (PVOID)Line, std::strlen(Line), nullptr);
    NtClose(handle);
}

} // namespace

int main() {
    NTSTATUS writeStatus, readStatus = 0;
    ULONG badBlocks = 0;
    ULONGLONG bytes = (ULONGLONG)FILE_MEGABYTES * BLOCK_BYTES;
    ULONGLONG writeTicks = WriteDataFile(&writeStatus);
    ULONGLONG readTicks = NT_SUCCESS(writeStatus) ? ReadDataFile(&readStatus, &badBlocks) : 0;
    DeleteDataFile();
    ULONG write = RateTenths(bytes, writeTicks), read = RateTenths(bytes, readTicks);
    char line[160];
    std::snprintf(line, sizeof(line), "write %lu.%lu MB/s, read %lu.%lu MB/s, %lu MB, write status %08lx, read status %08lx, %lu bad blocks\r\n",
                  write / 10, write % 10, read / 10, read % 10, FILE_MEGABYTES, (ULONG)writeStatus, (ULONG)readStatus, badBlocks);
    WriteResult(line);
    DbgPrint("disk speed: %s", line);
    xodk::title::LaunchDashboard(xodk::title::DashboardPage::MAIN);
}
