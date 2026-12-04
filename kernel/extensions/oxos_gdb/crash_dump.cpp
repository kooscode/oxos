// oxos_gdb's crash dumps (spec/oxos_internal/53). At each title's start: an earlier complete dump kept under its crash's date and time, the reserved file
// (not named as a dump) made ready, its place
// on the disk found (export 415). At the crash, with interrupts off and the kernel's disk driver stopped: the IDE channel driven here, polled DMA straight
// from memory into that file (the pilot, spec 53 §16), the bug-check screen's last lines showing the progress (export 414).
#include "crash_dump.h"

extern "C" OXOS_IMPORT ULONG KiBugCheckData[5]; // the bug check's code and its four parameters (the kernel's data export 162)

// FileEndOfFileInformation's data (NtSetInformationFile).
struct FILE_END_OF_FILE_INFORMATION {
    LARGE_INTEGER EndOfFile; // the file's new length
};

// RtlTimeToTimeFields's result (the SDK declares the type only).
struct _TIME_FIELDS {
    SHORT Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday; // the date and time, Weekday 0 = Sunday
};

namespace crash_dump {
namespace {

constexpr ULONG HEADER_SIZE = 0x4000;                 // the header's bytes before the memory
constexpr ULONG HEADER_SECTORS = HEADER_SIZE / 512;   // 32
constexpr ULONG MAX_RUNS = 16;                        // the file's pieces on the disk, at most
constexpr ULONG MAX_THREADS = 64;                     // thread records in the header
constexpr ULONG MAX_IMAGES = 36;                      // image records in the header
constexpr ULONG SECTORS_PER_COMMAND = 256;            // one WRITE DMA (128 KB)
constexpr ULONG CYCLES_PER_MS = 733000;               // the CPU's clock (733 MHz): the timeouts at the crash, when the clock no longer ticks
constexpr ULONG STATE_RESERVED = 1, STATE_WRITING = 2, STATE_COMPLETE = 3;
constexpr const char *FOLDER = "\\Device\\Harddisk0\\Partition2\\OXOS\\crash";
// The reserved file, named so it is never taken for a dump; a kept dump: the prefix, its crash's date and time (YYYY-MM-DD_HH-MM-SS, sorting as it happened),
// ".crash": 41 characters, one more for a letter when two crashes have the same second (FATX names hold 42)
constexpr const char *FILE_PATH = "\\Device\\Harddisk0\\Partition2\\OXOS\\crash\\oxos_next_crash_dump.reserved";
constexpr const char *SAVED_PREFIX = "oxos_crash_dump_";
constexpr const char *SAVED_SUFFIX = ".crash";

// One thread as the crash found it.
struct THREAD_RECORD {
    ULONG Thread;        // its KTHREAD
    ULONG State;         // 0 new, 1 ready, 2 running, 3 standby, 4 ended, 5 waiting (the debug port's DescribeThread)
    LONG Priority;       // its priority
    ULONG Registers[16]; // gdb's order: eax ecx edx ebx esp ebp esi edi eip eflags cs ss ds es fs gs
};

// One image loaded at the crash.
struct IMAGE_RECORD {
    char Name[16]; // "oxoskrnl", "title", "kernel_modules", or an extension's section name
    ULONG Base;    // where it is loaded
    ULONG Size;    // its SizeOfImage
};

// The file's first 16 KB (spec/oxos_internal/53 §7); the memory follows from physical address 0.
struct HEADER {
    char Magic[8];                                       // 0x000 "OXOSCRSH"
    ULONG FormatVersion;                                 // 0x008 1
    ULONG State;                                         // 0x00C STATE_*
    ULONG HeaderSize;                                    // 0x010 HEADER_SIZE
    ULONG MemorySize;                                    // 0x014 bytes of memory after the header
    char KernelVersion[32];                              // 0x018 the kernel's version text
    ULONG KernelTimeStamp;                               // 0x038 the kernel image's PE time stamp ...
    ULONG KernelCheckSum;                                // 0x03C ... and checksum: which oxoskrnl_*.elf matches
    ULONG BugCheckCode;                                  // 0x040 the bug check
    ULONG BugCheckParameters[4];                         // 0x044 its parameters
    ULONG CrashTimeLow, CrashTimeHigh;                   // 0x054 the console's clock at the crash (KeQuerySystemTime)
    ULONG TitleId;                                       // 0x05C the running title's ID, 0 when none
    char TitlePath[64];                                  // 0x060 its XBE (XeImageFileName)
    ULONG Cr0, Cr2, Cr3, Cr4;                            // 0x0A0 the control registers
    ULONG Irql;                                          // 0x0B0 the IRQL at the bug check
    ULONG CurrentThread;                                 // 0x0B4 the KTHREAD that bug-checked
    ULONG ThreadCount;                                   // 0x0B8 records in Threads
    ULONG ImageCount;                                    // 0x0BC records in Images
    ULONG ContextKind;                                   // 0x0C0 1: an exception's frame (bug check 0x1E), 2: the bug check's own frame
    ULONG Context[16];                                   // 0x0C4 the crashing context, gdb's order
    UCHAR Unused1[0x200 - 0x104];                        // 0x104
    THREAD_RECORD Threads[MAX_THREADS];                  // 0x200
    UCHAR Unused2[0x1600 - 0x200 - MAX_THREADS * 76];    // 0x1500
    IMAGE_RECORD Images[MAX_IMAGES];                     // 0x1600
};
static_assert(sizeof(THREAD_RECORD) == 76 && sizeof(IMAGE_RECORD) == 24, "the records' layout");
static_assert(__builtin_offsetof(HEADER, Context) == 0xC4 && __builtin_offsetof(HEADER, Threads) == 0x200 &&
                  __builtin_offsetof(HEADER, Images) == 0x1600 && sizeof(HEADER) <= HEADER_SIZE,
              "the header's layout (spec/oxos_internal/53 §7)");

bool Armed;                     // Prepare made the file ready: a crash writes the dump
bool Written;                   // the crash path has run (once)
bool Announced;                 // the bug check's stop found no gdb attached: the screen came up saying so, WaitAfterBugCheck writes the dump
ULONG MemorySize;               // the console's memory, bytes
OXOS_SECTOR_RUN Runs[MAX_RUNS]; // the reserved file's sectors on the disk
ULONG RunCount;                 // runs in Runs
HEADER *Header;                 // HEADER_SIZE bytes of system memory (movable pages, spec/oxos_internal/34 §8.2): the header as written
ULONG *PrdTable;                // the bus master's physical region table: the page after the header (its physical address read at the crash)
OXOS_TRAP_FRAME Exception;      // the frame of the exception nothing handled (RememberException)
ULONG ExceptionFrame;           // where it was (its esp follows from it)
bool HaveException;             // Exception holds the frame
ULONG LastPercent;              // the progress the screen shows
ULONGLONG LastProgressTsc;      // when it last changed

// --- The files, at each title's start

// The file's state (0 when it is missing or not a dump file) and size.
void ReadState(ULONG &State, ULONGLONG &Size) {
    State = 0;
    Size = 0;
    HANDLE file;
    if (!NT_SUCCESS(oxos_file_open(FILE_PATH, GENERIC_READ, FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, &file)))
        return;
    IO_STATUS_BLOCK iosb;
    FILE_NETWORK_OPEN_INFORMATION info;
    if (NT_SUCCESS(NtQueryInformationFile(file, &iosb, &info, sizeof(info), FileNetworkOpenInformation)))
        Size = (ULONGLONG)info.EndOfFile.QuadPart;
    UCHAR first[512];
    LARGE_INTEGER offset;
    offset.QuadPart = 0;
    if (NT_SUCCESS(NtReadFile(file, nullptr, nullptr, nullptr, &iosb, first, sizeof(first), &offset)) && memcmp(first, "OXOSCRSH", 8) == 0)
        State = ((const HEADER *)first)->State;
    NtClose(file);
}

// Whether Name is a kept dump's: the prefix and ".crash" (older builds' oxos_crash_dump_NNN.crash too, sorting before the dated ones).
bool IsKeptDump(const char *Name) {
    size_t length = strlen(Name), prefix = strlen(SAVED_PREFIX), suffix = strlen(SAVED_SUFFIX);
    return length > prefix + suffix && strncasecmp(Name, SAVED_PREFIX, prefix) == 0 && strcasecmp(Name + length - suffix, SAVED_SUFFIX) == 0;
}

// A shown message (two lines at most), when toasts are on.
void ShowToast(const char *Text) {
    OXOS_TOAST toast = {Text, OXOS_TOAST_BOTTOM_CENTRE, 4, 0};
    oxos_toast_enqueue(toast);
}

// The complete dump renamed after its crash's date and time (the header's, the console's clock), then the oldest kept dumps deleted until Kept remain.
void KeepDump(ULONG Kept) {
    UCHAR first[512] = {}; // the header's first sector, which holds the crash's time (never the whole 16 KB header on a kernel stack)
    HANDLE file;
    if (NT_SUCCESS(oxos_file_open(FILE_PATH, GENERIC_READ, FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, &file))) {
        IO_STATUS_BLOCK iosb;
        LARGE_INTEGER offset;
        offset.QuadPart = 0;
        NtReadFile(file, nullptr, nullptr, nullptr, &iosb, first, sizeof(first), &offset);
        NtClose(file);
    }
    const HEADER *header = (const HEADER *)first;
    LARGE_INTEGER when;
    when.LowPart = header->CrashTimeLow;
    when.HighPart = (LONG)header->CrashTimeHigh;
    TIME_FIELDS t = {};
    RtlTimeToTimeFields(&when, &t);
    char name[48], path[128];
    snprintf(name, sizeof(name), "%s%04d-%02d-%02d_%02d-%02d-%02d%s", SAVED_PREFIX, t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second, SAVED_SUFFIX);
    for (char letter = 'b'; letter <= 'z'; letter++) { // the same second as a kept one (a clock never set): a letter after the seconds
        snprintf(path, sizeof(path), "%s\\%s", FOLDER, name);
        if (!oxos_file_exists(path))
            break;
        snprintf(name, sizeof(name), "%s%04d-%02d-%02d_%02d-%02d-%02d%c%s", SAVED_PREFIX, t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second, letter,
                 SAVED_SUFFIX);
    }
    NTSTATUS status = oxos_file_rename(FILE_PATH, name);
    oxos_log("Crash dump saved as %s: %#lx", name, (unsigned long)status);
    if (!NT_SUCCESS(status))
        return;
    char **names = nullptr;
    uint32_t count = 0;
    if (NT_SUCCESS(oxos_file_list(FOLDER, names, count))) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < count; i++) // the kept dumps first, sorted by name: their dates in order, the oldest first
            if (IsKeptDump(names[i]))
                names[kept++] = names[i];
        for (uint32_t i = 1; i < kept; i++)
            for (uint32_t k = i; k > 0 && strcasecmp(names[k - 1], names[k]) > 0; k--) {
                char *swap = names[k - 1];
                names[k - 1] = names[k];
                names[k] = swap;
            }
        for (uint32_t i = 0; i + Kept < kept; i++) {
            if (strcasecmp(names[i], name) == 0)
                continue;
            snprintf(path, sizeof(path), "%s\\%s", FOLDER, names[i]);
            oxos_file_delete(path);
        }
        oxos_list_free(names);
    }
    ShowToast("Crash Dump Available!");
}

// The reserved file made at Bytes: only its end of file is set, so the file systems allocate the clusters without writing them (spec 53 §5).
NTSTATUS CreateReserved(ULONGLONG Bytes) {
    HANDLE file;
    NTSTATUS status = oxos_file_create(FILE_PATH, GENERIC_READ | GENERIC_WRITE, 0, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                                       &file, 0);
    if (!NT_SUCCESS(status))
        return status;
    IO_STATUS_BLOCK iosb;
    FILE_END_OF_FILE_INFORMATION end;
    end.EndOfFile.QuadPart = (LONGLONG)Bytes;
    status = NtSetInformationFile(file, &iosb, &end, sizeof(end), FileEndOfFileInformation);
    NtClose(file);
    if (!NT_SUCCESS(status))
        oxos_file_delete(FILE_PATH);
    return status;
}

// The reserved file's runs on the disk (export 415).
NTSTATUS MapFile() {
    HANDLE file;
    NTSTATUS status = oxos_file_open(FILE_PATH, GENERIC_READ, FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, &file);
    if (!NT_SUCCESS(status))
        return status;
    status = oxos_file_sectors(file, Runs, MAX_RUNS, &RunCount);
    NtClose(file);
    return status;
}

// The header's first sector with State, through the file system (at a title's start).
NTSTATUS WriteState(ULONG State) {
    Header->State = State;
    HANDLE file;
    NTSTATUS status = oxos_file_open(FILE_PATH, GENERIC_WRITE, 0, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, &file);
    if (!NT_SUCCESS(status))
        return status;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER offset;
    offset.QuadPart = 0;
    status = NtWriteFile(file, nullptr, nullptr, nullptr, &iosb, Header, 512, &offset);
    NtClose(file);
    return status;
}

// The header's fields that do not change during the launch.
void FillFixedFields() {
    memset(Header, 0, HEADER_SIZE);
    memcpy(Header->Magic, "OXOSCRSH", 8);
    Header->FormatVersion = 1;
    Header->HeaderSize = HEADER_SIZE;
    Header->MemorySize = MemorySize;
    const char *version = oxos_kernel_version();
    strlcpy(Header->KernelVersion, version ? version : "", sizeof(Header->KernelVersion));
    auto image = (const UCHAR *)0x80010000;
    const UCHAR *nt = image + *(const ULONG *)(image + 0x3C);
    Header->KernelTimeStamp = *(const ULONG *)(nt + 8);
    Header->KernelCheckSum = *(const ULONG *)(nt + 24 + 64);
}

// --- The crash path: the IDE channel, polled (interrupts are off)

constexpr USHORT FEATURES = 0x1F1, COUNT = 0x1F2, LBA0 = 0x1F3, LBA1 = 0x1F4, LBA2 = 0x1F5, DRIVE = 0x1F6, STATUS = 0x1F7, COMMAND = 0x1F7,
                 CONTROL = 0x3F6, BM_COMMAND = 0xFF60, BM_STATUS = 0xFF62, BM_PRDT = 0xFF64;
constexpr UCHAR BSY = 0x80, DRDY = 0x40, DF = 0x20, ERR = 0x01;

inline ULONGLONG ReadTsc() {
    ULONG low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return (ULONGLONG)high << 32 | low;
}

inline void Out8(USHORT Port, UCHAR Value) {
    __asm__ volatile("outb %0, %1" : : "a"(Value), "Nd"(Port));
}

inline void Out32(USHORT Port, ULONG Value) {
    __asm__ volatile("outl %0, %1" : : "a"(Value), "Nd"(Port));
}

inline UCHAR In8(USHORT Port) {
    UCHAR value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(Port));
    return value;
}

void Delay(ULONG Microseconds) {
    ULONGLONG end = ReadTsc() + (ULONGLONG)Microseconds * (CYCLES_PER_MS / 1000);
    while (ReadTsc() < end) {
    }
}

// Polls the alternate status until (status & Mask) == Want, the drive reports a fault, or Ms pass.
bool WaitStatus(UCHAR Mask, UCHAR Want, ULONG Ms) {
    ULONGLONG end = ReadTsc() + (ULONGLONG)Ms * CYCLES_PER_MS;
    for (;;) {
        UCHAR s = In8(CONTROL);
        if (!(s & BSY) && (s & (ERR | DF)))
            return false;
        if ((s & Mask) == Want)
            return true;
        if (ReadTsc() > end)
            return false;
    }
}

// SET FEATURES (transfer mode) as the kernel gives it at the cold boot.
void SetTransferMode(UCHAR Mode) {
    Out8(FEATURES, 0x03);
    Out8(COUNT, Mode);
    Out8(DRIVE, 0xE0);
    Out8(COMMAND, 0xEF);
    Delay(1);
    WaitStatus(BSY, 0, 5000);
}

// The kernel's transfer stopped and the channel reset (the drive may have been in the middle of a command), then the drive's transfer modes again (PIO 4,
// UDMA 2), and its interrupt line on, so the bus master's status shows when a transfer ends (the processor's interrupts stay off).
bool ResetChannel() {
    Out8(BM_COMMAND, 0);
    Out8(BM_STATUS, (UCHAR)(In8(BM_STATUS) | 0x06));
    Out8(CONTROL, 0x06); // SRST, nIEN
    Delay(10);
    Out8(CONTROL, 0x02); // nIEN
    Delay(2000);
    if (!WaitStatus(BSY, 0, 31000))
        return false;
    Out8(DRIVE, 0xE0);
    Delay(1);
    if (!WaitStatus(BSY | DRDY, DRDY, 5000))
        return false;
    SetTransferMode(0x0C);
    SetTransferMode(0x42);
    Out8(CONTROL, 0x00);
    return true;
}

// Count sectors (at most SECTORS_PER_COMMAND) from physical memory at Physical to the disk at Lba: WRITE DMA (EXT above 2^28), polled.
bool WriteSectors(ULONGLONG Lba, ULONG Count, ULONG Physical) {
    ULONG n = 0;
    for (ULONG bytes = Count * 512, address = Physical; bytes;) {
        ULONG piece = 0x10000 - (address & 0xFFFF); // never across a 64 KB boundary
        if (piece > bytes)
            piece = bytes;
        PrdTable[2 * n] = address;
        PrdTable[2 * n + 1] = piece & 0xFFFF; // 0x10000 is 0
        n++;
        address += piece;
        bytes -= piece;
    }
    PrdTable[2 * n - 1] |= 0x80000000UL;
    Out8(BM_COMMAND, 0);
    Out8(BM_STATUS, (UCHAR)(In8(BM_STATUS) | 0x06));
    Out32(BM_PRDT, (ULONG)MmGetPhysicalAddress(PrdTable));
    if (Lba + Count > 0x0FFFFFFF) {
        Out8(COUNT, (UCHAR)(Count >> 8));
        Out8(LBA0, (UCHAR)(Lba >> 24));
        Out8(LBA1, (UCHAR)(Lba >> 32));
        Out8(LBA2, (UCHAR)(Lba >> 40));
        Out8(COUNT, (UCHAR)Count);
        Out8(LBA0, (UCHAR)Lba);
        Out8(LBA1, (UCHAR)(Lba >> 8));
        Out8(LBA2, (UCHAR)(Lba >> 16));
        Out8(DRIVE, 0xE0);
        Out8(COMMAND, 0x35); // WRITE DMA EXT
    } else {
        Out8(COUNT, (UCHAR)Count); // 256 is 0
        Out8(LBA0, (UCHAR)Lba);
        Out8(LBA1, (UCHAR)(Lba >> 8));
        Out8(LBA2, (UCHAR)(Lba >> 16));
        Out8(DRIVE, (UCHAR)(0xE0 | ((Lba >> 24) & 0x0F)));
        Out8(COMMAND, 0xCA); // WRITE DMA
    }
    Delay(1);
    Out8(BM_COMMAND, 0x01); // start, memory to disk
    ULONGLONG end = ReadTsc() + 5000ULL * CYCLES_PER_MS;
    UCHAR bm;
    for (;;) {
        bm = In8(BM_STATUS);
        if ((bm & 0x06) || (!(bm & 0x01) && !(In8(CONTROL) & BSY)) || ReadTsc() > end)
            break;
    }
    Out8(BM_COMMAND, 0);
    if ((bm & 0x02) || !WaitStatus(BSY, 0, 5000) || (In8(STATUS) & (ERR | DF)))
        return false;
    Out8(BM_STATUS, (UCHAR)(In8(BM_STATUS) | 0x06));
    return true;
}

bool FlushCache(bool Lba48) {
    Out8(DRIVE, 0xE0);
    Out8(COMMAND, Lba48 ? 0xEA : 0xE7); // FLUSH CACHE (EXT)
    Delay(1);
    return WaitStatus(BSY, 0, 30000) && !(In8(STATUS) & (ERR | DF));
}

// "Saving Crash Dump : 45%" when the percentage changed, at most four times a second (and at 100).
void ShowProgress(ULONG Done, ULONG Total) {
    ULONG percent = (ULONG)((ULONGLONG)Done * 100 / Total);
    ULONGLONG now = ReadTsc();
    if (percent == LastPercent || (percent != 100 && LastPercent != ~0UL && now - LastProgressTsc < 250ULL * CYCLES_PER_MS))
        return;
    LastPercent = percent;
    LastProgressTsc = now;
    char line[32];
    snprintf(line, sizeof(line), "Saving Crash Dump : %02lu%%", percent); // two digits: the centred line keeps its place to 99%
    oxos_bug_check_status("DO NOT POWER OFF", line);
}

// The image's SizeOfImage from its PE header (0 when unreadable).
ULONG SizeOfPeImage(const OXOS_DEBUG_PORT &Port, ULONG Base) {
    if (!Port.IsAddressValid((PVOID)Base) || *(const USHORT *)Base != 0x5A4D)
        return 0;
    ULONG nt = Base + *(const ULONG *)(Base + 0x3C);
    return Port.IsAddressValid((PVOID)(nt + 80)) ? *(const ULONG *)(nt + 24 + 56) : 0;
}

void AddImage(const char *Name, ULONG Base, ULONG Size) {
    if (Header->ImageCount == MAX_IMAGES)
        return;
    IMAGE_RECORD &image = Header->Images[Header->ImageCount++];
    strlcpy(image.Name, Name, sizeof(image.Name));
    image.Base = Base;
    image.Size = Size;
}

// The header's fields at the crash: the bug check, the processor, the threads and the images.
void FillCrashFields(const OXOS_DEBUG_PORT &Port, ULONG Ebp, ULONG Esp, ULONG Eip) {
    Header->State = STATE_WRITING;
    Header->BugCheckCode = KiBugCheckData[0];
    memcpy(Header->BugCheckParameters, KiBugCheckData + 1, sizeof(Header->BugCheckParameters));
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    Header->CrashTimeLow = now.LowPart;
    Header->CrashTimeHigh = (ULONG)now.HighPart;
    if (Port.IsAddressValid((PVOID)0x10118)) { // the XBE header's certificate pointer, the title ID at its +8
        ULONG certificate = *(const ULONG *)0x10118;
        if (Port.IsAddressValid((PVOID)(certificate + 8)))
            Header->TitleId = *(const ULONG *)(certificate + 8);
    }
    ULONG length = XeImageFileName.Length < sizeof(Header->TitlePath) - 1 ? XeImageFileName.Length : sizeof(Header->TitlePath) - 1;
    if (XeImageFileName.Buffer)
        memcpy(Header->TitlePath, XeImageFileName.Buffer, length);
    __asm__ volatile("mov %%cr0, %0" : "=r"(Header->Cr0));
    __asm__ volatile("mov %%cr2, %0" : "=r"(Header->Cr2));
    __asm__ volatile("mov %%cr3, %0" : "=r"(Header->Cr3));
    __asm__ volatile("mov %%cr4, %0" : "=r"(Header->Cr4));
    Header->Irql = KeGetCurrentIrql();
    PVOID current = Port.CurrentThread();
    Header->CurrentThread = (ULONG)current;
    ULONG *c = Header->Context;
    if (HaveException) {
        const OXOS_TRAP_FRAME &f = Exception;
        Header->ContextKind = 1;
        ULONG regs[16] = {f.Eax, f.Ecx, f.Edx, f.Ebx, ExceptionFrame + (ULONG)sizeof(OXOS_TRAP_FRAME), f.Ebp, f.Esi, f.Edi, f.Eip, f.EFlags, f.SegCs, 0x10,
                          0x10, 0x10, 0x20, 0};
        memcpy(c, regs, sizeof(regs));
    } else {
        Header->ContextKind = 2;
        ULONG regs[16] = {0, 0, 0, 0, Esp, Ebp, 0, 0, Eip, 0x2, 0x08, 0x10, 0x10, 0x10, 0x20, 0};
        memcpy(c, regs, sizeof(regs));
    }
    PVOID threads[MAX_THREADS];
    ULONG count = Port.ListThreads(threads, MAX_THREADS);
    for (ULONG i = 0; i < count && i < MAX_THREADS; i++) {
        THREAD_RECORD &t = Header->Threads[Header->ThreadCount++];
        t.Thread = (ULONG)threads[i];
        Port.DescribeThread(threads[i], &t.State, &t.Priority);
        if (threads[i] == current)
            memcpy(t.Registers, c, sizeof(t.Registers));
        else
            Port.ReadThreadRegisters(threads[i], t.Registers);
    }
    AddImage("oxoskrnl", 0x80010000, SizeOfPeImage(Port, 0x80010000));
    if (Port.IsAddressValid((PVOID)0x1010C))
        AddImage("title", 0x10000, *(const ULONG *)0x1010C); // the XBE header's SizeOfImage
    OXOS_DEBUG_IMAGE images[MAX_IMAGES];
    ULONG loaded = Port.ListImages(images, MAX_IMAGES - 2);
    for (ULONG i = 0; i < loaded; i++)
        AddImage(images[i].Name ? images[i].Name : "?", (ULONG)images[i].Base, SizeOfPeImage(Port, (ULONG)images[i].Base));
}

} // namespace

bool Prepare(ULONG Kept) {
    Armed = false;
    MM_STATISTICS statistics = {};
    statistics.Length = sizeof(statistics);
    if (!NT_SUCCESS(MmQueryStatistics(&statistics)))
        return false;
    MemorySize = statistics.TotalPhysicalPages << 12;
    ULONGLONG fileBytes = HEADER_SIZE + (ULONGLONG)MemorySize;
    oxos_directory_create(FOLDER);
    ULONG state;
    ULONGLONG size;
    ReadState(state, size);
    if (state == STATE_COMPLETE) {
        KeepDump(Kept);
        ReadState(state, size);
    }
    bool made = false;
    if (!state || size != fileBytes) {
        oxos_file_delete(FILE_PATH);
        NTSTATUS status = CreateReserved(fileBytes);
        if (!NT_SUCCESS(status)) {
            oxos_log("Crash dumps off: the reserved file (%lu MB) could not be made: %#lx", (ULONG)(fileBytes >> 20), (unsigned long)status);
            ShowToast("Crash Dump Disabled - Disk Full!");
            return false;
        }
        made = true;
    }
    NTSTATUS status = MapFile();
    if (status == STATUS_BUFFER_TOO_SMALL && !made) { // in too many pieces: made again once
        oxos_file_delete(FILE_PATH);
        status = CreateReserved(fileBytes);
        made = true;
        if (NT_SUCCESS(status))
            status = MapFile();
    }
    ULONGLONG mapped = 0;
    for (ULONG i = 0; NT_SUCCESS(status) && i < RunCount; i++)
        mapped += Runs[i].Sectors;
    if (!NT_SUCCESS(status) || mapped * 512 < fileBytes) {
        oxos_log("Crash dumps off: the reserved file's place on the disk: %#lx (%lu runs)", (unsigned long)status, RunCount);
        ShowToast("Crash Dump Disabled - Disk Full!");
        return false;
    }
    // System memory, not contiguous, as spec/oxos_internal/34 §8.2 asks of what an extension keeps while a title runs: a title's contiguous claim may
    // move these pages, so the writer reads their physical addresses at the crash (the only time the bus master reads them), a page at a time
    Header = (HEADER *)MmAllocateSystemMemory(HEADER_SIZE + 0x1000, PAGE_READWRITE);
    if (!Header) {
        oxos_log("Crash dumps off: no memory for the writer.");
        return false;
    }
    PrdTable = (ULONG *)((UCHAR *)Header + HEADER_SIZE);
    FillFixedFields();
    if (made || state != STATE_RESERVED)
        WriteState(STATE_RESERVED);
    Armed = true;
    oxos_log("Crash dumps on: %lu MB reserved in %lu run(s).", (ULONG)(fileBytes >> 20), RunCount);
    return true;
}

void Release() {
    if (Header)
        MmFreeSystemMemory(Header, HEADER_SIZE + 0x1000);
    Header = nullptr;
    PrdTable = nullptr;
    Armed = false;
}

void RememberException(const OXOS_TRAP_FRAME *Frame) {
    Exception = *Frame;
    ExceptionFrame = (ULONG)Frame;
    HaveException = true;
}

void RememberBugCheck(ULONG Code) {
    if (Code != 0x1E) // an exception's frame belongs only to bug check 0x1E; the code and parameters are read from KiBugCheckData at the crash
        HaveException = false;
}

void AnnounceDump() {
    if (!Armed)
        return;
    Announced = true;
    oxos_bug_check_status("DO NOT POWER OFF", "Saving Crash Dump : 00%"); // before the screen is up: the lines it comes up with
}

void WriteAtCrash(const OXOS_DEBUG_PORT &Port) {
    if (!Announced || Written)
        return;
    Written = true;
    LastPercent = ~0UL;
    ULONG total = HEADER_SECTORS + MemorySize / 512;
    ShowProgress(0, total);
    auto frame = (const ULONG *)__builtin_frame_address(0); // the caller's context as at its call: its ebp, esp past the call, the return address
    FillCrashFields(Port, frame[0], (ULONG)frame + 8, (ULONG)__builtin_return_address(0));
    __asm__ volatile("wbinvd" : : : "memory"); // the header and everything the processor holds in its caches, in memory for the bus master
    bool ok = ResetChannel();
    bool lba48 = false;
    ULONG index = 0;
    for (ULONG r = 0; ok && r < RunCount && index < total; r++) {
        for (ULONG done = 0; ok && done < Runs[r].Sectors && index < total;) {
            ULONG count = Runs[r].Sectors - done;
            if (count > SECTORS_PER_COMMAND)
                count = SECTORS_PER_COMMAND;
            if (count > total - index)
                count = total - index;
            ULONG source = (index - HEADER_SECTORS) * 512; // memory: from its physical address 0
            if (index < HEADER_SECTORS) { // the header: a page at a time (its pages are not contiguous)
                ULONG left = 8 - index % 8;
                count = count > left ? left : count;
                source = (ULONG)MmGetPhysicalAddress((UCHAR *)Header + index * 512);
            }
            ULONGLONG lba = Runs[r].FirstSector + done;
            lba48 |= lba + count > 0x0FFFFFFF;
            ok = WriteSectors(lba, count, source);
            done += count;
            index += count;
            ShowProgress(index, total);
        }
    }
    if (ok) { // the header's first sector again, now COMPLETE
        Header->State = STATE_COMPLETE;
        __asm__ volatile("wbinvd" : : : "memory");
        ok = WriteSectors(Runs[0].FirstSector, 1, (ULONG)MmGetPhysicalAddress(Header)) && FlushCache(lba48 || Runs[0].FirstSector > 0x0FFFFFFF);
    }
    // 45 characters at most (a line); no log line: the log may go to a file
    oxos_bug_check_status("SAFE TO POWER OFF", ok ? "Crash dump saved - please submit GitHub Issue" : "Crash dump failed - Take a photo instead");
}

} // namespace crash_dump
