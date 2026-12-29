// The dashboard resolver module (spec/oxos_internal/19, 43): the dashboards C:\OXOS\oxos_settings.ini's [dashboard] lists (dashboard_1 to dashboard_8),
// tried in order with the kernel's XBE loader, or only looked for. The kernel falls back to C:\xboxdash.xbe (titles/title_loader.cpp, LaunchDashboard), except
// after the OXOS Loader (spec/oxos_internal/55 §4): then, with nothing listed, the OXOS Boot Manager and XODK Dash from here; else none. A listed file
// that is an OXOS Loader is passed over as if it were not listed: started as the dashboard it would load its OXOS, which would start it again.
#include "modules.h"
#include <extensions/extensions.h>
#include <io/io.h>
#include <ini_file/settings_ini.h>
#include <memory/memory.h>
#include <titles/titles.h>

namespace xk::modules {

namespace {

constexpr char SETTINGS_FILE[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\oxos_settings.ini";
constexpr ULONG MAX_SETTINGS_FILE = 0x10000;
constexpr ULONG POOL_TAG = 'dSeX';
// The choices after the OXOS Loader when nothing is listed.
constexpr char BOOT_MANAGER[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\apps\\oxos_boot_manager.xbe";
constexpr char XODK_DASH[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\apps\\xodk_dash.xbe";

// The OXOS Loader's title ID (XK-1004: apps/oxos_loader/Makefile, apps/README.md), and where an XBE's header leads to its certificate's title ID: the
// magic "XBEH", the image's base and its certificate's address in the header, the ID 8 bytes into the certificate. The first XBE_HEAD bytes of the file
// hold them.
constexpr ULONG OXOS_LOADER_TITLE_ID = 0x584B03EC;
constexpr ULONG OLD_OXOS_LOADER_TITLE_ID = 0x4F580004; // a loader installed from v0.6.12-BETA or older
constexpr ULONG XBE_MAGIC = 0x48454258, XBE_BASE = 0x104, XBE_CERTIFICATE = 0x118, CERTIFICATE_TITLE_ID = 8, XBE_HEAD = 0x400;

// Whether the file at Path is an OXOS Loader's XBE.
bool IsOXOSLoader(const char *Path) {
    HANDLE file;
    if (!NT_SUCCESS(io::OpenFile(Path, GENERIC_READ, FILE_SHARE_READ, FILE_NON_DIRECTORY_FILE, &file)))
        return false;
    auto head = (PUCHAR)ExAllocatePoolWithTag(XBE_HEAD, POOL_TAG);
    IO_STATUS_BLOCK iosb = {};
    LARGE_INTEGER start = {};
    bool loader = false;
    if (head && NT_SUCCESS(NtReadFile(file, nullptr, nullptr, nullptr, &iosb, head, XBE_HEAD, &start)) && iosb.Information >= XBE_CERTIFICATE + 4 &&
        *(const ULONG *)head == XBE_MAGIC) {
        ULONG certificate = *(const ULONG *)(head + XBE_CERTIFICATE) - *(const ULONG *)(head + XBE_BASE);
        if (certificate < iosb.Information && iosb.Information - certificate >= CERTIFICATE_TITLE_ID + 4) {
            ULONG titleID = *(const ULONG *)(head + certificate + CERTIFICATE_TITLE_ID);
            loader = titleID == OXOS_LOADER_TITLE_ID || titleID == OLD_OXOS_LOADER_TITLE_ID;
        }
    }
    if (head)
        ExFreePool(head);
    NtClose(file);
    return loader;
}

// Path started (or only looked for, OnlyCheck): true when it loads (or is there).
bool TryDashboard(const char *Path, bool OnlyCheck) {
    return OnlyCheck ? io::PathExists(Path) : NT_SUCCESS(titles::LoadImage(Path, TRUE));
}

} // namespace

bool LoadListedDashboard(bool OnlyCheck) {
    bool listed = false, loaded = false;
    ULONG got;
    NTSTATUS status;
    char *text = extensions::SafeMode ? nullptr : titles::ReadOXOSFile(SETTINGS_FILE, MAX_SETTINGS_FILE, POOL_TAG, &got, &status);
    for (ULONG n = 1; text && n <= INI_MAX_DASHBOARDS && !loaded; n++) {
        char path[INI_REDIRECT_MAX_PATH + 1];
        if (!oxos::ini_file::FindDashboard(text, got, n, path) || IsOXOSLoader(path))
            continue;
        listed = true;
        loaded = TryDashboard(path, OnlyCheck);
    }
    if (text)
        ExFreePool(text);
    // After the OXOS Loader never the Xbox dashboard unasked (a softmod's exploit in it would run under OXOS): with nothing listed, the Boot Manager, then
    // XODK Dash.
    if (!loaded && !listed && (titles::KernelFromDiskFlags & titles::KERNEL_FROM_DISK_STARTED_BY_LOADER))
        loaded = TryDashboard(BOOT_MANAGER, OnlyCheck) || TryDashboard(XODK_DASH, OnlyCheck);
    return loaded;
}

} // namespace xk::modules
