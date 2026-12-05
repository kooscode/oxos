// The boot record module (spec/oxos_internal/54 §5): C:\OXOS\cache\oxos_boot_info.ini says which OXOS the flash holds ([flash]) and which kernel booted
// most recently ([booted]). Written at every cold boot with the shared section writer (shared/ini_file/ini_file.cpp), which keeps the other section and
// any other lines; through a .tmp file renamed over the old one, so a power cut leaves the old file or the new one.
#include "modules.h"
#include <diagnostics/diagnostics.h>
#include <ini_file/ini_file.h>
#include <io/io.h>
#include <memory/memory.h>
#include <titles/titles.h>

namespace xk::modules {

namespace {

constexpr char BOOT_INFO_FILE[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_boot_info.ini";
constexpr char BOOT_INFO_TEMPORARY[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\cache\\oxos_boot_info.ini.tmp";
// A new file's first line.
constexpr char NEW_FILE[] = "; Written by the OXOS kernel at every power-on: the OXOS in flash and the kernel booted. Changes here are overwritten.\n";
constexpr ULONG MAX_BOOT_INFO = 0x2000;
constexpr ULONG POOL_TAG = 'iBeX';

// Text (Length bytes) to the file, through the .tmp file.
void WriteFileText(const char *Text, ULONG Length) {
    HANDLE file;
    NTSTATUS status = io::CreateFile(BOOT_INFO_TEMPORARY, GENERIC_WRITE | DELETE, 0, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, &file);
    if (!NT_SUCCESS(status)) {
        XK_SERIAL("boot info: %s not written (%#lx)\n", BOOT_INFO_TEMPORARY, status);
        return;
    }
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = 0;
    status = NtWriteFile(file, nullptr, nullptr, nullptr, &iosb, (PVOID)Text, Length, &at);
    if (NT_SUCCESS(status))
        status = NtFlushBuffersFile(file, &iosb);
    if (NT_SUCCESS(status))
        status = io::RenameFile(file, BOOT_INFO_FILE, true);
    NtClose(file);
    if (!NT_SUCCESS(status))
        XK_SERIAL("boot info: not written (%#lx)\n", status);
}

} // namespace

void WriteBootInfo(const char *Flash, const char *Booted) {
    ULONG got;
    NTSTATUS status;
    char *old = titles::ReadOXOSFile(BOOT_INFO_FILE, MAX_BOOT_INFO, POOL_TAG, &got, &status);
    auto buffers = (char *)ExAllocatePoolWithTag(2 * MAX_BOOT_INFO, POOL_TAG);
    if (buffers) {
        const char *text = old ? old : NEW_FILE;
        ULONG length = old ? got : sizeof(NEW_FILE) - 1;
        char *out = buffers;
        // Each section in turn, from the text so far into the buffer not holding it.
        const char *names[2] = {"flash", "booted"};
        const char *bodies[2] = {Flash, Booted};
        for (ULONG i = 0; i < 2 && length; i++) {
            if (!bodies[i])
                continue;
            length = oxos::ini_file::ReplaceSection(text, length, names[i], bodies[i], out, MAX_BOOT_INFO);
            text = out;
            out = out == buffers ? buffers + MAX_BOOT_INFO : buffers;
        }
        if (length)
            WriteFileText(text, length);
        else
            XK_SERIAL("boot info: the file is too large: not written\n");
        ExFreePool(buffers);
    }
    if (old)
        ExFreePool(old);
}

} // namespace xk::modules
