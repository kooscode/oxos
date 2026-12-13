// The Boot Manager's UDMA tab (udma_tab.hpp, spec/oxos_internal/57 §10): the tests, their results and the setting.
#include "udma_tab.hpp"

#include <disk_udma/disk_udma.h>
#include <oxos_kernel.h>
#include <xodk/runtime/files/ini.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace boot_manager::udma {

namespace {

namespace ini = xodk::runtime::files::ini;
using namespace oxos::disk_udma;

constexpr char SETTINGS_INI[] = "C:\\OXOS\\oxos_settings.ini";
constexpr char RESULTS_INI[] = "C:\\OXOS\\cache\\oxos_udma_tests.ini";
constexpr char MARKER_FILE[] = "C:\\OXOS\\cache\\oxos_udma_test_running.txt";
constexpr char MARKER_DEVICE_PATH[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_udma_test_running.txt";
constexpr char TEST_FILE_DEVICE_PATH[] = "\\Device\\Harddisk0\\Partition1\\oxos_udma_test.bin"; // E:\oxos_udma_test.bin
constexpr char COMPATIBILITY_SECTION[] = "compatibility";
constexpr char MASTER_UDMA[] = "master_udma";
constexpr char DISK_SECTION[] = "disk";
constexpr int CHECK_READS = 3;       // the check reads per mode
constexpr int CHECK_TRIES = 3;       // the checks made again while the disk changes under them
constexpr int FILE_READS = 2;        // the test file's reads per mode
constexpr ULONG FILE_MEGABYTES = 128; // the test file
constexpr ULONG BLOCK_BYTES = 1 << 20;
constexpr ULONG NO_INTERMEDIATE_BUFFERING = 0x08, SEQUENTIAL_ONLY = 0x04, WRITE_THROUGH = 0x02; // NtCreateFile options

std::mutex lock;   // guards status and busy
Status status;     // what GetStatus returns
bool busy = false; // a test thread runs
alignas(4096) ULONG Block[BLOCK_BYTES / 4]; // one megabyte of the test file, page-aligned for unbuffered transfers

// --- The status, as the screen reads it

void SetStep(const std::string &step, float progress)
{
    std::lock_guard<std::mutex> guard(lock);
    status.step = step;
    status.progress = progress;
}

// --- The results file and the marker

std::string SectionOf(uint32_t mode)
{
    return "udma_" + std::to_string(mode);
}

std::string FormatTenths(uint32_t tenths)
{
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

uint32_t ParseTenths(const std::string &text)
{
    return static_cast<uint32_t>(std::max(0.0, std::strtod(text.c_str(), nullptr)) * 10 + 0.5);
}

// The results kept for the disk named Model and Serial (all NOT_TESTED for another disk, or none).
void LoadResults(const char *model, const char *serial, MODE_RESULTS &results)
{
    for (MODE_RESULT &result : results)
        result = MODE_RESULT{};
    ini::Document document;
    if (ini::Document::LoadFile(RESULTS_INI, &document) != ini::Result::SUCCESS)
        return;
    if (document.GetStringValue(DISK_SECTION, "model", "") != model || document.GetStringValue(DISK_SECTION, "serial", "") != serial)
        return;
    for (uint32_t mode = FIRST_MODE; mode <= LAST_MODE; mode++) {
        std::string section = SectionOf(mode);
        MODE_RESULT &result = results[mode];
        result.Status = StatusFromName(document.GetStringValue(section, "status", "").c_str());
        result.CheckTenths = ParseTenths(document.GetStringValue(section, "check_mb_s", "0"));
        result.WriteTenths = ParseTenths(document.GetStringValue(section, "write_mb_s", "0"));
        result.ReadTenths = ParseTenths(document.GetStringValue(section, "read_mb_s", "0"));
    }
}

// The results for the disk named Model and Serial, replacing another disk's.
bool SaveResults(const char *model, const char *serial, const MODE_RESULTS &results)
{
    ini::Document document;
    ini::Result loaded = ini::Document::LoadFile(RESULTS_INI, &document);
    if (loaded != ini::Result::SUCCESS && loaded != ini::Result::FILE_NOT_FOUND)
        return false;
    bool sameDisk = document.GetStringValue(DISK_SECTION, "model", "") == model && document.GetStringValue(DISK_SECTION, "serial", "") == serial;
    if (!sameDisk)
        document = ini::Document{};
    if (document.SetValue(DISK_SECTION, "model", model) != ini::Result::SUCCESS || document.SetValue(DISK_SECTION, "serial", serial) != ini::Result::SUCCESS)
        return false;
    for (uint32_t mode = FIRST_MODE; mode <= LAST_MODE; mode++) {
        const MODE_RESULT &result = results[mode];
        std::string section = SectionOf(mode);
        if (result.Status == MODE_STATUS::NOT_TESTED) {
            static_cast<void>(document.RemoveSection(section));
            continue;
        }
        static_cast<void>(document.SetValue(section, "status", StatusName(result.Status)));
        static_cast<void>(document.SetValue(section, "check_mb_s", FormatTenths(result.CheckTenths)));
        static_cast<void>(document.SetValue(section, "write_mb_s", FormatTenths(result.WriteTenths)));
        static_cast<void>(document.SetValue(section, "read_mb_s", FormatTenths(result.ReadTenths)));
    }
    return document.SaveFile(RESULTS_INI) == ini::Result::SUCCESS;
}

// Opens Path for writing (created anew) or reading, with Options added.
NTSTATUS OpenDeviceFile(const char *path, bool write, ULONG options, HANDLE *handle)
{
    ANSI_STRING name;
    RtlInitAnsiString(&name, path);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    return NtCreateFile(handle, (write ? GENERIC_WRITE : GENERIC_READ) | SYNCHRONIZE, &attributes, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL, 0,
                        write ? FILE_OVERWRITE_IF : FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | options);
}

void DeleteDeviceFile(const char *path)
{
    ANSI_STRING name;
    RtlInitAnsiString(&name, path);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    static_cast<void>(NtDeleteFile(&attributes));
}

// The marker for mode, written through to the disk and flushed before the mode's test starts: if the console stops during the test, it is still there.
// Mode 0 clears it the same way once the test ended: a delete could still be in the file cache when the console is turned off, and the next start would
// then take a finished test for a frozen one.
bool WriteMarker(uint32_t mode)
{
    HANDLE handle;
    if (!NT_SUCCESS(OpenDeviceFile(MARKER_DEVICE_PATH, true, WRITE_THROUGH, &handle)))
        return false;
    char text[8];
    int length = std::snprintf(text, sizeof(text), "%lu\r\n", static_cast<unsigned long>(mode));
    IO_STATUS_BLOCK iosb;
    NTSTATUS written = NtWriteFile(handle, nullptr, nullptr, nullptr, &iosb, text, static_cast<ULONG>(length), nullptr);
    NTSTATUS flushed = NtFlushBuffersFile(handle, &iosb);
    NtClose(handle);
    return NT_SUCCESS(written) && NT_SUCCESS(flushed);
}

// The mode a marker names, 0 when there is none.
uint32_t ReadMarker()
{
    FILE *file = std::fopen(MARKER_FILE, "rb");
    if (!file)
        return 0;
    char text[8] = {};
    size_t got = std::fread(text, 1, sizeof(text) - 1, file);
    std::fclose(file);
    unsigned long mode = got ? std::strtoul(text, nullptr, 10) : 0;
    return mode >= FIRST_MODE && mode <= LAST_MODE ? static_cast<uint32_t>(mode) : 0;
}

// --- The setting

uint32_t ReadSetting()
{
    ini::Document settings;
    if (ini::Document::LoadFile(SETTINGS_INI, &settings) != ini::Result::SUCCESS)
        return STOCK_MODE;
    unsigned long mode = std::strtoul(settings.GetStringValue(COMPATIBILITY_SECTION, MASTER_UDMA, "2").c_str(), nullptr, 10);
    return mode >= FIRST_MODE && mode <= LAST_MODE ? static_cast<uint32_t>(mode) : STOCK_MODE;
}

// --- The test file: 128 MB on E:, each word different so a block from the wrong place shows

void FillBlock(ULONG index)
{
    for (ULONG i = 0; i < BLOCK_BYTES / 4; i++)
        Block[i] = (index * (BLOCK_BYTES / 4) + i) ^ 0xA55A5AA5u;
}

bool BlockMatches(ULONG index)
{
    for (ULONG i = 0; i < BLOCK_BYTES / 4; i++) {
        if (Block[i] != ((index * (BLOCK_BYTES / 4) + i) ^ 0xA55A5AA5u))
            return false;
    }
    return true;
}

uint64_t MicrosecondsSince(LARGE_INTEGER start)
{
    uint64_t ticks = static_cast<uint64_t>(KeQueryPerformanceCounter().QuadPart - start.QuadPart);
    return ticks * 1000000 / static_cast<uint64_t>(KeQueryPerformanceFrequency().QuadPart);
}

// The file written (and flushed); the microseconds in *Microseconds. False on a write failure (*Full: the drive is full).
bool WriteTestFile(uint32_t mode, uint64_t *microseconds, bool *full)
{
    *full = false;
    HANDLE handle;
    if (!NT_SUCCESS(OpenDeviceFile(TEST_FILE_DEVICE_PATH, true, NO_INTERMEDIATE_BUFFERING | SEQUENTIAL_ONLY, &handle)))
        return false;
    *microseconds = 0;
    IO_STATUS_BLOCK iosb;
    NTSTATUS result = 0;
    for (ULONG index = 0; index < FILE_MEGABYTES && NT_SUCCESS(result); index++) {
        if (index % 8 == 0)
            SetStep("UDMA " + std::to_string(mode) + ": WRITING " + std::to_string(FILE_MEGABYTES) + " MB",
                    0.2f + 0.25f * static_cast<float>(index) / FILE_MEGABYTES);
        FillBlock(index);
        LARGE_INTEGER start = KeQueryPerformanceCounter();
        result = NtWriteFile(handle, nullptr, nullptr, nullptr, &iosb, Block, BLOCK_BYTES, nullptr);
        *microseconds += MicrosecondsSince(start);
    }
    LARGE_INTEGER start = KeQueryPerformanceCounter();
    NTSTATUS flushed = NtFlushBuffersFile(handle, &iosb);
    *microseconds += MicrosecondsSince(start);
    NtClose(handle);
    *full = result == static_cast<NTSTATUS>(0xC000007F); // STATUS_DISK_FULL
    return NT_SUCCESS(result) && NT_SUCCESS(flushed);
}

// The file read back (read Pass of FILE_READS); the microseconds in *Microseconds. False on a read failure or a block that came back different.
bool ReadTestFile(uint32_t mode, int pass, uint64_t *microseconds)
{
    HANDLE handle;
    if (!NT_SUCCESS(OpenDeviceFile(TEST_FILE_DEVICE_PATH, false, NO_INTERMEDIATE_BUFFERING | SEQUENTIAL_ONLY, &handle)))
        return false;
    *microseconds = 0;
    IO_STATUS_BLOCK iosb;
    bool same = true;
    for (ULONG index = 0; index < FILE_MEGABYTES && same; index++) {
        if (index % 8 == 0)
            SetStep("UDMA " + std::to_string(mode) + ": READING " + std::to_string(pass + 1) + " OF " + std::to_string(FILE_READS),
                    0.45f + 0.25f * (static_cast<float>(pass) + static_cast<float>(index) / FILE_MEGABYTES));
        std::memset(Block, 0, BLOCK_BYTES);
        LARGE_INTEGER start = KeQueryPerformanceCounter();
        NTSTATUS result = NtReadFile(handle, nullptr, nullptr, nullptr, &iosb, Block, BLOCK_BYTES, nullptr);
        *microseconds += MicrosecondsSince(start);
        same = NT_SUCCESS(result) && BlockMatches(index);
    }
    NtClose(handle);
    return same;
}

// --- The mode the disk runs at

// The mode the disk runs at, from the controller's timing byte (the disk's own IDENTIFY word 88 tells 5 from 6, which share 0xC6); 0xFF for none known.
uint32_t RunningMode(const DISK_IDENTITY &identity)
{
    switch (ReadControllerTiming()) {
    case 0xC0:
        return STOCK_MODE;
    case 0xC4:
        return 3;
    case 0xC5:
        return 4;
    case 0xC6:
        return identity.SelectedMode == 6 ? 6 : 5;
    default:
        break;
    }
    return identity.SelectedMode;
}

// --- One mode's test

// What the mode's test found, and the rates. The check reads are compared with a read at UDMA 2 just before the switch, and that one with a read at
// UDMA 2 just after it: when those two differ, the disk changed under the test (the file system's own writes: the test file of the mode before changes
// the allocation data in the first 8 MB), and the check is made again, up to CHECK_TRIES times. A mode the disk does not list is tried too: refused, it
// is not offered. False when the test could not go on (*Message says why).
bool TestMode(uint32_t mode, const CHECK_MEMORY &memory, MODE_RUN *run, std::string *message)
{
    *run = MODE_RUN{};
    DISK_IDENTITY identity;
    bool listed = ReadDiskIdentity(&identity) && (identity.OfferedModes & (1u << mode));
    run->Offered = true;
    bool steady = false;
    for (int attempt = 0; attempt < CHECK_TRIES && !steady; attempt++) {
        CHECK_READ before, after;
        SetStep("UDMA " + std::to_string(mode) + ": READING AT UDMA 2", 0);
        if (SwitchUdmaMode(STOCK_MODE) != SWITCH_RESULT::SWITCHED || !ReadCheckBytes(memory, &before)) {
            *message = "The check read failed at UDMA 2";
            return false;
        }
        SetStep("UDMA " + std::to_string(mode) + ": SWITCHING", 0.02f);
        SWITCH_RESULT switched = SwitchUdmaMode(mode, true);
        if (switched != SWITCH_RESULT::SWITCHED) {
            run->Offered = listed || switched != SWITCH_RESULT::NOT_TAKEN; // an unlisted mode the disk refuses is not offered
            return true;
        }
        run->Switched = true;
        bool same = true, failed = false;
        run->CheckTenths = UINT32_MAX;
        for (int pass = 0; pass < CHECK_READS && same && !failed; pass++) {
            SetStep("UDMA " + std::to_string(mode) + ": CHECK READ " + std::to_string(pass + 1) + " OF " + std::to_string(CHECK_READS),
                    0.2f * static_cast<float>(pass) / CHECK_READS);
            CHECK_READ read;
            failed = !ReadCheckBytes(memory, &read);
            if (!failed) {
                same = std::memcmp(read.Digest, before.Digest, sizeof(read.Digest)) == 0;
                run->CheckTenths = std::min(run->CheckTenths, RateTenths(CHECK_BYTES, read.Microseconds));
            }
        }
        static_cast<void>(SwitchUdmaMode(STOCK_MODE));
        if (failed) { // a transfer that stalled or reported an error: the mode fails, whatever the disk did
            run->CheckTenths = 0;
            return true;
        }
        if (!ReadCheckBytes(memory, &after)) {
            *message = "The check read failed at UDMA 2";
            return false;
        }
        steady = std::memcmp(before.Digest, after.Digest, sizeof(before.Digest)) == 0;
        run->ChecksSame = same;
    }
    if (!steady) {
        *message = "The disk kept changing during the test";
        return false;
    }
    if (!run->ChecksSame) {
        run->CheckTenths = 0;
        return true;
    }
    if (SwitchUdmaMode(mode, true) != SWITCH_RESULT::SWITCHED) {
        run->Switched = false;
        return true;
    }
    uint64_t writeMicroseconds;
    bool full;
    run->FileSame = WriteTestFile(mode, &writeMicroseconds, &full);
    if (full) {
        *message = "E: needs " + std::to_string(FILE_MEGABYTES) + " MB free for the test";
        return false;
    }
    uint64_t bytes = static_cast<uint64_t>(FILE_MEGABYTES) * BLOCK_BYTES;
    run->WriteTenths = RateTenths(bytes, static_cast<uint32_t>(writeMicroseconds));
    run->ReadTenths = UINT32_MAX;
    for (int pass = 0; pass < FILE_READS && run->FileSame; pass++) {
        uint64_t readMicroseconds;
        run->FileSame = ReadTestFile(mode, pass, &readMicroseconds);
        run->ReadTenths = std::min(run->ReadTenths, RateTenths(bytes, static_cast<uint32_t>(readMicroseconds)));
    }
    if (!run->FileSame)
        run->ReadTenths = 0;
    return true;
}

// What a mode's result is called in the message after the tests.
const char *DescribeStatus(MODE_STATUS status)
{
    switch (status) {
    case MODE_STATUS::PASSED:
        return "PASSED";
    case MODE_STATUS::SLOWER:
        return "SLOWER";
    case MODE_STATUS::FAILED:
        return "FAILED";
    case MODE_STATUS::NOT_OFFERED:
        return "NOT OFFERED";
    case MODE_STATUS::FROZE:
        return "FROZE";
    case MODE_STATUS::NOT_TESTED:
        break;
    }
    return "NOT TESTED";
}

// The message after the tests, one line: the modes tested by outcome ("PASSED: 2, 3, 5   SLOWER: 4").
std::string Summarize(const std::vector<uint32_t> &tested, const MODE_RESULTS &results)
{
    std::string summary;
    for (MODE_STATUS status : {MODE_STATUS::PASSED, MODE_STATUS::SLOWER, MODE_STATUS::FAILED, MODE_STATUS::NOT_OFFERED}) {
        std::string modes;
        for (uint32_t mode : tested) {
            if (results[mode].Status == status)
                modes += (modes.empty() ? "" : ", ") + std::to_string(mode);
        }
        if (!modes.empty())
            summary += (summary.empty() ? "" : "   ") + std::string(DescribeStatus(status)) + ": " + modes;
    }
    return summary;
}


// The test thread: each mode in turn, the disk at UDMA 2 between them and at the mode it ran at before when they end.
void RunTests(std::vector<uint32_t> modes)
{
    DISK_IDENTITY identity;
    CHECK_MEMORY memory{};
    std::string failure;
    std::vector<uint32_t> tested;
    bool saved = true;
    if (!ReadDiskIdentity(&identity))
        failure = "The disk didn't answer";
    else if (!AllocateCheckMemory(&memory))
        failure = "Not enough memory for the test";
    uint32_t before = failure.empty() ? RunningMode(identity) : 0xFF;
    MODE_RESULTS results{};
    {
        std::lock_guard<std::mutex> guard(lock);
        std::copy(std::begin(status.results), std::end(status.results), std::begin(results));
    }
    for (uint32_t mode : modes) {
        if (!failure.empty())
            break;
        {
            std::lock_guard<std::mutex> guard(lock);
            status.testMode = mode;
        }
        if (!WriteMarker(mode)) {
            failure = "Couldn't write to C:\\OXOS\\cache";
            break;
        }
        MODE_RUN run;
        std::string message;
        bool went = TestMode(mode, memory, &run, &message);
        // Back to UDMA 2 before anything is written: the mode under test may be the one that fails.
        static_cast<void>(SwitchUdmaMode(STOCK_MODE));
        DeleteDeviceFile(TEST_FILE_DEVICE_PATH);
        static_cast<void>(WriteMarker(0));
        if (!went) {
            failure = message;
            break;
        }
        MODE_RESULT &result = results[mode];
        result.Status = JudgeRun(mode, run, results);
        result.CheckTenths = run.CheckTenths;
        result.WriteTenths = run.WriteTenths;
        result.ReadTenths = run.ReadTenths;
        saved = SaveResults(identity.Model, identity.Serial, results) && saved;
        tested.push_back(mode);
        std::lock_guard<std::mutex> guard(lock);
        std::copy(std::begin(results), std::end(results), std::begin(status.results));
    }
    if (before > STOCK_MODE && before <= HIGHEST_MODE)
        static_cast<void>(SwitchUdmaMode(before));
    FreeCheckMemory(&memory);
    std::lock_guard<std::mutex> guard(lock);
    status.test = failure.empty() ? TestStage::DONE : TestStage::FAILED;
    status.message = failure.empty() ? Summarize(tested, results) : failure;
    status.notSaved = !saved;
    status.step.clear();
    status.progress = -1;
    busy = false;
}

} // namespace

void Refresh()
{
    DISK_IDENTITY identity{};
    bool known = ReadDiskIdentity(&identity);
    MODE_RESULTS results{};
    uint32_t froze = 0;
    if (known) {
        LoadResults(identity.Model, identity.Serial, results);
        froze = ReadMarker();
        if (froze) {
            results[froze] = MODE_RESULT{MODE_STATUS::FROZE, 0, 0, 0};
            static_cast<void>(SaveResults(identity.Model, identity.Serial, results));
            static_cast<void>(WriteMarker(0));
        }
    }
    uint32_t setting = ReadSetting();
    std::lock_guard<std::mutex> guard(lock);
    status.diskKnown = known;
    status.model = known ? identity.Model : "";
    status.offeredModes = known ? identity.OfferedModes : 0;
    status.runningMode = known ? RunningMode(identity) : 0xFF;
    status.setting = setting;
    std::copy(std::begin(results), std::end(results), std::begin(status.results));
    if (froze)
        status.frozeMode = froze;
}

void StartTests(const std::vector<uint32_t> &Modes)
{
    std::vector<uint32_t> modes = Modes;
    std::sort(modes.begin(), modes.end());
    {
        std::lock_guard<std::mutex> guard(lock);
        if (busy || modes.empty())
            return;
        busy = true;
        status.test = TestStage::RUNNING;
        status.testMode = modes.front();
        status.step = "STARTING";
        status.progress = 0;
        status.message.clear();
        status.notSaved = false;
    }
    std::thread(RunTests, modes).detach();
}

void ClearTest()
{
    std::lock_guard<std::mutex> guard(lock);
    if (!busy)
        status.test = TestStage::NONE;
}

void ClearFroze()
{
    std::lock_guard<std::mutex> guard(lock);
    status.frozeMode = 0;
}

Status GetStatus()
{
    std::lock_guard<std::mutex> guard(lock);
    return status;
}

bool WriteSetting(uint32_t Mode)
{
    {
        std::lock_guard<std::mutex> guard(lock);
        if (!IsChoosable(Mode, status.results))
            return false;
    }
    ini::Document settings;
    ini::Result loaded = ini::Document::LoadFile(SETTINGS_INI, &settings);
    if (loaded != ini::Result::SUCCESS && loaded != ini::Result::FILE_NOT_FOUND)
        return false;
    if (settings.SetValue(COMPATIBILITY_SECTION, MASTER_UDMA, std::to_string(Mode)) != ini::Result::SUCCESS)
        return false;
    if (settings.SaveFile(SETTINGS_INI) != ini::Result::SUCCESS)
        return false;
    std::lock_guard<std::mutex> guard(lock);
    status.setting = Mode;
    return true;
}

} // namespace boot_manager::udma
