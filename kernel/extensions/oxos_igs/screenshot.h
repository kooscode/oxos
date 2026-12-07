// oxos_igs's screenshot (spec/oxos_internal/48 §3.5): the picture on screen as a PNG in the shortcut's screenshot_folder (default C:\OXOS\screenshots).
#pragma once
#include <oxos_sdk.h>

namespace oxos::igs {

constexpr ULONG SCREENSHOT_NAME_MAX = 48; // a screenshot's file name, with its 0

// Holds the title still (oxos_title_pause), waits for the GPU, and writes what the display scans out to Folder (a \Device\ path, made when missing, every
// level of it)\oxos_screenshot_YYYY-MM-DD_HH-MM-SS.png (the console's clock), then lets the title go on. At passive level (the run loop's pad callback).
// Name gets the file's name. STATUS_DEVICE_NOT_READY: the display is off or shows something else; STATUS_INSUFFICIENT_RESOURCES: no memory for the
// buffers; else the file system's status.
NTSTATUS TakeScreenshot(const char *Folder, char *Name, ULONG NameSize);

} // namespace oxos::igs
