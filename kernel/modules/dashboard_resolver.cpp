// The dashboard resolver module (spec/oxos_internal/19, 43): the dashboards C:\OXOS\oxos_settings.ini's [dashboard] lists (dashboard_1 to dashboard_8),
// tried in order with the kernel's XBE loader, or only looked for. The kernel falls back to C:\xboxdash.xbe (titles/title_loader.cpp, LaunchDashboard), except
// after the OXOS Loader (spec/oxos_internal/55 §4): then, with nothing listed, the OXOS Boot Manager and XODK Dash from here; else none.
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
        if (!oxos::ini_file::FindDashboard(text, got, n, path))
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
