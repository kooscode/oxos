// Test extension (spec/oxos_internal/30 §3): a hard disk format asked for by a running title, for the format test (make test_format). When C:\OXOS\format_now
// exists it is deleted at once, and format_after_ms later the run loop calls the kernel's oxos_disk_format (no file kept) and logs the status it returns.
// delete_cache = yes: the kernel modules' cache file is deleted first, so the kernel cannot load its formatter (spec/oxos_internal/43 §3): the call must then
// fail and leave the disk as it is.
#include <oxos_sdk.h>

// The kernel's export 400 (kernel/exports.txt), which the SDK's headers do not declare: console apps call it, extensions normally do not.
extern "C" NTSTATUS __stdcall oxos_disk_format(const char *KeepPath);

namespace {

constexpr const char *TRIGGER = "\\Device\\Harddisk0\\Partition2\\OXOS\\format_now";
constexpr const char *MODULES_CACHE = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_kernel.cache";

bool Armed;          // the trigger was there: format after FormatAfterMs
ULONG ArmTick;       // KeTickCount at the start
ULONG FormatAfterMs; // the setting

BOOLEAN ExtensionStart(void) {
    if (!oxos_file_exists(TRIGGER))
        return TRUE;
    oxos_file_delete(TRIGGER);
    FormatAfterMs = oxos_setting_number("format_after_ms", 5000);
    const char *deleteCache = oxos_setting("delete_cache");
    if (deleteCache && strcasecmp(deleteCache, "yes") == 0)
        oxos_log("format_now: the kernel modules' cache deleted: %#lx", (unsigned long)oxos_file_delete(MODULES_CACHE));
    Armed = true;
    ArmTick = KeTickCount;
    return TRUE;
}

void ExtensionRunLoop(void) {
    if (!Armed || KeTickCount - ArmTick < FormatAfterMs)
        return;
    Armed = false;
    oxos_log("format_now: formatting the hard disk");
    NTSTATUS status = oxos_disk_format(nullptr);
    oxos_log("format_now: oxos_disk_format returned %#lx", (unsigned long)status);
}

} // namespace

OXOS_DEFINE_EXTENSION(.Name = "format_now", .Version = "1.0.0", .Start = ExtensionStart, .RunLoop = ExtensionRunLoop);
