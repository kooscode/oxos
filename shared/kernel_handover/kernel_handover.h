// Kernel hand-over (spec/oxos_internal/54 §3-§4, spec/oxos_internal/55): an OXOS BIOS image's payload (the kernel stream, the key block and the splash, as
// netboot uses it: spec/oxos_internal/09 §4) checked and unpacked into staging memory, and the trampoline (handover_trampoline.S) that gives the console to
// the image's kernel. Two callers: the kernel in flash (Kernel From Disk, kernel/src/titles/kernel_from_disk.cpp, boot-only) and oxos_loader.xbe, which
// starts OXOS from a running stock kernel. Header-only, so the kernel builds it into its boot-only code. The caller allocates the staging memory (STAGE_LOW to
// STAGE_HIGH, physically contiguous), fills in its own part of the record, stops the devices (bus_masters.h) and calls EnterTrampoline.
#pragma once

#include <c_library.h>
#include <inflate/inflate.h>

namespace oxos::kernel_handover {

// --- The image (tools/mkbios.py)

constexpr uint32_t MAX_IMAGE = 0x100000;                              // the largest image read (1 MB)
constexpr uint32_t PAYLOAD_OFFSET = 0x6000, PAYLOAD_MAGIC = 0x504B584F; // 'OXKP': the payload header
constexpr uint32_t VERSION_OFFSET = 0x6020, VERSION_MAGIC = 0x564B584F; // 'OXKV': the version record (spec 54 §6)

// The image's version record.
struct IMAGE_VERSION_RECORD {
    uint32_t Magic;      // 'OXKV'
    char Text[16];       // "0.6.7", "0.6.7+s", "DEV", NUL-padded
    uint32_t Stamp;      // its kernel's PE TimeDateStamp
    uint32_t Reserved[2];
};

// What ReadImage found in an image: where its parts are, its version and kernel stamp.
struct IMAGE {
    const uint8_t *Data;   // the image as read (the caller keeps it until StageImage returns)
    uint32_t Size;         // its bytes
    uint32_t KernelOffset; // the kernel's deflate stream
    uint32_t Packed;       // the stream's bytes
    uint32_t KernelSize;   // the kernel unpacked
    uint32_t KeysOffset;   // the key block (spec/stock/01 §1, §5)
    uint32_t KeysSize;
    uint32_t SplashOffset; // the splash ("XKSPLASH", version 2) when SplashSize is not 0
    uint32_t SplashSize;
    char Version[17];      // the version record's text, NUL-terminated
    uint32_t Stamp;        // the version record's kernel stamp
};

// Why an image cannot be handed the console.
enum class Problem {
    NONE,
    NOT_OXOS,  // no payload header, or one that does not fit the image
    TOO_OLD,   // no version record: built before Kernel From Disk, its kernel cannot take the record
    NO_UNPACK, // the kernel stream does not unpack to a kernel image at KERNEL_BASE
};

// --- The record the image's kernel is handed (KernelEntry's third argument; spec 54 §4)

constexpr uint32_t RECORD_MAGIC = 0x464B584F; // 'OXKF'
constexpr uint32_t RECORD_VERSION = 1;
constexpr uint32_t RECORD_BUTTONS_CHECKED = 1; // Flags: X and B were checked at power-on (neither held); without it the kernel checks them itself
constexpr uint32_t RECORD_LOADER = 2;          // Flags: the OXOS Loader (spec/oxos_internal/55) handed over: the kernel acts as the kernel in flash
constexpr uint32_t RECORD_STARTED_BY_LOADER = 4; // Flags: the OXOS Loader started OXOS at this power-on (itself, or through Kernel From Disk after it): the BIOS in
                                                 // flash is not OXOS, and the stock dashboard is never started (a softmod's exploit would run under OXOS)

struct RECORD {
    uint32_t Magic;          // 'OXKF'
    uint32_t Self;           // its own physical address (a check against a stray third argument)
    uint32_t Version;        // RECORD_VERSION
    uint32_t Flags;          // RECORD_*
    uint32_t BootFlags;      // the SMC's power-on reason as the handing kernel read it (the kernel's hardware::chipset::BootFlags); 0: a plain power-on
    char FlashedVersion[24]; // who handed the console over, for the kernel's log: the flashed kernel's version label, or the loader and its kernel's version
    uint32_t ScreenPhysical; // a frame still on screen for the kernel to continue from (0: none; the screen is off)
    uint32_t ScreenBytes;
    uint32_t DisplayMode;    // with the frame: the last full mode change's mode word and its CR25 bits (the kernel's hardware::video::GetDisplayState)
    uint32_t DisplayCr25;
};

// --- The staging memory (spec 54 §4)

constexpr uint32_t STAGE_LOW = 0x01000000, STAGE_HIGH = 0x03FFFFFF; // above 16 MB: away from everything the copies write (0x2000, 0xF000, 0x10000 + the
                                                                    // kernel, 0xC00000 + the splash) and from the 2BL's area at 0x400000 the kernel erases
constexpr uint32_t STAGE_PAGE2 = 0x1000, STAGE_KEYS = 0x2000, STAGE_RECORD = 0x2400, STAGE_KERNEL = 0x3000;
constexpr uint32_t TRAMPOLINE_CODE = 0x100;
constexpr uint32_t KERNEL_PHYSICAL = 0x10000, KERNEL_BASE = 0x80010000, KERNEL_MAX = 0x200000;
constexpr uint32_t SPLASH_RAM = 0x00C00000, SPLASH_RAM_MAX = 0x40000;      // where the 2BL puts the splash (boot/bl.cpp BlCopySplash)
constexpr uint32_t SPLASH_RECORD = 0x380, SPLASH_RECORD_MAGIC = 0x5053584F; // 'OXSP' in page 2: the splash's place and size
// A named array (not a literal), so the kernel keeps it in the boot-only data it includes this header into (spec/oxos_internal/18).
constexpr char SPLASH_MAGIC[] = "XKSPLASH";

// Page 0 of the staging memory, read by the trampoline (handover_trampoline.S lists the offsets).
struct TRAMPOLINE_PARAMETERS {
    uint32_t Entry, Keys, Record, CopyCount;
    struct {
        uint32_t Source, Destination, Bytes;
    } Copies[4];
    uint32_t Pad[(0x80 - 0x10 - 4 * 12) / 4];
    uint64_t Gdt[3];
    uint16_t GdtLimit;
    uint32_t GdtBase;
} __attribute__((packed));
static_assert(__builtin_offsetof(TRAMPOLINE_PARAMETERS, Gdt) == 0x80 && __builtin_offsetof(TRAMPOLINE_PARAMETERS, GdtLimit) == 0x98);

inline uint32_t RoundUp(uint32_t Value, uint32_t To) {
    return (Value + To - 1) & ~(To - 1);
}

// The splash in the image's boot bank (payload words 6 and 7), as boot/bl.cpp BlSplashSize accepts it: "XKSPLASH", version 2, the scene's length. 0: none.
inline uint32_t FindImageSplash(const uint8_t *Data, uint32_t Size, uint32_t &Offset) {
    auto payload = (const uint32_t *)(Data + PAYLOAD_OFFSET);
    Offset = payload[6];
    uint32_t room = payload[7];
    if (!Offset || Offset < PAYLOAD_OFFSET + 0x40 || Offset >= Size || room > Size - Offset || room < 20)
        return 0;
    if (memcmp(Data + Offset, SPLASH_MAGIC, 8) || *(const uint32_t *)(Data + Offset + 8) != 2)
        return 0;
    uint32_t size = 20 + *(const uint32_t *)(Data + Offset + 12);
    return size <= room && size <= SPLASH_RAM_MAX ? size : 0;
}

// Image filled in from Data: an OXOS BIOS image (a payload header that fits it) with a version record, else the problem.
inline Problem ReadImage(const uint8_t *Data, uint32_t Size, IMAGE &Image) {
    memset(&Image, 0, sizeof(Image));
    if (Size < 0x40000)
        return Problem::NOT_OXOS;
    auto payload = (const uint32_t *)(Data + PAYLOAD_OFFSET);
    auto version = (const IMAGE_VERSION_RECORD *)(Data + VERSION_OFFSET);
    Image.Data = Data;
    Image.Size = Size;
    Image.KernelOffset = payload[1];
    Image.Packed = payload[2];
    Image.KernelSize = payload[3];
    Image.KeysOffset = payload[4];
    Image.KeysSize = payload[5];
    if (payload[0] != PAYLOAD_MAGIC || Image.KernelOffset >= Size || Image.Packed > Size - Image.KernelOffset || !Image.KernelSize ||
        Image.KernelSize > KERNEL_MAX || Image.KeysOffset >= Size || Image.KeysSize > 0x400 || Image.KeysSize > Size - Image.KeysOffset)
        return Problem::NOT_OXOS;
    // Images from before Kernel From Disk have no version record: their kernels cannot take the hand-over record.
    if (version->Magic != VERSION_MAGIC)
        return Problem::TOO_OLD;
    memcpy(Image.Version, version->Text, sizeof(version->Text));
    Image.Version[sizeof(version->Text)] = 0;
    Image.Stamp = version->Stamp;
    Image.SplashSize = FindImageSplash(Data, Size, Image.SplashOffset);
    return Problem::NONE;
}

// The staging memory an image needs: page 0 the trampoline's parameters, code and stack; page 1 the new page 2 (physical 0x2000: the 2BL's records); then the
// key block, the record, the kernel image and the splash.
inline uint32_t GetStageSize(const IMAGE &Image) {
    return STAGE_KERNEL + RoundUp(Image.KernelSize, 0x1000) + RoundUp(Image.SplashSize, 0x1000);
}

// The record in staged memory.
inline RECORD &GetStagedRecord(uint8_t *Stage) {
    return *(RECORD *)(Stage + STAGE_RECORD);
}

// The image unpacked into Stage (GetStageSize bytes at physical StagePhysical) with everything the trampoline needs: its parameters and code (Trampoline, the
// bytes between OxosHandoverTrampolineStart and OxosHandoverTrampolineEnd), the copies, page 2 and the record's Magic, Self and Version (the caller fills in
// the rest). Problem::NO_UNPACK when the kernel stream does not unpack to a kernel image at KERNEL_BASE.
inline Problem StageImage(const IMAGE &Image, uint8_t *Stage, uint32_t StagePhysical, const uint8_t *Trampoline, uint32_t TrampolineSize) {
    memset(Stage, 0, STAGE_KERNEL);
    oxos::inflate::Inflater s = {Image.Data + Image.KernelOffset, Image.Packed, 0, 0, 0, Stage + STAGE_KERNEL, Image.KernelSize, 0, false};
    bool inflated = oxos::inflate::Inflate(s) && s.OutPos == Image.KernelSize;
    const uint8_t *kernel = Stage + STAGE_KERNEL;
    uint32_t nt = inflated ? *(const uint32_t *)(kernel + 0x3C) : 0;
    if (!inflated || nt > Image.KernelSize - 0x60 || *(const uint32_t *)(kernel + nt) != 0x4550 || *(const uint32_t *)(kernel + nt + 0x34) != KERNEL_BASE)
        return Problem::NO_UNPACK;
    uint32_t entry = KERNEL_BASE + *(const uint32_t *)(kernel + nt + 0x28);
    memcpy(Stage + STAGE_KEYS, Image.Data + Image.KeysOffset, Image.KeysSize);
    uint32_t splashStage = STAGE_KERNEL + RoundUp(Image.KernelSize, 0x1000);
    if (Image.SplashSize)
        memcpy(Stage + splashStage, Image.Data + Image.SplashOffset, Image.SplashSize);

    // Page 2 for the image's kernel: the 2BL's records are diagnostics (zero: none), the splash record points at the splash copy (boot/bl.cpp BlCopySplash).
    auto page2 = (uint32_t *)(Stage + STAGE_PAGE2 + SPLASH_RECORD);
    page2[0] = SPLASH_RECORD_MAGIC;
    page2[1] = SPLASH_RAM;
    page2[2] = Image.SplashSize;

    RECORD &record = GetStagedRecord(Stage);
    record.Magic = RECORD_MAGIC;
    record.Self = StagePhysical + STAGE_RECORD;
    record.Version = RECORD_VERSION;

    auto p = (TRAMPOLINE_PARAMETERS *)Stage;
    p->Entry = entry;
    p->Keys = StagePhysical + STAGE_KEYS;
    p->Record = StagePhysical + STAGE_RECORD;
    p->Copies[0] = {StagePhysical + STAGE_KERNEL, KERNEL_PHYSICAL, Image.KernelSize};
    p->Copies[1] = {StagePhysical + STAGE_PAGE2, 0x2000, 0x1000};
    p->CopyCount = 2;
    if (Image.SplashSize)
        p->Copies[p->CopyCount++] = {StagePhysical + splashStage, SPLASH_RAM, Image.SplashSize};
    p->Gdt[0] = 0;
    p->Gdt[1] = 0x00CF9A000000FFFFULL; // 0x08: flat 32-bit code
    p->Gdt[2] = 0x00CF92000000FFFFULL; // 0x10: flat data
    p->GdtLimit = sizeof(p->Gdt) - 1;
    p->GdtBase = StagePhysical + 0x80;
    memcpy(Stage + TRAMPOLINE_CODE, Trampoline, TrampolineSize);
    return Problem::NONE;
}

// True when one of the staged copies writes into the physical range [Start, Start + Bytes) (a frame on screen that would be overwritten).
inline bool CopiesWriteInto(const uint8_t *Stage, uint32_t Start, uint32_t Bytes) {
    auto p = (const TRAMPOLINE_PARAMETERS *)Stage;
    for (uint32_t i = 0; i < p->CopyCount; i++) {
        if (p->Copies[i].Destination < Start + Bytes && Start < p->Copies[i].Destination + p->Copies[i].Bytes)
            return true;
    }
    return false;
}

#if defined(__i386__)
// The console to the staged kernel. Interrupts must be off and the devices stopped. The staging's first 4 MB region is mapped at its own address (a 4 MB
// page in the current page directory, through its self-map at 0xC0300000, which the stock kernel and OXOS's both have: spec/stock/01 §4), so the trampoline
// keeps running when it turns paging off; then the trampoline, which never returns.
[[noreturn]] inline void EnterTrampoline(uint32_t StagePhysical) {
    ((volatile uint32_t *)0xC0300000)[StagePhysical >> 22] = (StagePhysical & 0xFFC00000) | 0xE3;
    __asm__ volatile("movl %%cr3, %%eax\n\tmovl %%eax, %%cr3" ::: "eax", "memory");
    auto trampoline = (void (*)(uint32_t))(StagePhysical + TRAMPOLINE_CODE);
    trampoline(StagePhysical);
    for (;;) {
        // Not reached: the trampoline enters the image's kernel.
    }
}
#endif

} // namespace oxos::kernel_handover

// The trampoline's code (handover_trampoline.S), copied into the staging memory by StageImage's caller.
extern "C" uint8_t OxosHandoverTrampolineStart[], OxosHandoverTrampolineEnd[];
