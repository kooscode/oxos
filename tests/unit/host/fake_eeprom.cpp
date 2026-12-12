// The console's EEPROM for the host tests (kernel/src/hardware/chipset/smbus.cpp is not built here): a 256-byte chip behind HalReadSMBusValue and
// HalWriteSMBusValue at the EEPROM's SMBus address, with reads and writes that can be made to fail.
#include "host.h"
#include <hardware/chipset/chipset.h>

#include <cstring>

namespace host {
UCHAR FakeEeprom[256];       // the chip's bytes
bool FakeEepromReadsFail;    // every read answers an I/O error
bool FakeEepromWritesFail;   // every write answers an I/O error
ULONG FakeEepromWordsWritten; // word writes that reached the chip
} // namespace host

XBAPI NTSTATUS NTAPI HalReadSMBusValue(UCHAR SlaveAddress, UCHAR CommandCode, BOOLEAN ReadWordValue, PULONG DataValue) {
    if (SlaveAddress != 0xA9 && SlaveAddress != 0xA8)
        return (NTSTATUS)0xC0000185;
    if (host::FakeEepromReadsFail)
        return (NTSTATUS)0xC0000185; // STATUS_IO_DEVICE_ERROR
    *DataValue = host::FakeEeprom[CommandCode] | (ReadWordValue ? (ULONG)host::FakeEeprom[(UCHAR)(CommandCode + 1)] << 8 : 0);
    return STATUS_SUCCESS;
}

XBAPI NTSTATUS NTAPI HalWriteSMBusValue(UCHAR SlaveAddress, UCHAR CommandCode, BOOLEAN WriteWordValue, ULONG DataValue) {
    if (SlaveAddress != 0xA9 && SlaveAddress != 0xA8)
        return (NTSTATUS)0xC0000185;
    if (host::FakeEepromWritesFail)
        return (NTSTATUS)0xC0000185;
    host::FakeEeprom[CommandCode] = (UCHAR)DataValue;
    if (WriteWordValue)
        host::FakeEeprom[(UCHAR)(CommandCode + 1)] = (UCHAR)(DataValue >> 8);
    host::FakeEepromWordsWritten++;
    return STATUS_SUCCESS;
}

// What the EEPROM code reads from parts of the kernel the host tests do not build: no EEPROM keys (the security section is not under test here), and
// the game region it fills in.
namespace xk::core {
ULONG EepromKeyStates[8][10];
ULONG EepromKeyStateCount;
} // namespace xk::core
namespace xk::titles {
ULONG ConsoleGameRegion;
} // namespace xk::titles
