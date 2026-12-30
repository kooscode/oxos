// DVD-video test title (XODK): reads the disc in the drive as a DVD player does, and records whether the kernel modules, UDF among them, are mapped and what
// memory is free before and after (spec/oxos_internal/43 §3). It runs three times, starting itself again through quick reboots: at the cold boot, after a
// quick reboot, and after one with the kernel modules' cache file deleted. The runs' results travel in the launch data page and end up in XkDvdVideoTest for
// tests/dvd_video_test.py (found in RAM by its signature). With a game disc in the drive the same reads must leave the modules unmapped.
#include <oxos_kernel.h>

#include <cstring>

namespace {
constexpr unsigned int RUNS = 3;                    // the title's launches
constexpr unsigned int MODULES_BASE = 0xB0000000;   // where the kernel maps its modules
constexpr unsigned int DIRECT3D_BLOCK = 0x2000000;  // the contiguous block an XDK title's Direct3D takes at the top of memory
constexpr unsigned int LAUNCH_MAGIC = 0x4F454456;   // in the launch data: this title's own launch
constexpr unsigned int STACK_MARK = 0xA5A5A5A5;     // what an untouched part of the first open's stack holds
constexpr unsigned int STACK_BYTES = 0x3000;        // that thread's kernel stack: the size the kernel gives by default
constexpr unsigned int LOOKUP_PAGES = 14;           // free pages left for the status lookup: one copy of the modules fits, two do not
constexpr unsigned int LARGE_BLOCK_MARGIN = 64;     // pages the large block leaves for the single ones after it
constexpr NTSTATUS RARE_STATUS = static_cast<NTSTATUS>(0xC000000A); // only the modules' full table knows its error
constexpr auto FS_ATTRIBUTE_INFORMATION = static_cast<FS_INFORMATION_CLASS>(5); // the file system's name
constexpr char LAUNCH_PATH[] = "\\Device\\Harddisk0\\Partition1\\dvd_video_test;default.xbe";
constexpr char CACHE_FILE[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_kernel.cache";

// One run's results. The layout is fixed (the test reads it).
struct RUN {
    unsigned int MappedAtStart; // the kernel modules are mapped as the title starts
    unsigned int FreeAtStart;   // free pages then
    unsigned int OpenStatus;    // the first open of a file on the disc
    unsigned int StackUsed;     // bytes of kernel stack the first open and its mount took
    unsigned int MappedAfter;   // the kernel modules are mapped once the disc is
    unsigned int FreeAfter;     // free pages then
    char FileSystem[8];         // the volume's file system name
    unsigned int VideoBytes, VideoSum; // VTS_01_1.VOB, read whole
    unsigned int BlockEnd;             // the physical end of a 32 MB contiguous block taken with the disc mounted, 0 without one
    unsigned int InfoSum;              // VIDEO_TS.IFO, read with that block taken
    unsigned int RemountSum;           // and again after a dismount
    unsigned int LowMemoryPages;       // free pages left for a status lookup that maps the modules (0: not done, they are mapped already)
    unsigned int LowMemoryError;       // its answer
};
} // namespace

// The results, for tests/dvd_video_test.py. The layout is fixed (the test reads it).
volatile struct {
    char Magic[8];              // "XKDVDVID"
    unsigned int Version, Self; // 1; the block's own address (0 in copies of the image)
    unsigned int Done;          // 1 when every run is in
    RUN Runs[RUNS];
} XkDvdVideoTest = {{'X', 'K', 'D', 'V', 'D', 'V', 'I', 'D'}, 1};

namespace {

// What the launch data page carries from one run to the next.
struct LAUNCH_STATE {
    unsigned int Magic; // LAUNCH_MAGIC
    unsigned int Next;  // the run that starts now
    RUN Runs[RUNS];
};

alignas(4096) unsigned char Buffer[0x50000]; // a file read whole

unsigned int FreePages() {
    MM_STATISTICS s{};
    s.Length = sizeof(s);
    MmQueryStatistics(&s);
    return s.AvailablePages;
}

unsigned int ModulesMapped() {
    return MmIsAddressValid(reinterpret_cast<PVOID>(MODULES_BASE));
}

NTSTATUS OpenFile(const char *path, HANDLE *file) {
    ANSI_STRING name;
    RtlInitAnsiString(&name, path);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    return NtOpenFile(file, GENERIC_READ | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
}

// The file's bytes added up (each sum times 31 plus the next byte, as tests/mkxiso.py's checksum), 0 when it cannot be read; its size in *bytes.
unsigned int SumFile(const char *path, unsigned int *bytes = nullptr) {
    HANDLE file;
    if (!NT_SUCCESS(OpenFile(path, &file)))
        return 0;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = 0;
    unsigned int sum = 0, got = NT_SUCCESS(NtReadFile(file, nullptr, nullptr, nullptr, &iosb, Buffer, sizeof(Buffer), &at)) ? iosb.Information : 0;
    NtClose(file);
    for (unsigned int i = 0; i < got; i++)
        sum = sum * 31 + Buffer[i];
    if (bytes)
        *bytes = got;
    return sum;
}

// The disc's first open, on a thread of its own with a stack of the default size, whose untouched part shows how much of it the mount took.
void NTAPI OpenDisc(PVOID context, PVOID) {
    auto run = static_cast<RUN *>(context);
    unsigned int here;
    __asm__ volatile("movl %%esp, %0" : "=r"(here));
    unsigned int limit = here & ~0xFFFu;
    while (MmIsAddressValid(reinterpret_cast<PVOID>(limit - 4096)))
        limit -= 4096;
    for (auto p = reinterpret_cast<volatile unsigned int *>(limit); reinterpret_cast<unsigned int>(p) < here - 64; p++)
        *p = STACK_MARK;
    HANDLE file;
    run->OpenStatus = OpenFile("\\Device\\CdRom0\\VIDEO_TS\\VIDEO_TS.IFO", &file);
    auto lowest = reinterpret_cast<volatile unsigned int *>(limit);
    while (*lowest == STACK_MARK)
        lowest++;
    run->StackUsed = limit + STACK_BYTES - reinterpret_cast<unsigned int>(lowest);
    if (NT_SUCCESS(static_cast<NTSTATUS>(run->OpenStatus))) {
        unsigned char attributes[32];
        IO_STATUS_BLOCK iosb;
        if (NT_SUCCESS(NtQueryVolumeInformationFile(file, &iosb, attributes, sizeof(attributes), FS_ATTRIBUTE_INFORMATION)))
            std::memcpy(run->FileSystem, attributes + 12, 4);
        NtClose(file);
    }
    PsTerminateSystemThread(0);
}

// A status only the kernel modules know, asked with LOOKUP_PAGES pages free. The memory is given back afterwards.
void LookUpStatusInLowMemory(RUN *run) {
    static PVOID pages[LARGE_BLOCK_MARGIN];
    unsigned int count = 0;
    PVOID block = MmAllocateSystemMemory((FreePages() - LARGE_BLOCK_MARGIN) * 4096, PAGE_READWRITE);
    while (FreePages() > LOOKUP_PAGES && count < LARGE_BLOCK_MARGIN && (pages[count] = MmAllocateSystemMemory(4096, PAGE_READWRITE)))
        count++;
    run->LowMemoryPages = FreePages();
    run->LowMemoryError = RtlNtStatusToDosError(RARE_STATUS);
    while (count)
        MmFreeSystemMemory(pages[--count], 4096);
    if (block)
        MmFreeSystemMemory(block, 0);
}

void TestDisc(RUN *run) {
    run->MappedAtStart = ModulesMapped();
    run->FreeAtStart = FreePages();
    HANDLE thread;
    if (NT_SUCCESS(PsCreateSystemThreadEx(&thread, 0, STACK_BYTES, 0, nullptr, run, nullptr, FALSE, FALSE, OpenDisc))) {
        NtWaitForSingleObject(thread, FALSE, nullptr);
        NtClose(thread);
    }
    LARGE_INTEGER moment;
    moment.QuadPart = -100 * 10000; // 100 ms: the kernel frees the ended thread's stack
    KeDelayExecutionThread(KernelMode, FALSE, &moment);
    run->MappedAfter = ModulesMapped();
    run->FreeAfter = FreePages();
    run->VideoSum = SumFile("\\Device\\CdRom0\\VIDEO_TS\\VTS_01_1.VOB", &run->VideoBytes);
    PVOID block = MmAllocateContiguousMemoryEx(DIRECT3D_BLOCK, 0, 0x7FFFFFF, 0x1000, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (block)
        run->BlockEnd = static_cast<unsigned int>(MmGetPhysicalAddress(block)) + DIRECT3D_BLOCK;
    run->InfoSum = SumFile("\\Device\\CdRom0\\VIDEO_TS\\VIDEO_TS.IFO");
    if (block)
        MmFreeContiguousMemory(block);
    ANSI_STRING drive;
    RtlInitAnsiString(&drive, "\\Device\\CdRom0");
    IoDismountVolumeByName(&drive);
    run->RemountSum = SumFile("\\Device\\CdRom0\\VIDEO_TS\\VIDEO_TS.IFO");
    if (!ModulesMapped())
        LookUpStatusInLowMemory(run);
}

// Starts this title again with state, through a quick reboot.
[[noreturn]] void StartNextRun(const LAUNCH_STATE &state) {
    auto page = static_cast<PLAUNCH_DATA_PAGE>(LaunchDataPage);
    if (!page) {
        page = static_cast<PLAUNCH_DATA_PAGE>(MmAllocateContiguousMemory(4096));
        MmPersistContiguousMemory(page, 4096, TRUE);
    }
    std::memset(page, 0, 4096);
    page->LaunchDataType = LAUNCH_DATA_TITLE;
    std::memcpy(page->LaunchPath, LAUNCH_PATH, sizeof(LAUNCH_PATH));
    std::memcpy(page->LaunchData, &state, sizeof(state));
    LaunchDataPage = page;
    HalReturnToFirmware(HalQuickRebootRoutine);
    for (;;) {
        // the reboot takes over
    }
}

} // namespace

int main() {
    static LAUNCH_STATE state;
    auto page = static_cast<PLAUNCH_DATA_PAGE>(LaunchDataPage);
    if (page && reinterpret_cast<LAUNCH_STATE *>(page->LaunchData)->Magic == LAUNCH_MAGIC)
        std::memcpy(&state, page->LaunchData, sizeof(state));
    state.Magic = LAUNCH_MAGIC;
    if (state.Next >= RUNS)
        state.Next = 0;
    TestDisc(&state.Runs[state.Next++]);
    if (state.Next == RUNS - 1) { // the last run is without the kernel modules' cache
        ANSI_STRING name;
        RtlInitAnsiString(&name, CACHE_FILE);
        OBJECT_ATTRIBUTES attributes;
        InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
        NtDeleteFile(&attributes);
    }
    if (state.Next < RUNS)
        StartNextRun(state);
    XkDvdVideoTest.Self = reinterpret_cast<unsigned int>(&XkDvdVideoTest);
    std::memcpy(const_cast<RUN *>(XkDvdVideoTest.Runs), state.Runs, sizeof(state.Runs));
    XkDvdVideoTest.Done = 1;
    for (;;) {
        LARGE_INTEGER second;
        second.QuadPart = -10000000;
        KeDelayExecutionThread(KernelMode, FALSE, &second);
    }
}
