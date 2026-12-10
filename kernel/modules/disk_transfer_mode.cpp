// The hard disk's faster transfer modes (spec/oxos_internal/57): at a cold boot, [compatibility]'s master_udma moves the disk (the IDE master) and the IDE
// controller from the stock UDMA 2 to UDMA 3, 4, 5 or 6, between two reads of the same 8 MB that must agree, and back to UDMA 2 when anything fails. The DVD
// drive (the slave) stays at the stock UDMA 2. The switch and the check read are shared with the OXOS Boot Manager's UDMA tab (shared/disk_udma).
#include "modules.h"
#include <diagnostics/diagnostics.h>
#include <disk_udma/disk_udma.h>
#include <hardware/chipset/chipset.h>
#include <ini_file/settings_ini.h>
#include <memory/memory.h>
#include <runtime/runtime.h>
#include <titles/titles.h>

namespace xk::modules {

namespace {

using namespace oxos::disk_udma;

constexpr char SETTINGS_FILE[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\oxos_settings.ini";
constexpr ULONG MAX_SETTINGS_FILE = 0x10000;
constexpr ULONG POOL_TAG = 'mUeX';
constexpr ULONG PCI_DEVICE_IDE = 9; // bus 0, device 9: the IDE function

// One line about the switch, on the serial port ("disk: " first) and in C:\OXOS\log\disk.log (spec/oxos_internal/57 §4 step 9), so a console without a
// serial port shows it too. PASSIVE_LEVEL (the log file).
void ReportDiskMode(const char *Format, ...) {
    char line[200];
    __builtin_va_list args;
    __builtin_va_start(args, Format);
    vsnprintf(line, sizeof(line), Format, args);
    __builtin_va_end(args);
    XK_SERIAL("disk: %s\n", line);
    diagnostics::AppendLogLine("disk", "%s", line);
}

// The highest mode bit set in Offered, for the log (0 with none).
ULONG HighestOffered(ULONG Offered) {
    ULONG highest = 0;
    for (ULONG mode = 0; mode < 7; mode++) {
        if (Offered & (1u << mode))
            highest = mode;
    }
    return highest;
}

// The highest mode at most Wanted that Offered lists, above UDMA 2; 0 for none.
ULONG ChooseUdmaMode(ULONG Wanted, ULONG Offered) {
    for (ULONG mode = Wanted; mode > STOCK_MODE; mode--) {
        if (Offered & (1u << mode))
            return mode;
    }
    return 0;
}

// Switches the disk to Wanted (3 to HIGHEST_MODE) between two check reads through Memory; logs the outcome.
void SwitchBetweenCheckReads(ULONG Wanted, const CHECK_MEMORY &Memory) {
    CHECK_READ before, after;
    if (!ReadCheckBytes(Memory, &before)) {
        ReportDiskMode("the check read at UDMA 2 failed at sector %lu: UDMA 2 kept", before.FailedSector);
        return;
    }
    DISK_IDENTITY identity;
    if (!ReadDiskIdentity(&identity)) {
        ReportDiskMode("the disk did not answer IDENTIFY: UDMA 2 kept");
        return;
    }
    // The mode asked for first, even when the disk does not list it (an IDE adapter may list less than it takes, and the Boot Manager's test may have
    // passed it, spec/oxos_internal/57 §10); refused: the highest listed mode below it.
    ULONG mode = Wanted;
    SWITCH_RESULT switched = SwitchUdmaMode(Wanted, true);
    if (switched == SWITCH_RESULT::NOT_TAKEN && !(identity.OfferedModes & (1u << Wanted))) {
        mode = ChooseUdmaMode(Wanted, identity.OfferedModes);
        if (!mode) {
            ReportDiskMode("the disk refused UDMA %lu and offers no mode from 3 (modes %#lx): UDMA 2 kept", Wanted, identity.OfferedModes);
            return;
        }
        ReportDiskMode("the disk refused UDMA %lu (modes %#lx): UDMA %lu tried", Wanted, identity.OfferedModes, mode);
        switched = SwitchUdmaMode(mode);
    }
    if (switched != SWITCH_RESULT::SWITCHED) {
        ReportDiskMode("the disk did not take UDMA %lu (%s, modes %#lx): UDMA 2 kept", mode, switched == SWITCH_RESULT::BUSY ? "channel busy" : "refused",
                       identity.OfferedModes);
        return;
    }
    bool read = ReadCheckBytes(Memory, &after);
    if (!read || memcmp(before.Digest, after.Digest, sizeof(before.Digest)) != 0) {
        static_cast<void>(SwitchUdmaMode(STOCK_MODE));
        if (read)
            ReportDiskMode("UDMA %lu check read gave other data: back to UDMA 2", mode);
        else
            ReportDiskMode("UDMA %lu check read failed at sector %lu: back to UDMA 2", mode, after.FailedSector);
        return;
    }
    ULONG rateBefore = RateTenths(CHECK_BYTES, before.Microseconds), rateAfter = RateTenths(CHECK_BYTES, after.Microseconds);
    ReportDiskMode("UDMA %lu (asked %lu, the disk offers 0-%lu): 8 MB in %lu ms (%lu.%lu MB/s), UDMA 2 %lu ms (%lu.%lu MB/s), same data", mode, Wanted,
                   HighestOffered(identity.OfferedModes), after.Microseconds / 1000, rateAfter / 10, rateAfter % 10, before.Microseconds / 1000,
                   rateBefore / 10, rateBefore % 10);
}

} // namespace

void SetDiskTransferMode() {
    ULONG got;
    NTSTATUS status;
    char *text = titles::ReadOXOSFile(SETTINGS_FILE, MAX_SETTINGS_FILE, POOL_TAG, &got, &status);
    if (!text)
        return;
    uint32_t wanted = STOCK_MODE;
    UDMA_MODE_SETTING setting = oxos::ini_file::ReadMasterUdma(text, got, &wanted);
    ExFreePool(text);
    if (setting == UDMA_MODE_SETTING::NOT_UNDERSTOOD)
        ReportDiskMode("master_udma not understood: UDMA 2");
    if (setting != UDMA_MODE_SETTING::READ || wanted == STOCK_MODE)
        return;
    ULONG id = hardware::chipset::ReadPci32(0, PCI_DEVICE_IDE, 0);
    ReportDiskMode("master_udma %u; IDE controller %04lx:%04lx, UDMA timings %#lx", wanted, id & 0xFFFF, id >> 16,
                   hardware::chipset::ReadPci32(0, PCI_DEVICE_IDE, 0x60));
    CHECK_MEMORY memory{};
    if (!AllocateCheckMemory(&memory)) {
        ReportDiskMode("no memory for the check read: UDMA 2 kept");
        return;
    }
    SwitchBetweenCheckReads(wanted, memory);
    FreeCheckMemory(&memory);
}

} // namespace xk::modules
