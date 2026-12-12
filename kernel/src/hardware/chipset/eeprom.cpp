// EEPROM (SMBus 0xA8): settings access and the encrypted security section (spec/stock/12).
#include <hardware/chipset/chipset.h>
#include <io/io.h>
#include <core/core.h>
#include <runtime/runtime.h>
#include <crypto/crypto.h>
#include <titles/titles.h>

// Exported variables: outside the namespace, with the names titles import.
XK_PERSIST UCHAR XboxHDKey[16];
XK_PERSIST UCHAR XboxEEPROMKey[16]; // the EEPROM key the 2BL hands over (copied in by core/startup.cpp)

namespace xk::hardware::chipset {

constexpr UCHAR EEPROM_ADDRESS = 0xA8;
constexpr ULONG REG_BINARY = 3, REG_DWORD = 4;
constexpr NTSTATUS STATUS_OBJECT_NAME_NOT_FOUND_ = (NTSTATUS)0xC0000034;
constexpr NTSTATUS STATUS_BUFFER_TOO_SMALL_ = (NTSTATUS)0xC0000023;
constexpr NTSTATUS STATUS_INVALID_PARAMETER_ = (NTSTATUS)0xC000000D;
constexpr NTSTATUS STATUS_DEVICE_DATA_ERROR_ = (NTSTATUS)0xC000009C, STATUS_BLANK_EEPROM_ = (NTSTATUS)0xC0000184; // the second: the chip reads all 0xFF

XK_PERSIST volatile ULONG EepromSecurityValid; // 1 when the security section decrypted and authenticated

// Setting descriptors {type, index, size, offset-in-section}; layout of the EEPROM format.
struct EEPROM_SETTING {
    UCHAR Type, Index, Size, Offset;
};
static const EEPROM_SETTING FactorySettings[] = { // section at 0x30, 0x30 bytes, index 0x100 + n
    {3, 0x00, 0x0C, 0x04}, {3, 0x01, 0x06, 0x10}, {3, 0x02, 0x10, 0x18}, {4, 0x03, 0x04, 0x28}, {3, 0xFF, 0x30, 0x00}};
static const EEPROM_SETTING UserSettings[] = { // section at 0x60, 0x60 bytes, index < 0x100
    {4, 0x00, 0x04, 0x04}, {3, 0x01, 0x04, 0x08}, {3, 0x02, 0x04, 0x18}, {4, 0x03, 0x04, 0x28}, {3, 0x04, 0x04, 0x0C},
    {3, 0x05, 0x04, 0x1C}, {4, 0x06, 0x04, 0x2C}, {4, 0x07, 0x04, 0x30}, {4, 0x08, 0x04, 0x34}, {4, 0x09, 0x04, 0x38},
    {4, 0x0A, 0x04, 0x3C}, {4, 0x0B, 0x04, 0x40}, {4, 0x0C, 0x04, 0x44}, {4, 0x0D, 0x04, 0x48}, {4, 0x0E, 0x04, 0x4C},
    {4, 0x0F, 0x04, 0x50}, {4, 0x10, 0x04, 0x54}, {4, 0x11, 0x04, 0x58}, {4, 0x12, 0x04, 0x5C}, {3, 0xFF, 0x60, 0x00}};

static UCHAR EepromImage[256];  // shadow copy
static bool EepromValid;        // the shadow copy has been read
static KEVENT EepromLock;       // one caller at a time
static bool EepromLockReady;    // the lock's event is initialised
volatile ULONG EepromKeySource; // diagnostics: 0 = none worked, 1 = EEPROM key, 2 + n = key state n

static void LockEeprom() {
    if (!EepromLockReady) {
        KeInitializeEvent(&EepromLock, SynchronizationEvent, TRUE);
        EepromLockReady = true;
    }
    // Held inside a critical region: a thread suspended in the middle of a save would leave the checksum written and the settings not.
    KeEnterCriticalRegion();
    KeWaitForSingleObject(&EepromLock, Executive, KernelMode, FALSE, nullptr);
}

static void UnlockEeprom() {
    KeSetEvent(&EepromLock, 0, FALSE);
    KeLeaveCriticalRegion();
}

static NTSTATUS LoadEeprom() {
    if (EepromValid)
        return STATUS_SUCCESS;
    for (ULONG i = 0; i < 256; i++) {
        ULONG v;
        NTSTATUS status = HalReadSMBusValue(EEPROM_ADDRESS, (UCHAR)i, FALSE, &v);
        if (!NT_SUCCESS(status))
            return status;
        EepromImage[i] = (UCHAR)v;
    }
    // A chip that reads 0xFF throughout is blank (a new chip, a write that failed): not an EEPROM's contents, though its sections sum as valid ones do.
    // The readers then take their defaults (spec/stock/12 §3), and a whole image or a setting can still be saved to it (ExSaveNonVolatileSetting).
    ULONG blank = 0;
    while (blank < 256 && EepromImage[blank] == 0xFF)
        blank++;
    if (blank == 256)
        return STATUS_BLANK_EEPROM_;
    EepromValid = true;
    return STATUS_SUCCESS;
}

// 32-bit sum with end-around carry; a section is valid when it sums to 0xFFFFFFFF.
static ULONG EepromChecksum(const UCHAR *p, ULONG n) {
    ULONG sum = 0, carry = 0;
    for (ULONG i = 0; i + 4 <= n; i += 4) {
        ULONG v = *(const ULONG *)(p + i);
        ULONG s = sum + v;
        carry += s < sum;
        sum = s;
    }
    ULONG s = sum + carry;
    return s + (s < sum);
}

static NTSTATUS WriteEeprom(ULONG offset, ULONG length, const UCHAR *data) {
    for (ULONG i = 0; i < length; i += 2) {
        ULONG word = data[i] | ((ULONG)data[i + 1] << 8);
        if (EepromValid && *(USHORT *)(EepromImage + offset + i) == word)
            continue;
        NTSTATUS status = HalWriteSMBusValue(EEPROM_ADDRESS, (UCHAR)(offset + i), TRUE, word);
        if (!NT_SUCCESS(status)) {
            EepromValid = false;
            return status;
        }
        *(USHORT *)(EepromImage + offset + i) = (USHORT)word;
        KeStallExecutionProcessor(5000); // EEPROM write cycle
    }
    return STATUS_SUCCESS;
}

static const EEPROM_SETTING *FindSetting(ULONG Index, ULONG *sectionOffset, ULONG *sectionSize) {
    const EEPROM_SETTING *table;
    ULONG count;
    if (Index < 0x100) {
        table = UserSettings;
        count = 20;
        *sectionOffset = 0x60;
        *sectionSize = 0x60;
    } else if (Index < 0x200) {
        table = FactorySettings;
        count = 5;
        *sectionOffset = 0x30;
        *sectionSize = 0x30;
        Index -= 0x100;
    } else {
        return nullptr;
    }
    for (ULONG i = 0; i < count; i++) {
        if (table[i].Index == Index)
            return &table[i];
    }
    return nullptr;
}

XBAPI NTSTATUS NTAPI ExQueryNonVolatileSetting(ULONG ValueIndex, PULONG Type, PVOID Value, ULONG ValueLength, PULONG ResultLength) {
    if (ValueIndex == 0x104) { // game region (from the security section)
        if (ResultLength)
            *ResultLength = 4;
        if (ValueLength < 4)
            return STATUS_BUFFER_TOO_SMALL_;
        *Type = REG_DWORD;
        *(PULONG)Value = titles::ConsoleGameRegion;
        return STATUS_SUCCESS;
    }
    if (ValueIndex == 0xFFFF || ValueIndex == 0xFFFE) { // the whole EEPROM / its encrypted section
        ULONG n = ValueIndex == 0xFFFF ? 0x100 : 0x30;
        if (ResultLength)
            *ResultLength = n;
        if (ValueLength < n)
            return STATUS_BUFFER_TOO_SMALL_;
        *Type = REG_BINARY;
        LockEeprom();
        NTSTATUS status = LoadEeprom();
        if (NT_SUCCESS(status))
            memcpy(Value, EepromImage, n);
        UnlockEeprom();
        return status;
    }
    ULONG secOffset, secSize;
    const EEPROM_SETTING *s = FindSetting(ValueIndex, &secOffset, &secSize);
    if (!s)
        return STATUS_OBJECT_NAME_NOT_FOUND_;
    LockEeprom();
    NTSTATUS status = LoadEeprom();
    if (NT_SUCCESS(status) && EepromChecksum(EepromImage + secOffset, secSize) != 0xFFFFFFFF)
        status = STATUS_DEVICE_DATA_ERROR_;
    if (NT_SUCCESS(status)) {
        if (ValueLength < s->Size) {
            status = STATUS_BUFFER_TOO_SMALL_;
        } else {
            *Type = s->Type;
            if (ResultLength)
                *ResultLength = s->Size;
            memset(Value, 0, ValueLength);
            memcpy(Value, EepromImage + secOffset + s->Offset, s->Size);
        }
    }
    UnlockEeprom();
    return status;
}

XBAPI NTSTATUS NTAPI ExSaveNonVolatileSetting(ULONG ValueIndex, ULONG Type, PVOID Value, ULONG ValueLength) {
    LockEeprom();
    NTSTATUS status;
    if (ValueIndex == 0xFFFF) {
        // The whole image is written whether or not the chip could be read first (all of it then, else the words that differ): this is how a blank or
        // damaged EEPROM is restored (spec/stock/12 §3).
        status = STATUS_INVALID_PARAMETER_;
        if (ValueLength == 0x100) {
            LoadEeprom();
            status = WriteEeprom(0, 0x100, (const UCHAR *)Value);
        }
        UnlockEeprom();
        return status;
    }
    ULONG secOffset, secSize;
    const EEPROM_SETTING *s = ValueIndex < 0x100 ? FindSetting(ValueIndex, &secOffset, &secSize) : nullptr;
    if (!s) {
        UnlockEeprom();
        return STATUS_OBJECT_NAME_NOT_FOUND_;
    }
    if (ValueLength > s->Size) {
        UnlockEeprom();
        return STATUS_INVALID_PARAMETER_;
    }
    UCHAR section[0x60];
    // A blank chip has no settings to lose: the section starts from zeros, as a corrupt one does. A chip that could not be read is left alone (the
    // status goes back): the stock kernel writes the section from zeros then too, which loses every other setting after one failed read.
    status = LoadEeprom();
    if (NT_SUCCESS(status) || status == STATUS_BLANK_EEPROM_) {
        memcpy(section, EepromImage + secOffset, secSize);
        if (!NT_SUCCESS(status) || EepromChecksum(section, secSize) != 0xFFFFFFFF)
            memset(section, 0, secSize); // a blank chip or a corrupt user section starts over
        memset(section + s->Offset, 0, s->Size);
        memcpy(section + s->Offset, Value, ValueLength);
        *(ULONG *)section = 0;
        *(ULONG *)section = ~EepromChecksum(section, secSize);
        status = WriteEeprom(secOffset, secSize, section);
    }
    UnlockEeprom();
    return status;
}

// Security section (0x00-0x2F): {HMAC-SHA1[20], confounder[8], HD key[16], game region[4]}, RC4-encrypted with HMAC(EEPROM key, digest) and authenticated by
// HMAC(EEPROM key, plaintext). HMAC-SHA1 from precomputed states (the SHA-1 state after the key ^ ipad block, and after the key ^ opad block): how the open
// image's key block describes the EEPROM keys (spec/stock/01 §5).
static void HmacFromStates(const ULONG *states, const UCHAR *data, ULONG length, PUCHAR digest) {
    struct {
        ULONG State[5];
        ULONG CountLow, CountHigh;
        UCHAR Buffer[64];
    } ctx; // the XcSHA context layout
    UCHAR inner[20];
    XcSHAInit((PUCHAR)&ctx);
    memcpy(ctx.State, states, 20);
    ctx.CountLow = 64;
    XcSHAUpdate((PUCHAR)&ctx, data, length);
    XcSHAFinal((PUCHAR)&ctx, inner);
    XcSHAInit((PUCHAR)&ctx);
    memcpy(ctx.State, states + 5, 20);
    ctx.CountLow = 64;
    XcSHAUpdate((PUCHAR)&ctx, inner, 20);
    XcSHAFinal((PUCHAR)&ctx, digest);
}

// One candidate EEPROM key (states == nullptr: XboxEEPROMKey). True when the section authenticates.
static bool DecryptEepromSecurity(const ULONG *states, PUCHAR plain) {
    UCHAR rc4Key[20], check[20], rc4[258];
    if (states)
        HmacFromStates(states, EepromImage, 20, rc4Key);
    else
        XcHMAC(XboxEEPROMKey, 16, EepromImage, 20, nullptr, 0, rc4Key);
    memcpy(plain, EepromImage + 20, 28);
    XcRC4Key(rc4, 20, rc4Key);
    XcRC4Crypt(rc4, 28, plain);
    if (states)
        HmacFromStates(states, plain, 28, check);
    else
        XcHMAC(XboxEEPROMKey, 16, plain, 28, nullptr, 0, check);
    bool ok = true;
    for (int i = 0; i < 20; i++)
        ok &= check[i] == EepromImage[i];
    return ok;
}

void InitEeprom() {
    LockEeprom();
    NTSTATUS status = LoadEeprom();
    UnlockEeprom();
    if (!NT_SUCCESS(status))
        return;
    UCHAR plain[28];
    bool ok = DecryptEepromSecurity(nullptr, plain);
    EepromKeySource = ok ? 1 : 0;
    for (ULONG i = 0; !ok && i < core::EepromKeyStateCount; i++) {
        if ((ok = DecryptEepromSecurity(core::EepromKeyStates[i], plain)))
            EepromKeySource = 2 + i;
    }
    if (!ok)
        return; // unknown EEPROM revision or key: keep the defaults
    memcpy(XboxHDKey, plain + 8, 16);
    titles::ConsoleGameRegion = *(ULONG *)(plain + 24);
    EepromSecurityValid = 1;
}

// Refurbishment record in sector 3 of the disk: {'RBRF', first-boot time (8), power cycle count}.
XBAPI NTSTATUS NTAPI ExReadWriteRefurbInfo(PULONG RefurbInfo, ULONG ValueLength, BOOLEAN DoWrite) {
    if (ValueLength != 16)
        return STATUS_INVALID_PARAMETER_;
    HANDLE h;
    NTSTATUS status = io::OpenFile("\\Device\\Harddisk0\\partition0", (DoWrite ? GENERIC_WRITE : 0) | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, &h);
    if (!NT_SUCCESS(status))
        return status;
    IO_STATUS_BLOCK iosb;
    auto sector = (PULONG)ExAllocatePoolWithTag(512, 'frxE');
    if (!sector) {
        NtClose(h);
        return (NTSTATUS)0xC000009A;
    }
    memset(sector, 0, 512);
    LARGE_INTEGER offset;
    offset.QuadPart = 0x600;
    if (!DoWrite) {
        status = NtReadFile(h, nullptr, nullptr, nullptr, &iosb, sector, 512, &offset);
        if (NT_SUCCESS(status)) {
            bool valid = sector[0] == 0x52465242;
            for (int i = 0; i < 4; i++)
                RefurbInfo[i] = valid ? sector[i] : 0;
        }
    } else {
        sector[0] = 0x52465242;
        for (int i = 1; i < 4; i++)
            sector[i] = RefurbInfo[i];
        status = NtWriteFile(h, nullptr, nullptr, nullptr, &iosb, sector, 512, &offset);
    }
    ExFreePool(sector);
    NtClose(h);
    return status;
}

} // namespace xk::hardware::chipset
