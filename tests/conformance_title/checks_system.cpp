// tests/conformance_title: the checks of what a title reads about the console and the kernel (the exported data, the GPU's registers when the title
// starts, HAL calls that only read), of the stored settings' sizes and statuses, the pool, and the Xc* cryptography against published known answers.
// Nothing here writes the EEPROM or keeps a key: of a stored setting only its status, type and length are recorded.
#include "conformance.h"

#include <cstring>
#include <initializer_list>

// The kernel's data exports the SDK header does not declare.
extern "C" {
struct XBOX_HARDWARE_INFO {
    ULONG Flags;
    UCHAR GpuRevision, McpRevision, Unknown[2];
};
struct XBOX_KRNL_VERSION {
    USHORT Major, Minor, Build, Qfe;
};
__declspec(dllimport) extern XBOX_HARDWARE_INFO XboxHardwareInfo;
__declspec(dllimport) extern XBOX_KRNL_VERSION XboxKrnlVersion;
__declspec(dllimport) extern volatile ULONG HalBootSMCVideoMode; // read here as the 32 bits a title's import of it reads
__declspec(dllimport) extern UCHAR KdDebuggerEnabled, KdDebuggerNotPresent;
}

namespace conformance {
namespace {

// --- The GPU's registers when the title starts

// The registers kept, as offsets from the GPU's base: the master enable and interrupt enable, the FIFO's interrupt enable and caches, the interrupt enables
// of the graphics engine, the timer and the CRTC, the CRTC's configuration, the DAC's general control, and the frame buffer interface's configuration.
constexpr ULONG GPU_BASE = 0xFD000000;
constexpr ULONG ENTRY_REGISTERS[] = {0x000200, 0x000140, 0x002140, 0x002500, 0x400140, 0x009140, 0x600140, 0x600804, 0x680600, 0x100200};
constexpr ULONG ENTRY_REGISTER_COUNT = sizeof(ENTRY_REGISTERS) / sizeof(ENTRY_REGISTERS[0]);

// What they held when main started.
ULONG EntryRegisters[ENTRY_REGISTER_COUNT];

void CheckGpuStateAtEntry() {
    for (ULONG value : EntryRegisters)
        Record(value);
}

// --- Exported data

void CheckBootVideoMode() {
    ULONG value = HalBootSMCVideoMode;
    Record(value);
    Record(value & 0xFF);
}

void CheckHardwareInfo() {
    Record(XboxHardwareInfo.Flags);
    Record(XboxHardwareInfo.GpuRevision);
    Record(XboxHardwareInfo.McpRevision);
    Record(XboxHardwareInfo.Unknown[0] | static_cast<ULONG>(XboxHardwareInfo.Unknown[1]) << 8);
}

void CheckKernelVersion() {
    Record(XboxKrnlVersion.Major);
    Record(XboxKrnlVersion.Minor);
    Record(XboxKrnlVersion.Build);
    Record(XboxKrnlVersion.Qfe);
    Record(KdDebuggerEnabled);
    Record(KdDebuggerNotPresent);
}

// --- HAL calls that only read

void CheckHalQueries() {
    Record(HalIsResetOrShutdownPending());
    for (ULONG line : {1ul, 3ul, 14ul}) {
        KIRQL irql = 0x55;
        Record(HalGetInterruptVector(line, &irql));
        Record(irql);
    }
    ULONG trayState = 0x5555, changes = 0;
    Record(HalReadSMCTrayState(&trayState, &changes));
    Record(trayState);
    Record(FscGetCacheSize());
}

// A check of its own: the one call, for a kernel that does not take it.
void CheckTrayStateNoCountPointer() {
    ULONG trayState = 0x5555;
    Record(HalReadSMCTrayState(&trayState, nullptr));
    Record(trayState);
}

void CheckPciSpaceReads() {
    // Vendor and device of the host bridge, the ISA bridge and the GPU (bus 1); then reads of fewer than four bytes into a filled word.
    struct REQUEST {
        ULONG Bus, Slot, Register, Bytes;
    };
    constexpr REQUEST REQUESTS[] = {{0, 0, 0, 4}, {0, 1, 0, 4}, {1, 0, 0, 4}, {0, 0, 8, 1}, {0, 0, 1, 2}, {0, 0, 0, 3}, {0, 31, 0, 4}};
    for (const REQUEST &request : REQUESTS) {
        ULONG value = 0xAAAAAAAA;
        HalReadWritePCISpace(request.Bus, request.Slot, request.Register, &value, request.Bytes, FALSE);
        Record(value);
    }
}

void CheckSmbusReads() {
    constexpr UCHAR EEPROM_ADDRESS = 0xA8, NO_DEVICE_ADDRESS = 0x7E;
    ULONG value = 0;
    Record(HalReadSMBusValue(EEPROM_ADDRESS, 0xF0, FALSE, &value));
    Record(HalReadSMBusValue(EEPROM_ADDRESS, 0xF0, TRUE, &value));
    value = 0x5555;
    Record(HalReadSMBusValue(NO_DEVICE_ADDRESS, 0, FALSE, &value));
    Record(value);
}

// --- Stored settings

void CheckSettingSizes() {
    // Time zone bias and standard name, language, video flags, miscellaneous flags, DVD region; serial number, network address, video and game region.
    for (ULONG index : {0x0ul, 0x1ul, 0x7ul, 0x8ul, 0x11ul, 0x12ul, 0x100ul, 0x101ul, 0x103ul, 0x104ul}) {
        UCHAR value[512];
        ULONG type = 0x5555, length = 0x5555;
        Record(ExQueryNonVolatileSetting(index, &type, value, sizeof(value), &length));
        Record(type);
        Record(length);
    }
}

void CheckSettingStatuses() {
    UCHAR value[512];
    ULONG type = 0x5555, length = 0x5555;
    // Indexes that name no setting.
    for (ULONG index : {0x13ul, 0x50ul, 0xFFul, 0x105ul, 0x1FFul, 0x10000ul})
        Record(ExQueryNonVolatileSetting(index, &type, value, sizeof(value), &length));
    // The encrypted section and the whole EEPROM.
    for (ULONG index : {0xFFFEul, 0xFFFFul}) {
        type = length = 0x5555;
        Record(ExQueryNonVolatileSetting(index, &type, value, sizeof(value), &length));
        Record(type);
        Record(length);
    }
    // Room for less than the setting: the language in two bytes, a time zone name in three, the whole EEPROM in a hundred.
    struct REQUEST {
        ULONG Index, Room;
    };
    constexpr REQUEST REQUESTS[] = {{0x7, 2}, {0x1, 3}, {0xFFFF, 100}, {0x7, 0}};
    for (const REQUEST &request : REQUESTS) {
        type = length = 0x5555;
        Record(ExQueryNonVolatileSetting(request.Index, &type, value, request.Room, &length));
        Record(length);
    }
}

// A check of its own: the one call, for a kernel that does not take it.
void CheckSettingNoLengthPointer() {
    ULONG value = 0x5555, type = 0x5555;
    Record(ExQueryNonVolatileSetting(0x7, &type, &value, sizeof(value), nullptr));
    Record(type);
}

// --- The pool

void CheckPoolBlockSizes() {
    constexpr ULONG TAG = 0x666E6F43;
    for (ULONG bytes : {1ul, 8ul, 100ul, 2000ul, 4000ul, 5000ul, 0x10000ul}) {
        PVOID block = ExAllocatePoolWithTag(bytes, TAG);
        Record(block ? ExQueryPoolBlockSize(block) : 0xFFFFFFFF);
        if (block)
            ExFreePool(block);
    }
    PVOID untagged = ExAllocatePool(24);
    Record(untagged ? ExQueryPoolBlockSize(untagged) : 0xFFFFFFFF);
    if (untagged)
        ExFreePool(untagged);
}

// --- Cryptography

// Room for any of the kernel's hash, key and cipher states.
constexpr ULONG CRYPTO_STATE_BYTES = 512;

// Five result words for a digest's twenty bytes, the first byte in the first word's high bits, as digests are printed.
void RecordDigestBytes(const UCHAR *digest) {
    for (ULONG word = 0; word < 5; word++) {
        Record(static_cast<ULONG>(digest[word * 4]) << 24 | static_cast<ULONG>(digest[word * 4 + 1]) << 16 | static_cast<ULONG>(digest[word * 4 + 2]) << 8 |
               digest[word * 4 + 3]);
    }
}

void CheckShaKnownAnswers() {
    alignas(8) UCHAR state[CRYPTO_STATE_BYTES];
    UCHAR digest[20];
    UCHAR letters[200];
    std::memset(letters, 'a', sizeof(letters));

    // "abc", nothing, and 200 times "a" added in two pieces.
    XcSHAInit(state);
    XcSHAUpdate(state, reinterpret_cast<const UCHAR *>("abc"), 3);
    XcSHAFinal(state, digest);
    RecordDigestBytes(digest);
    XcSHAInit(state);
    XcSHAFinal(state, digest);
    RecordDigestBytes(digest);
    XcSHAInit(state);
    XcSHAUpdate(state, letters, 70);
    XcSHAUpdate(state, letters + 70, 130);
    XcSHAFinal(state, digest);
    RecordDigestBytes(digest);
}

void CheckHmacLongKey() {
    UCHAR digest[20], other[20];
    UCHAR key[80];

    // RFC 2202's first case, whole and with its data in two pieces; its sixth, whose key is longer than a block.
    std::memset(key, 0x0B, 20);
    XcHMAC(key, 20, reinterpret_cast<const UCHAR *>("Hi There"), 8, nullptr, 0, digest);
    RecordDigestBytes(digest);
    XcHMAC(key, 20, reinterpret_cast<const UCHAR *>("Hi "), 3, reinterpret_cast<const UCHAR *>("There"), 5, other);
    Record(std::memcmp(digest, other, 20) == 0);
    std::memset(key, 0xAA, 80);
    const char *text = "Test Using Larger Than Block-Size Key - Hash Key First";
    XcHMAC(key, 80, reinterpret_cast<const UCHAR *>(text), std::strlen(text), nullptr, 0, digest);
    RecordDigestBytes(digest);

    // A key of 65 bytes, and its first 64 alone.
    for (ULONG i = 0; i < 65; i++)
        key[i] = static_cast<UCHAR>(i + 1);
    XcHMAC(key, 65, reinterpret_cast<const UCHAR *>("abc"), 3, nullptr, 0, digest);
    RecordDigestBytes(digest);
    XcHMAC(key, 64, reinterpret_cast<const UCHAR *>("abc"), 3, nullptr, 0, other);
    Record(std::memcmp(digest, other, 20) == 0);
}

void CheckRc4KnownAnswers() {
    alignas(8) UCHAR state[CRYPTO_STATE_BYTES];
    UCHAR text[16];

    // The two short published examples; the second's text in two calls.
    std::memset(text, 0, sizeof(text));
    std::memcpy(text, "Plaintext", 9);
    XcRC4Key(state, 3, reinterpret_cast<const UCHAR *>("Key"));
    XcRC4Crypt(state, 9, text);
    RecordBytes(text, 12, 3);
    std::memset(text, 0, sizeof(text));
    std::memcpy(text, "pedia", 5);
    XcRC4Key(state, 4, reinterpret_cast<const UCHAR *>("Wiki"));
    XcRC4Crypt(state, 2, text);
    XcRC4Crypt(state, 3, text + 2);
    RecordBytes(text, 8, 2);
}

void CheckDesKnownAnswers() {
    constexpr ULONG DES = 0, TRIPLE_DES = 1, DECRYPT = 0, ENCRYPT = 1;
    alignas(8) UCHAR table[CRYPTO_STATE_BYTES];
    UCHAR key[24] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    UCHAR plain[16], cipher[16], back[16];
    std::memcpy(plain, "Now is the time ", 16);
    std::memcpy(key + 8, key, 8);
    std::memcpy(key + 16, key, 8);

    // One block, there and back; the same with the key three times, which is the same cipher.
    XcKeyTable(DES, table, key);
    XcBlockCrypt(DES, cipher, plain, table, ENCRYPT);
    RecordBytes(cipher, 8, 2);
    XcBlockCrypt(DES, back, cipher, table, DECRYPT);
    Record(std::memcmp(back, plain, 8) == 0);
    UCHAR feedback[8] = {};
    std::memset(cipher, 0, sizeof(cipher));
    XcBlockCryptCBC(DES, 16, cipher, plain, table, ENCRYPT, feedback);
    RecordBytes(cipher, 16, 4);
    RecordBytes(feedback, 8, 2);
    XcKeyTable(TRIPLE_DES, table, key);
    XcBlockCrypt(TRIPLE_DES, cipher, plain, table, ENCRYPT);
    RecordBytes(cipher, 8, 2);
    XcBlockCrypt(TRIPLE_DES, back, cipher, table, DECRYPT);
    Record(std::memcmp(back, plain, 8) == 0);

    // Key parity.
    UCHAR parity[8] = {0x00, 0x01, 0x02, 0x03, 0xFE, 0xFF, 0x80, 0x7F};
    XcDESKeyParity(parity, 8);
    RecordBytes(parity, 8, 2);
}

void CheckUpdateCryptoOutput() {
    constexpr ULONG ENTRIES = 16;
    static PVOID replacements[2 * ENTRIES]; // the routines to put in: none
    static ULONG output[2 * ENTRIES];       // what the kernel hands back, in twice the room
    for (ULONG &word : output)
        word = 0xAAAAAAAA;
    XcUpdateCrypto(reinterpret_cast<CRYPTO_VECTOR *>(replacements), reinterpret_cast<PUCHAR>(output));
    ULONG written = 0, kernelAddresses = 0, zeros = 0;
    for (ULONG i = 0; i < ENTRIES; i++) {
        if (output[i] != 0xAAAAAAAA)
            written++;
        if (output[i] >= 0x80000000 && output[i] < 0x90000000)
            kernelAddresses++;
        if (output[i] == 0)
            zeros++;
    }
    Record(written);
    Record(kernelAddresses);
    Record(zeros);
    Record(output[ENTRIES] == 0xAAAAAAAA);

    // The first three entries are the hash's routines: "abc" through them, when they are addresses in the kernel.
    if (kernelAddresses == ENTRIES) {
        alignas(8) UCHAR state[CRYPTO_STATE_BYTES];
        UCHAR digest[20];
        reinterpret_cast<void(NTAPI *)(PUCHAR)>(output[0])(state);
        reinterpret_cast<void(NTAPI *)(PUCHAR, const UCHAR *, ULONG)>(output[1])(state, reinterpret_cast<const UCHAR *>("abc"), 3);
        reinterpret_cast<void(NTAPI *)(PUCHAR, PUCHAR)>(output[2])(state, digest);
        RecordDigestBytes(digest);
    }
}

const CHECK CHECKS[] = {
    {"av.gpu_state_at_entry",
     "master_enable,master_interrupt_enable,fifo_interrupt_enable,fifo_caches,graphics_interrupt_enable,timer_interrupt_enable,crtc_interrupt_enable,"
     "crtc_configuration,dac_general_control,frame_buffer_configuration",
     CheckGpuStateAtEntry},
    {"hal.boot_smc_video_mode", "as_32_bits,low_byte", CheckBootVideoMode},
    {"xbox.hardware_info", "flags,gpu_revision,mcp_revision,bytes_after", CheckHardwareInfo},
    {"xbox.kernel_version", "major,minor,build,qfe,debugger_enabled,debugger_not_present", CheckKernelVersion},
    {"hal.queries",
     "reset_or_shutdown_pending,vector_line_1,irql_line_1,vector_line_3,irql_line_3,vector_line_14,irql_line_14,tray_status,tray_state,"
     "cache_pages",
     CheckHalQueries},
    {"hal.tray_state.no_count_pointer", "status,tray_state", CheckTrayStateNoCountPointer},
    {"hal.pci_space.reads", "host_bridge_id,isa_bridge_id,gpu_id,one_byte,two_bytes,three_bytes,empty_slot_id", CheckPciSpaceReads},
    {"hal.smbus.reads", "eeprom_byte_status,eeprom_word_status,no_device_status,no_device_value", CheckSmbusReads},
    {"ex.nonvolatile_setting.sizes",
     "time_zone_bias_status,time_zone_bias_type,time_zone_bias_length,time_zone_name_status,time_zone_name_type,time_zone_name_length,language_status,"
     "language_type,language_length,video_flags_status,video_flags_type,video_flags_length,misc_flags_status,misc_flags_type,misc_flags_length,"
     "dvd_region_status,dvd_region_type,dvd_region_length,serial_number_status,serial_number_type,serial_number_length,network_address_status,"
     "network_address_type,network_address_length,video_region_status,video_region_type,video_region_length,game_region_status,game_region_type,"
     "game_region_length",
     CheckSettingSizes},
    {"ex.nonvolatile_setting.statuses",
     "index_13,index_50,index_ff,index_105,index_1ff,index_10000,encrypted_section_status,encrypted_section_type,encrypted_section_length,"
     "whole_status,whole_type,whole_length,language_room_2_status,language_room_2_length,name_room_3_status,name_room_3_length,whole_room_100_status,"
     "whole_room_100_length,language_room_0_status,language_room_0_length",
     CheckSettingStatuses},
    {"ex.nonvolatile_setting.no_length_pointer", "status,type", CheckSettingNoLengthPointer},
    {"ex.pool.block_sizes", "bytes_1,bytes_8,bytes_100,bytes_2000,bytes_4000,bytes_5000,bytes_65536,untagged_24", CheckPoolBlockSizes},
    {"xc.sha.known_answers",
     "abc_0,abc_1,abc_2,abc_3,abc_4,empty_0,empty_1,empty_2,empty_3,empty_4,two_pieces_0,two_pieces_1,two_pieces_2,two_pieces_3,two_pieces_4",
     CheckShaKnownAnswers},
    {"xc.hmac.long_key",
     "case_1_0,case_1_1,case_1_2,case_1_3,case_1_4,two_pieces_same,key_80_0,key_80_1,key_80_2,key_80_3,key_80_4,key_65_0,key_65_1,key_65_2,key_65_3,"
     "key_65_4,key_65_same_as_first_64",
     CheckHmacLongKey},
    {"xc.rc4.known_answers", "key_bytes_0,key_bytes_4,key_bytes_8,wiki_bytes_0,wiki_bytes_4", CheckRc4KnownAnswers},
    {"xc.des.known_answers",
     "des_bytes_0,des_bytes_4,des_decrypts,cbc_bytes_0,cbc_bytes_4,cbc_bytes_8,cbc_bytes_12,cbc_feedback_0,cbc_feedback_4,triple_bytes_0,triple_bytes_4,"
     "triple_decrypts,parity_bytes_0,parity_bytes_4",
     CheckDesKnownAnswers},
    {"xc.update_crypto.output",
     "entries_written,kernel_addresses,zero_entries,seventeenth_untouched,abc_0,abc_1,abc_2,abc_3,abc_4", CheckUpdateCryptoOutput},
};

} // namespace

void CaptureEntryState() {
    for (ULONG i = 0; i < ENTRY_REGISTER_COUNT; i++)
        EntryRegisters[i] = *reinterpret_cast<volatile ULONG *>(GPU_BASE + ENTRY_REGISTERS[i]);
}

const CHECK_BLOCK SystemChecks = {CHECKS, sizeof(CHECKS) / sizeof(CHECKS[0])};

} // namespace conformance
