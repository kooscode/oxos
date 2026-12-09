// oxos_igs's screenshot (spec/oxos_internal/48 §3.5): the title held still, the GPU waited for, the frame buffer on screen read through the GPU's linear
// view (0xF0000000 + its physical address, which untiles a tiled buffer) a line at a time, and written as a PNG (shared/screen_capture) straight to the disk
// through a small buffer: an extension takes no frame-sized memory from a title.
#include <oxos_sdk.h>
#include <screen_capture/screen_capture.h>
#include <sound_hold/sound_hold.h>

#include "screenshot.h"

// RtlTimeToTimeFields's result (the SDK declares the type only).
struct _TIME_FIELDS {
    SHORT Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday; // the date and time, Weekday 0 = Sunday
};

namespace oxos::igs {

namespace {

using namespace oxos::screen_capture;

constexpr const char *NAME_PREFIX = "oxos_screenshot_";
constexpr const char *NAME_SUFFIX = ".png";
constexpr ULONG POOL_TAG = 0x68737367;                    // "gssh"
constexpr ULONG TARGET_PATH_MAX = 360;                    // a folder's \Device\ path, with its 0 (shortcuts.h's TARGET_MAX)
constexpr ULONG WIDTH_MAX = 1920;                         // the widest mode (1080i)
constexpr ULONG WRITE_BUFFER = 64 * 1024, WRITE_BUFFER_SMALL = 8 * 1024; // the file's writes; the smaller one when the pool has no 64 KB
constexpr NTSTATUS DISPLAY_NOT_READY = (NTSTATUS)0xC00000A3; // STATUS_DEVICE_NOT_READY: the display is off or shows something else
constexpr ULONG GPU_LIMIT_MS = 500, GPU_STUCK_MS = 50, GPU_SETTLE_MS = 40; // WaitForGpu: the title is paused, so its interrupts and DPCs still run

// The PNG writer's output: into Buffer, to the file whenever it fills.
struct FILE_SINK {
    HANDLE File;
    uint8_t *Buffer;
    ULONG Size, Used;
    LONGLONG Offset; // where the next write goes in the file
    NTSTATUS Status; // the first write's failure, else success
};

bool FlushSink(FILE_SINK &Sink) {
    if (!Sink.Used)
        return true;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER offset;
    offset.QuadPart = Sink.Offset;
    NTSTATUS status = NtWriteFile(Sink.File, nullptr, nullptr, nullptr, &iosb, Sink.Buffer, Sink.Used, &offset);
    if (!NT_SUCCESS(status)) {
        Sink.Status = status;
        return false;
    }
    Sink.Offset += Sink.Used;
    Sink.Used = 0;
    return true;
}

bool WriteToSink(const void *Data, uint32_t Size, void *Context) {
    auto &sink = *static_cast<FILE_SINK *>(Context);
    auto bytes = static_cast<const uint8_t *>(Data);
    while (Size) {
        if (sink.Used == sink.Size && !FlushSink(sink))
            return false;
        ULONG piece = Size < sink.Size - sink.Used ? Size : sink.Size - sink.Used;
        memcpy(sink.Buffer + sink.Used, bytes, piece);
        sink.Used += piece;
        bytes += piece;
        Size -= piece;
    }
    return true;
}

uint32_t ReadTickCount() {
    return KeTickCount;
}

// Folder (a \Device\HarddiskN\PartitionN\... path) and every folder above it on its partition, made when missing.
void MakeFolders(const char *Folder) {
    char path[TARGET_PATH_MAX];
    ULONG separators = 0;
    for (ULONG i = 0; Folder[i] && i + 1 < sizeof(path); i++) {
        if (Folder[i] == '\\' && ++separators > 3) { // past \Device\HarddiskN\PartitionN
            path[i] = 0;
            oxos_directory_create(path); // fails when it exists
        }
        path[i] = Folder[i];
        path[i + 1] = 0;
    }
    oxos_directory_create(path);
}

// The file's path in Path and its name in Name: the console's clock (UTC, as the crash dumps' names), a letter after the seconds when a screenshot of that
// second exists (several in one second, or a clock never set).
void MakeScreenshotPath(const char *Folder, char *Path, ULONG PathSize, char *Name, ULONG NameSize) {
    LARGE_INTEGER now;
    KeQuerySystemTime(&now);
    TIME_FIELDS t = {};
    RtlTimeToTimeFields(&now, &t);
    snprintf(Name, NameSize, "%s%04d-%02d-%02d_%02d-%02d-%02d%s", NAME_PREFIX, t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second, NAME_SUFFIX);
    for (char letter = 'b'; letter <= 'z'; letter++) {
        snprintf(Path, PathSize, "%s\\%s", Folder, Name);
        if (!oxos_file_exists(Path))
            return;
        snprintf(Name, NameSize, "%s%04d-%02d-%02d_%02d-%02d-%02d%c%s", NAME_PREFIX, t.Year, t.Month, t.Day, t.Hour, t.Minute, t.Second, letter, NAME_SUFFIX);
    }
}

// The picture of Display into a new file at Path; the title is held still meanwhile. Pixels and Rgb hold one line each.
NTSTATUS WriteScreenshot(const DISPLAY &Display, const char *Path, FILE_SINK &Sink, uint32_t *Pixels, uint8_t *Rgb) {
    NTSTATUS status = oxos_file_create(Path, GENERIC_WRITE, 0, FILE_CREATE, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT, &Sink.File,
                                       PngSize(Display.Width, Display.Height));
    if (!NT_SUCCESS(status))
        return status;
    PNG_WRITER png = {WriteToSink, &Sink};
    bool written = BeginPng(png, Display.Width, Display.Height);
    uint32_t lineWords = (Display.Width * BytesPerPixel(Display.Format) + 3) / 4;
    for (uint32_t y = 0; written && y < Display.Height; y++) {
        auto line = (const volatile uint32_t *)(0xF0000000 + Display.Physical + y * Display.Pitch); // uncached: a dword a read
        for (uint32_t i = 0; i < lineWords; i++)
            Pixels[i] = line[i];
        ConvertRow((const uint8_t *)Pixels, Display.Format, Display.Width, Rgb);
        written = WritePngRow(png, Rgb);
    }
    written = written && EndPng(png) && FlushSink(Sink);
    NtClose(Sink.File);
    if (written)
        return STATUS_SUCCESS;
    oxos_file_delete(Path);
    return NT_SUCCESS(Sink.Status) ? STATUS_UNSUCCESSFUL : Sink.Status;
}

} // namespace

NTSTATUS TakeScreenshot(const char *Folder, char *Name, ULONG NameSize) {
    // The buffers: one line of pixels (4 bytes each), one of RGB, and the file's writes; taken now, given back after.
    ULONG lineBytes = WIDTH_MAX * 4 + WIDTH_MAX * 3, writeSize = WRITE_BUFFER;
    auto memory = static_cast<uint8_t *>(ExAllocatePoolWithTag(lineBytes + writeSize, POOL_TAG));
    if (!memory) {
        writeSize = WRITE_BUFFER_SMALL;
        memory = static_cast<uint8_t *>(ExAllocatePoolWithTag(lineBytes + writeSize, POOL_TAG));
    }
    if (!memory)
        return STATUS_INSUFFICIENT_RESOURCES;
    MakeFolders(Folder);
    char path[TARGET_PATH_MAX + SCREENSHOT_NAME_MAX];
    MakeScreenshotPath(Folder, path, sizeof(path), Name, NameSize);
    NTSTATUS status = oxos_title_pause(TRUE);
    if (NT_SUCCESS(status)) {
        // The title's sound held as well: suspended threads do not stop the sound hardware, which would loop its last fraction of a second, a buzz
        // (spec/oxos_internal/49 §1.3).
        oxos::sound_hold::SOUND_HOLD sound;
        oxos::sound_hold::HoldSound(sound);
        GPU_STATE gpu;
        WaitForGpu(gpu, GPU_WAIT_CLOCK{ReadTickCount, 0xFFFFFFFF, 1}, GPU_LIMIT_MS, GPU_STUCK_MS, GPU_SETTLE_MS);
        DISPLAY_REGISTERS registers;
        DISPLAY display;
        ReadDisplayRegisters(registers);
        MM_STATISTICS statistics = {sizeof(statistics)};
        bool known = NT_SUCCESS(MmQueryStatistics(&statistics));
        if (!DecodeDisplay(registers, display) || display.Width > WIDTH_MAX || (known && !FitsInMemory(display, statistics.TotalPhysicalPages * 4096))) {
            status = DISPLAY_NOT_READY;
        } else {
            FILE_SINK sink = {nullptr, memory + lineBytes, writeSize, 0, 0, STATUS_SUCCESS};
            status = WriteScreenshot(display, path, sink, (uint32_t *)memory, memory + WIDTH_MAX * 4);
            oxos_log("Screenshot %s: %lux%lu %s, GPU %s: 0x%08lX.", Name, (ULONG)display.Width, (ULONG)display.Height, PixelFormatName(display.Format),
                     gpu.Idle ? "idle" : "busy", (ULONG)status);
        }
        oxos::sound_hold::ReleaseSound(sound);
        oxos_title_pause(FALSE);
    }
    ExFreePool(memory);
    return status;
}

} // namespace oxos::igs
