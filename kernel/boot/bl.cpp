// Open BIOS image: the 2BL's C part, running from RAM at 0x400000 (spec/stock/01 §5). It does what the reference 2BL does for the kernel, as observed at the
// kernel's entry point:
//   - the kernel image, decompressed to physical 0x10000 (it runs at 0x80010000);
//   - a page directory at 0xF000: 0-256 MB identity-mapped and again at 0x80000000 with 4 MB pages, entry 0x300 mapping the directory itself, the NV2A
//     registers (0xFD000000, 16 MB) uncached, the top 4 MB (flash);
//   - CR4 = PSE | OSFXSR | OSXMMEXCPT, CR3 = 0xF000, CR0 = PG | WP | NE | ET | PE;
//   - KernelEntry(arg0, keys) called with cdecl. arg0 = 'OXOS' marks our key block (spec/stock/01 §1): no EEPROM key but the EEPROM HMAC states taken from
//     XboxDev/cromwell at build time, and the retail certificate key.
#include "bl.h"
#include <inflate/inflate.h>

using oxos::inflate::Inflate;
using oxos::inflate::Inflater;


// The boot splash, copied into RAM for the kernel (spec/oxos_internal/00_boot_splash.md): "XKSPLASH" header (20 bytes)
// + vector scene, at SPLASH_RAM, described by the record at SPLASH_RECORD (in page 2, free at this point, next to the
// pad calibration record at 0x2300). The kernel decodes it from RAM: decoding it straight from flash, byte by byte over LPC while the kernel runs, coincided
// with bits of RAM changing on a Modxo console (2026-10-28).
constexpr ULONG SPLASH_RAM = 0x00C00000, SPLASH_RAM_MAX = 0x40000, SPLASH_RECORD = 0x2380, SPLASH_RECORD_MAGIC = 0x5053584F;
constexpr ULONG SPLASH_BANK1 = 0xFFF40000, SPLASH_HEADER = 20;

constexpr ULONG BANK = 0xFFFC0000, PAYLOAD = BANK + PAYLOAD_OFFSET, BOOT_MAGIC = 0x534F584F;
constexpr ULONG KERNEL_PHYS = 0x10000, PAGE_DIRECTORY = 0xF000;

static UCHAR BlKeys[1024];

extern "C" void *memcpy(void *d, const void *s, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        ((UCHAR *)d)[i] = ((const UCHAR *)s)[i];
    return d;
}

extern "C" void *memset(void *d, int c, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        ((UCHAR *)d)[i] = (UCHAR)c;
    return d;
}

// --- Helpers
[[noreturn]] static void BlFail(UCHAR code) {
    BlPost(code);
    for (;;)
        __asm__ volatile("cli; hlt");
}

// Port I/O.
static inline void BlOut8(unsigned short port, UCHAR v) {
    __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port));
}

static inline void BlOut16(unsigned short port, unsigned short v) {
    __asm__ volatile("outw %0, %1" ::"a"(v), "Nd"(port));
}

static inline UCHAR BlIn8(unsigned short port) {
    UCHAR v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline unsigned short BlIn16(unsigned short port) {
    unsigned short v;
    __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static inline void BlOut32(unsigned short port, ULONG v) {
    __asm__ volatile("outl %0, %1" ::"a"(v), "Nd"(port));
}

static inline ULONG BlIn32(unsigned short port) {
    ULONG v;
    __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

// PCI configuration space (mechanism 1, bus 0).
static ULONG BlPciRead(ULONG Device, ULONG Register) {
    BlOut32(0xCF8, 0x80000000 | Device << 11 | Register);
    return BlIn32(0xCFC);
}

static void BlPciWrite(ULONG Device, ULONG Register, ULONG Value) {
    BlOut32(0xCF8, 0x80000000 | Device << 11 | Register);
    BlOut32(0xCFC, Value);
}

// An NV2A register (the GPU's registers at 0xFD000000).
static volatile ULONG &BlNv(ULONG Offset) {
    return *(volatile ULONG *)(0xFD000000 + Offset);
}

// The reference's TSC wait: end = start + Ticks (64-bit); stop when the high half passes the end's high half, or when it is not below it and the low half has
// reached the end's low half.
[[gnu::noinline]] static void BlTscWait(ULONG Ticks) {
    ULONG lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    ULONG endLo = lo + Ticks, endHi = hi + (endLo < lo ? 1 : 0);
    do
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    while (!(hi > endHi) && lo < endLo);
}

// --- SMC start-up challenge (spec/stock/01 §5). On a console the SMC (SMBus slave 0x20) holds four challenge bytes in
// registers 0x1C-0x1F at power-on and expects the boot loader to answer in registers 0x20 and 0x21 within a few seconds; without an answer it resets the
// console and flashes the LED red and green. The retail 2BL answers it, so ours must. Answer and SMBus sequence as in XboxDev/cromwell's
// boot_rom/2bPicResponseAction.c (GPL-2.0).
constexpr unsigned short SMB = 0xC000; // MCPX SMBus host: status, control +2, address +4, data +6, command +8

// One SMBus byte transfer with the device at Slave (its write address); returns the byte read (Read), 0 for a write, -1 on failure after Attempts tries.
// Bounded, so a console without an answering device (or an emulator) still boots.
static int BlSmbusTransfer(UCHAR Slave, bool Read, UCHAR Register, UCHAR Value, int Attempts) {
    for (ULONG spin = 0; (BlIn16(SMB) & 0x0800) && spin < 1000000; spin++) {
        // Wait while another master is using the bus (bounded).
    }
    for (int retry = 0; retry < Attempts; retry++) {
        BlOut8(SMB + 4, Read ? Slave | 1 : Slave);
        BlOut8(SMB + 8, Register);
        if (!Read)
            BlOut8(SMB + 6, Value);
        BlOut16(SMB, 0xFFFF); // clear earlier status
        BlOut8(SMB + 2, Read ? 0x0A : 0x1A);
        UCHAR status = 0;
        for (ULONG spin = 0; !(status & 0x36) && spin < 1000000; spin++)
            status = BlIn8(SMB);
        if (status & 0x10)
            return Read ? BlIn8(SMB + 6) : 0;
    }
    return -1;
}

// One SMBus byte transfer with the SMC (slave 0x20), 400 tries.
static int BlSmcTransfer(bool Read, UCHAR Register, UCHAR Value) {
    return BlSmbusTransfer(0x20, Read, Register, Value, 400);
}

// The console is a 1.6: the X-codes set it up with the 1.6 program, and the 2BL checks and calibrates it as the 5838 2BL does (spec/oxos_internal/28 §5).
// A universal image's 2BL decides as its X-codes do, by the GPU's revision (boot/universal_layout.h): no SMBus traffic before the SMC's challenge is
// answered, which the SMC of early consoles answers with a reset (the 1.0 debug kit, 2026-12-08). The 1.6 build knows it.
#if XK_UNIVERSAL
#include "universal_layout.h"
static bool BlIs16;
static bool BlHas16Gpu() {
    return (BlNv(0) & 0xF0) == XK_GPU_REVISION_16;
}
#elif defined(MCPXREVD5)
constexpr bool BlIs16 = true;
#else
constexpr bool BlIs16 = false;
#endif

static void BlAnswerSmcChallenge() {
    int c[4];
    for (int i = 0; i < 4; i++) {
        if ((c[i] = BlSmcTransfer(true, (UCHAR)(0x1C + i), 0)) < 0)
            return;
    }
    UCHAR b1 = 0x33, b2 = 0xED;
    UCHAR b3 = (UCHAR)((c[0] << 2) ^ (c[1] + 0x39) ^ (c[2] >> 2) ^ (c[3] + 0x63));
    UCHAR b4 = (UCHAR)((c[0] + 0x0B) ^ (c[1] >> 2) ^ (c[2] + 0x1B));
    for (int n = 0; n < 4; n++) {
        b1 = (UCHAR)(b1 + (b2 ^ b3));
        b2 = (UCHAR)(b2 + (b1 ^ b4));
    }
    BlSmcTransfer(false, 0x20, b1);
    BlSmcTransfer(false, 0x21, b2);
    BlSmcTransfer(false, 0x01, 0); // as the reference does after the answer
}

// --- Chipset and GPU set-up after the challenge (spec/stock/01 §5), as XboxDev/cromwell's 2BL does
// (boot_rom/2bBootStartBios.c, GPL-2.0): the X-codes leave the NV2A's second memory configuration register, the AGP bridge and the top of memory unset. Without
// them the GPU reads RAM with the wrong layout (a screen of banded noise on hardware); xemu ignores these registers.

// The memory size is decided before this (boot/start.S, the retail X-codes' probe, spec 22 §6.3). An earlier OXOS probe that wrote 0x100204 = 0x11338000 on a
// 1.4 console stopped it in the memory manager (2026-10-22): that row is for eight smaller chips, not the four 128 Mbit chips of a retail 64 MB console, which
// keep 0x11448000.

// Bridge chip (device 1) and host set-up in the reference 2BL's order (spec/stock/21 §2): BlMain does step 1 (device 1 register 0x80 byte 0 = 0x02, the MCPX
// boot ROM off), the SMC challenge with step 5 (register 0x8C = 0x40000000: bit 30, which the IDE controller and the NIC need; without it both read 0xFFFFFFFF
// on a 1.4 console) and the pad calibration (BlPadCalibrate) before this.
static void BlSetUpChipset() {
    // Steps 8-11: AGP, bridge (bus 0 device 1) and host (device 0) enables, then the host's register 0x6C toggled.
    BlPciWrite(1, 0x54, BlPciRead(1, 0x54) | 0x88000000);
    BlPciWrite(0, 0x64, BlPciRead(0, 0x64) | 0x88000000);
    ULONG v = BlPciRead(0, 0x6C); // leaves 0xCF8 selecting device 0, register 0x6C
    BlOut32(0xCFC, v & ~1u);
    BlOut32(0xCFC, v);
    BlPciWrite(0, 0x80, 0x100);
    // Step 12: on MCPX revision D1 and later, device 1 register 0xC8 = 0x8F00 (the revision byte read as a byte cycle).
    BlOut32(0xCF8, 0x80000000 | 1 << 11 | 0x08);
    if (BlIn8(0xCFC) >= 0xD1)
        BlPciWrite(1, 0xC8, 0x8F00);
    // Not written here, as in the retail 2BLs (spec/stock/21 §2, spec/stock/22 §6.3): the NV2A memory configuration PFB 0x100200 / 0x100204 and the host
    // bridge's top of memory 0x84. The memory-size probe sets them (boot/start.S; a retail 64 MB console: 0x03070003, 0x11448000, 64 MB); overwriting them with
    // cromwell's 128 MB values (as earlier OXOS images did) gave the GPU the wrong memory layout: a scrambled picture on 1.4 and 1.x consoles.
}

// --- The GPU core clock

// The GPU core clock: NVPLL coefficients (NV2A 0x680500) and the PLL coefficient select (0x68050C). The X-codes write 0x00011C01 (M 1, N 28, P 1: 233 MHz),
// then 0x000A0400. On some cold boots the 2BL finds other values:
// - NVPLL 0x0006F3FF (0.25 MHz) with the select right: titles crawl, no vertical-blank interrupt;
// - NVPLL 0x00012501 with the select 0x000A0000 (bit 10 clear): the core clock does not come from NVPLL, a write to NVPLL alone does not change it, and titles
//   crawl too.
// The 2BL writes both, in the X-codes' order, until they read back right (3 tries): at its start, before anything uses the GPU, and again before the kernel.
// Record at physical 0x23E0 for the kernel's log: 'NVPL', NVPLL and the select at 2BL start, NVPLL and the select before the kernel.
constexpr ULONG NVPLL = 0x680500, NVPLL_XCODES = 0x00011C01, PLL_SELECT = 0x68050C, PLL_SELECT_XCODES = 0x000A0400;
constexpr ULONG NVPLL_RECORD = 0x23E0, NVPLL_RECORD_MAGIC = 0x4C50564E;
// The boot source record (BlMain), at physical 0x2390: 'OXBS', 1 flash, 2 netboot.
constexpr ULONG BOOT_SOURCE_RECORD = 0x2390, BOOT_SOURCE_MAGIC = 0x5342584F;

static void BlCheckGpuClock(ULONG Slot) {
    auto record = (volatile ULONG *)NVPLL_RECORD;
    record[Slot] = BlNv(NVPLL);
    record[Slot + 1] = BlNv(PLL_SELECT);
    for (ULONG tries = 0; tries < 3 &&
         (BlNv(NVPLL) != NVPLL_XCODES || BlNv(PLL_SELECT) != PLL_SELECT_XCODES); tries++) {
        BlNv(NVPLL) = NVPLL_XCODES; // read back: the X-codes' own writes did not hold on those boots
        BlNv(PLL_SELECT) = PLL_SELECT_XCODES;
    }
}

// --- X-code checks (debug)

// X-code check (debug, spec/oxos_internal/26 §4): on some cold boots settings the X-codes write do not hold (the GPU clock, DRAM refresh). When the 2BL starts,
// every register in this list (the X-codes, kernel/boot/xcodes.S: the last value written, under a mask) is read back; the ones that differ go to a record at
// physical 0x2400 for the kernel's log: 'XCHK', the count, then {address, value read} pairs; again before the kernel, at 0x2600. Addresses: 0x0Fxxxxxx = NV2A
// register (now at 0xFD000000), 0x8xxxxxxx = PCI configuration address. Left out: the memory size (start.S decides it), the DRAM mode commands, the strap and
// bridge registers the table changes with read-modify-write.

struct BL_XCODE_VALUE {
    ULONG Address, Value, Mask;
};
// 1.6: OXOS's own program (boot/xcodes_1_6.inc, spec/stock/24 §7). Also left out: the registers it sets from EEPROM bytes 0xC0-0xC2 (0x10B8, 0x1214, 0x122C).
static const BL_XCODE_VALUE BlXcodeValues16[] = {
    {0x0F0010B0, 0x01000010, ~0u}, {0x0F0010B4, 0, ~0u},          {0x0F0010BC, 0x00005860, ~0u},
    {0x0F0010C4, 0xAAAA0000, ~0u}, {0x0F0010C8, 0x00007D67, ~0u}, {0x0F0010CC, 0x66660000, ~0u},
    {0x0F0010D4, 0xF, ~0u},        {0x0F0010D8, 0, ~0u},          {0x0F0010DC, 0, ~0u},
    {0x0F0010E8, 0x04000000, ~0u}, {0x0F001210, 0, ~0u},          {0x0F001218, 0, ~0u},
    {0x0F001220, 0, ~0u},          {0x0F001228, 0, ~0u},          {0x0F001230, 0xFFFFFFFF, ~0u},
    {0x0F001234, 0xAAAAAAAA, ~0u}, {0x0F001238, 0xAAAAAAAA, ~0u}, {0x0F00123C, 0x8B8B8B8B, ~0u},
    {0x0F001240, 0xFFFFFFFF, ~0u}, {0x0F001244, 0x8B8B8B8B, ~0u}, {0x0F001248, 0x8B8B8B8B, ~0u},
    {0x0F00124C, 0xAA8BAA8B, ~0u}, {0x0F001250, 0x00005474, ~0u}, {0x0F001264, 0, ~0u},
    {0x0F100210, 0x80000000, 0x80000000}, {0x0F100228, 0x081205FF, ~0u}, {0x0F100328, 1, ~0u},
    {0x0F10032C, 0xFFFFCFFF, ~0u}, {0x0F100330, 0x84848888, ~0u}, {0x0F100338, 0xDF, ~0u},
    {0x0F100410, 0x11000016, ~0u}, {0x0F680500, 0x00011C01, ~0u}, {0x0F68050C, 0x000A0400, ~0u},
    {0x80000340, 0xF0F0C0C0, ~0u}, {0x80000344, 0, ~0u},          {0x8000035C, 0, ~0u},
    {0x8000036C, 0x01230801, ~0u}, {0x80000804, 3, 0xFFFF},       {0x8000084C, 0xFDDE, ~0u},
    {0x80000884, 0x8001, ~0u},     {0x8000089C, 0x871CC707, ~0u}, {0x80000904, 1, 0xFFFF},
    {0x80000914, 0xC001, ~0u},     {0x80000918, 0xC201, ~0u},     {0x8000F004, 7, 0xFFFF},
    {0x8000F018, 0x00010100, 0xFFFFFF}, {0x8000F020, 0xFDF0FD00, ~0u}, {0x8000F024, 0xF7F0F000, ~0u},
    {0x8000F04C, 1, ~0u},          {0x80010004, 7, 0xFFFF},       {0x80010010, 0xFD000000, ~0u},
    {0x80010014, 0xF0000000, ~0u},
};
// 1.0-1.5: Cromwell's program.
static const BL_XCODE_VALUE BlXcodeValuesPre16[] = {
    {0x0F0010B0, 0x07633461, ~0u}, {0x0F0010B4, 0, ~0u},          {0x0F0010B8, 0xFFFF0000, ~0u},
    {0x0F0010BC, 0x00005866, ~0u}, {0x0F0010C4, 0x0351C858, ~0u}, {0x0F0010C8, 0x30007D67, ~0u},
    {0x0F0010CC, 0x66660000, ~0u}, {0x0F0010D4, 9, ~0u},          {0x0F0010D8, 0, ~0u},
    {0x0F0010DC, 0xA0423635, ~0u}, {0x0F0010E8, 0x0C6558C6, ~0u}, {0x0F001210, 0x10, ~0u},
    {0x0F001214, 0x09090909, ~0u}, {0x0F001218, 0x00010000, ~0u}, {0x0F001220, 0, ~0u},
    {0x0F001228, 0, ~0u},          {0x0F00122C, 0xAAAAAAAA, ~0u}, {0x0F001230, 0xFFFFFFFF, ~0u},
    {0x0F001234, 0xAAAAAAAA, ~0u}, {0x0F001238, 0xAAAAAAAA, ~0u}, {0x0F00123C, 0x8B8B8B8B, ~0u},
    {0x0F001240, 0xFFFFFFFF, ~0u}, {0x0F001244, 0x8B8B8B8B, ~0u}, {0x0F001248, 0x8B8B8B8B, ~0u},
    {0x0F00124C, 0xAA8BAA8B, ~0u}, {0x0F001250, 0x0000AA8B, ~0u}, {0x0F001264, 0, ~0u},
    {0x0F100210, 0x80000000, 0x80000000}, {0x0F100228, 0x081205FF, ~0u}, {0x0F100328, 1, ~0u},
    {0x0F10032C, 0xFFFFCFFF, ~0u}, {0x0F100330, 0x84848888, ~0u}, {0x0F100338, 0xDF, ~0u},
    {0x0F100410, 0x11000016, ~0u}, {0x0F680500, 0x00011C01, ~0u}, {0x0F68050C, 0x000A0400, ~0u},
    {0x80000340, 0xF0F0C0C0, ~0u}, {0x80000344, 0x00C00000, ~0u}, {0x8000035C, 0x04070000, ~0u},
    {0x8000036C, 0x01230801, ~0u}, {0x80000804, 3, 0xFFFF},       {0x80000810, 0x8001, ~0u},
    {0x8000084C, 0xFDDE, ~0u},     {0x80000884, 0x8001, ~0u},     {0x8000089C, 0x871CC707, ~0u},
    {0x80000904, 1, 0xFFFF},       {0x80000914, 0xC001, ~0u},     {0x80000918, 0xC201, ~0u},
    {0x8000F004, 7, 0xFFFF},       {0x8000F018, 0x00010100, 0xFFFFFF}, {0x8000F020, 0xFDF0FD00, ~0u},
    {0x8000F024, 0xF7F0F000, ~0u}, {0x8000F04C, 1, ~0u},          {0x80010004, 7, 0xFFFF},
    {0x80010010, 0xFD000000, ~0u}, {0x80010014, 0xF0000000, ~0u},
};
constexpr ULONG XCODE_RECORD = 0x2400, XCODE_RECORD_END = 0x2600, XCODE_RECORD_MAGIC = 0x4B484358, XCODE_RECORD_MAX = 60;

static void BlCheckXcodeValues(ULONG Record) {
    auto record = (volatile ULONG *)Record;
    ULONG n = 0;
    const BL_XCODE_VALUE *values = BlIs16 ? BlXcodeValues16 : BlXcodeValuesPre16;
    ULONG count = BlIs16 ? sizeof(BlXcodeValues16) / sizeof(BlXcodeValues16[0]) : sizeof(BlXcodeValuesPre16) / sizeof(BlXcodeValuesPre16[0]);
    for (ULONG i = 0; i < count; i++) {
        const auto &x = values[i];
        ULONG v;
        if (x.Address & 0x80000000) {
            BlOut32(0xCF8, x.Address);
            v = BlIn32(0xCFC);
        } else {
            v = BlNv(x.Address - 0x0F000000);
        }
        if ((v & x.Mask) != (x.Value & x.Mask) && n < XCODE_RECORD_MAX) {
            record[2 + 2 * n] = x.Address;
            record[3 + 2 * n] = v;
            n++;
        }
    }
    record[1] = n;
    record[0] = XCODE_RECORD_MAGIC;
}

// --- NV2A memory pad calibration (spec/stock/21 §3): the drive/slew/delay compensation of the memory pads, measured
// and set before the kernel is decompressed, as the last retail 2BLs do it: one method per image, as in the retail images.
// - Consoles 1.0-1.5: the table method of the 5713 2BL (§3.3-3.6): the row set chosen by the board strap bits 18-19, the rows from the flash table.
// - 1.6 (MCPXREVD5 images, or a universal image on a 1.6): the EEPROM method of the 5838 2BL (§3.7): the five rows from the EEPROM.
// Both measure and compute alike: four groups of readings (A, B, A, B, the steadier of each pair kept), a signed division in the lowest segment, a weight
// clamped to 1.0 above the top breakpoint, all nine registers written. The table is the one the flash header's 0x7C points at (through the 16 MB flash
// window): the 5713 table (breakpoints, three row sets at +0x0C, +0x6B, +0xCA) or, on the 1.6, the 5838 breakpoints only (boot/padcal_table.inc, placed
// by boot/xcodes.S). A table whose breakpoints do not increase (the reference would divide by zero), or an EEPROM that does not answer, leaves the X-codes'
// values.

constexpr UCHAR EEPROM_SLAVE = 0xA8;

// Four readings of 0x121C, selector First..First+3 in 0x1228, each after a 10 000-tick wait, into R.
static void BlPadRead4(ULONG First, ULONG *R) {
    for (ULONG i = 0; i < 4; i++) {
        BlNv(0x1228) = First + i;
        BlTscWait(10000);
        R[i] = BlNv(0x121C);
    }
}

// Of two groups of four readings, the steadier one's average: the first group when the sum of its absolute differences between neighbours is strictly smaller
// (5101-5838).
static ULONG BlPadSteadier(const ULONG *G1, const ULONG *G2) {
    int d1 = 0, d2 = 0;
    for (int i = 0; i < 3; i++) {
        int a = (int)G1[i] - (int)G1[i + 1], b = (int)G2[i] - (int)G2[i + 1];
        d1 += a < 0 ? -a : a;
        d2 += b < 0 ? -b : b;
    }
    const ULONG *g = d1 < d2 ? G1 : G2;
    return (g[0] + g[1] + g[2] + g[3]) >> 2;
}

static ULONG BlPadRound(ULONG x) {
    return (x + 0x80000) >> 20 & 0xF;
}

// The row pair and weight for a measurement M against breakpoints B[0], B[2], B[4], B[6], B[8] (every other byte): Hi is weighted by F, Lo by 0x100000 - F.
// A signed division in the lowest segment, a weight above 1.0 clamped to 1.0 (5101-5838).
static void BlPadSelect(ULONG M, const volatile UCHAR *B, const volatile UCHAR *Set, const volatile UCHAR **Hi, const volatile UCHAR **Lo, ULONG *F) {
    const volatile UCHAR *row[5] = {Set, Set + 0x13, Set + 0x26, Set + 0x39, Set + 0x4C};
    ULONG b0 = B[0], b1 = B[2], b2 = B[4], b3 = B[6], b4 = B[8], f;
    if (M <= b1) { // the lowest segment: a negative quotient (sign bit set) becomes 0
        f = (ULONG)((int)((M - b0) << 20) / (int)(b1 - b0));
        if (f & 0x80000000)
            f = 0;
        *Hi = row[3];
        *Lo = row[4];
    } else if (M >= b3) { // the highest segment: a weight above 1.0 is clamped
        f = ((M - b3) << 20) / (b4 - b3);
        if (f > 0x100000)
            f = 0x100000;
        *Hi = row[0];
        *Lo = row[1];
    } else if (M < b2) {
        f = ((M - b1) << 20) / (b2 - b1);
        *Hi = row[2];
        *Lo = row[3];
    } else {
        f = ((M - b2) << 20) / (b3 - b2);
        *Hi = row[1];
        *Lo = row[2];
    }
    *F = f;
}

static ULONG BlPadNibbles(ULONG Even, ULONG Odd) { // bytes Odd << 4 | Even, as the reference builds them
    ULONG v = Odd;
    for (int i = 0; i < 7; i++)
        v = v << 4 | (i & 1 ? Odd : Even);
    return v;
}

// Stores to NV2A registers that change the DRAM interface (drive, slew, delay, timing): from the first to the last of them the CPU must not touch memory
// (spec/stock/21 §3.6a). Pairs is an {offset, value} array, all computed before. In one asm block with interrupts off: wbinvd; a dry pass that runs the same
// loop and loads but stores nothing, bringing its code and the array into the caches; the storing pass, which then runs from the caches only (no calls, no
// stack). Then, still from the caches, about 1 ms for the interface to settle before the first memory access (the popfl's stack read): a 1.6 console that
// read its stack at once now and then took a wrong return address (POST 0x32, then code running at an address with no RAM; spec/oxos_internal/15 §6).
constexpr ULONG PAD_SETTLE_TICKS = 733000; // processor clocks: 1 ms at 733 MHz
[[gnu::noinline]] static void BlWriteWindow(const ULONG *Pairs, ULONG Count) {
    ULONG pass, index, value, offset;
    __asm__ volatile("pushfl\n\t"
                     "cli\n\t"
                     "wbinvd\n\t"
                     "xorl %[pass], %[pass]\n"
                     "1:\n\t"
                     "xorl %[index], %[index]\n"
                     "2:\n\t"
                     "movl 4(%[pairs],%[index],8), %[value]\n\t"
                     "movl (%[pairs],%[index],8), %[offset]\n\t"
                     "testl %[pass], %[pass]\n\t"
                     "jz 3f\n\t"
                     "movl %[value], (%[nv],%[offset])\n"
                     "3:\n\t"
                     "incl %[index]\n\t"
                     "cmpl %[count], %[index]\n\t"
                     "jb 2b\n\t"
                     "incl %[pass]\n\t"
                     "cmpl $2, %[pass]\n\t"
                     "jb 1b\n\t"
                     "rdtsc\n\t"
                     "movl %%eax, %[index]\n"
                     "4:\n\t"
                     "rdtsc\n\t"
                     "subl %[index], %%eax\n\t"
                     "cmpl %[settle], %%eax\n\t"
                     "jb 4b\n\t"
                     "popfl"
                     : [pass] "=&r"(pass), [index] "=&r"(index), [value] "=&a"(value), [offset] "=&d"(offset)
                     : [pairs] "r"(Pairs), [nv] "r"(0xFD000000u), [count] "m"(Count), [settle] "i"(PAD_SETTLE_TICKS)
                     : "memory", "cc");
}

// What the calibration measured and wrote, for the kernel's debug log (physical 0x2300, a free page at that point).
struct BL_PAD_RESULT {
    ULONG Magic; // 'PADC' table method, 'PADE' EEPROM method, 'PADN' when it did not run (no table, no EEPROM)
    ULONG A, B, Strap, Values[9];
};
constexpr ULONG PAD_DONE_TABLE = 0x43444150;  // 'PADC': calibrated by the table method
constexpr ULONG PAD_DONE_EEPROM = 0x45444150; // 'PADE': calibrated by the EEPROM method
constexpr ULONG PAD_NONE = 0x4E444150; // 'PADN': not calibrated (no table, no EEPROM)

// From the measurements A and B, the rows (Set, 19 bytes each) and the breakpoints (Breaks: A at bytes 0, 2, ..., 8, B at 1, 3, ..., 9): the nine values,
// all written in the write window, and the record.
static void BlPadApply(ULONG A, ULONG B, const volatile UCHAR *Breaks, const volatile UCHAR *Set, ULONG Strap) {
    const volatile UCHAR *hi, *lo;
    ULONG f, o[16];
    BlPadSelect(A, Breaks, Set, &hi, &lo, &f);
    for (int k = 0; k < 16; k++)
        o[k] = BlPadRound(hi[k] * f + lo[k] * (0x100000 - f));
    BlPadSelect(B, Breaks + 1, Set, &hi, &lo, &f);
    ULONG c12 = BlPadRound(lo[0x12] * (0x100000 - f) + hi[0x12] * f);
    ULONG c10 = BlPadRound(hi[0x10] * f + lo[0x10] * (0x100000 - f));
    ULONG c11 = BlPadRound(lo[0x11] * (0x100000 - f) + hi[0x11] * f);
    ULONG v1214 = c12;
    for (int i = 0; i < 4; i++) {
        v1214 = v1214 << 2 | c11;
        v1214 = v1214 << 3 | c10;
        if (i < 3)
            v1214 = v1214 << 3 | c12;
    }
    static const ULONG reg[9] = {0x122C, 0x123C, 0x1230, 0x1240, 0x1234, 0x1244, 0x1238, 0x1248, 0x1214};
    ULONG val[9] = {BlPadNibbles(o[0], o[1]),   BlPadNibbles(o[2], o[3]),   BlPadNibbles(o[4], o[5]),
                    BlPadNibbles(o[6], o[7]),   BlPadNibbles(o[8], o[9]),   BlPadNibbles(o[10], o[11]),
                    BlPadNibbles(o[12], o[13]), BlPadNibbles(o[14], o[15]), v1214};
    alignas(32) ULONG pairs[18];
    for (int i = 0; i < 9; i++) {
        pairs[2 * i] = reg[i];
        pairs[2 * i + 1] = val[i];
    }
    BlWriteWindow(pairs, 9);
    auto result = (volatile BL_PAD_RESULT *)0x2300;
    result->A = A;
    result->B = B;
    result->Strap = Strap;
    for (int i = 0; i < 9; i++)
        result->Values[i] = val[i];
    result->Magic = BlIs16 ? PAD_DONE_EEPROM : PAD_DONE_TABLE;
}

// The table that the flash header's 0x7C points at, or nullptr when its breakpoints (five pairs from byte 2) do not increase.
// The table, copied into Copy (PAD_TABLE_BYTES: the breakpoints and the three row sets of the table method) before the pads are measured, so the measurement
// and the writes read no flash (spec/oxos_internal/15 §5). Read from flash while calibrating, the same measurements gave other pads now and then on a 1.6
// (a Modxo), which hung it right after they were written (POST 0x32); copied first, every boot's were the same. Each byte, and the pointer, is read three
// times and taken as the value two reads agree on; the bytes that disagreed are counted in the record at 0x2334 ('PADT', count) for the kernel's debug log.
constexpr ULONG PAD_TABLE_BYTES = 0x130;
static const UCHAR *BlPadTable(UCHAR *Copy) {
#if XK_UNIVERSAL
    // Universal images: the 1.0-1.5 table where header 0x7C points, the 1.6 breakpoints after the 1.6 program (boot/universal_layout.h).
    static const ULONG pad16 = XK_PAD_TABLE_16;
    auto pointer = BlIs16 ? (volatile const ULONG *)&pad16 : (volatile const ULONG *)0xFF00007C;
#else
    auto pointer = (volatile ULONG *)0xFF00007C;
#endif
    ULONG p0 = *pointer, p1 = *pointer, p2 = *pointer, disagreements = p0 == p1 && p0 == p2 ? 0 : 1;
    ULONG address = p0 == p1 || p0 == p2 ? p0 : p1 == p2 ? p1 : 0;
    auto record = (volatile ULONG *)0x2334;
    record[0] = 0x54444150; // 'PADT'
    if (!address) {
        record[1] = disagreements;
        return nullptr;
    }
    auto table = (const volatile UCHAR *)(address - 0x1000000);
    for (ULONG i = 0; i < PAD_TABLE_BYTES; i++) {
        UCHAR r0 = table[i], r1 = table[i], r2 = table[i];
        if (r0 != r1 || r0 != r2)
            disagreements++;
        Copy[i] = r0 == r1 || r0 == r2 ? r0 : r1 == r2 ? r1 : r0;
    }
    record[1] = disagreements;
    for (ULONG i = 2; i < 10; i++) {
        if (Copy[i] >= Copy[i + 2])
            return nullptr;
    }
    return Copy;
}

// The measurements A and B: four groups of four readings in the order A, B, A, B, the steadier group of each pair averaged.
static void BlPadMeasure(ULONG &A, ULONG &B) {
    ULONG g[4][4];
    BlNv(0x1220) = 0x000F0F0F;
    BlPadRead4(0x40004, g[0]);
    BlPadRead4(0x40000, g[1]);
    BlPadRead4(0x40004, g[2]);
    BlPadRead4(0x40000, g[3]);
    BlNv(0x1220) = 0;
    A = BlPadSteadier(g[0], g[2]);
    B = BlPadSteadier(g[1], g[3]);
}

// Consoles 1.0-1.5: the table method (5713). The retail X-codes turn the board strap bits 19:18 into a field in bits 26:25 that the 2BL reads (spec/stock/21
// §3.3): 00 gives set 2, both bits set 1, one of them set 3 (a copy of set 1 in every retail table). OXOS reads bits 19:18 as its X-codes (Cromwell's, which
// write that field too) leave them: 00 or 11, so set 2 or set 1, the same bytes as the retail choice on every board (spec/oxos_internal/15 §1).
[[gnu::noinline]] static void BlPadCalibrate() {
    ((volatile BL_PAD_RESULT *)0x2300)->Magic = PAD_NONE;
    UCHAR tableCopy[PAD_TABLE_BYTES];
    const UCHAR *table = BlPadTable(tableCopy);
    if (!table) {
        BlPost(0x33);
        return;
    }
    ULONG strap = BlNv(0x101000), boardStraps = strap >> 18 & 3;
    auto set = table + (boardStraps == 3 ? 0x0C : boardStraps == 0 ? 0x6B : 0xCA);
    ULONG a, b;
    BlPadMeasure(a, b);
    BlPadApply(a, b, table + 2, set, strap);
    BlPost(0x31);
}

// One SMBus word read of the EEPROM (slave 0xA8), as the 5838 2BL does it: the status cleared by writing back what it reads, start (word data), then wait while
// busy (bit 3); a collision (bit 1) starts again, an error (bit 5 or 2) fails, done (bit 4) gives the word. Bounded, unlike the reference: -1 when the EEPROM
// does not answer. Also used by the serial builds' snapshot.
[[maybe_unused]] static int BlEepromReadWord(UCHAR Command) {
    for (int attempt = 0; attempt < 400; attempt++) {
        BlOut8(SMB + 4, EEPROM_SLAVE | 1);
        BlOut8(SMB + 8, Command);
        BlOut16(SMB, BlIn16(SMB));
        BlOut8(SMB + 2, 0x0B); // start, word data
        UCHAR status = BlIn8(SMB);
        for (ULONG spin = 0; (status & 0x08) && spin < 1000000; spin++)
            status = BlIn8(SMB);
        if (status & 0x02)
            continue;
        if ((status & 0x24) || !(status & 0x10))
            return -1;
        return BlIn16(SMB + 6);
    }
    return -1;
}

// 1.6: the EEPROM method (5838; spec/stock/21 §3.7). Row r is EEPROM bytes 0xC4 + 10r .. 0xCD + 10r: each of the first nine gives two row bytes (its high
// nibble first), the tenth is row byte 0x12. The breakpoints come from the flash table.
[[gnu::noinline]] static void BlPadCalibrateFromEeprom() {
    constexpr ULONG PAD_ROW = 0x13, PAD_ROWS = 5; // a row's bytes, the rows
    ((volatile BL_PAD_RESULT *)0x2300)->Magic = PAD_NONE;
    UCHAR tableCopy[PAD_TABLE_BYTES];
    const UCHAR *table = BlPadTable(tableCopy);
    if (!table) {
        BlPost(0x33);
        return;
    }
    UCHAR eeprom[50];
    for (int i = 0; i < 25; i++) {
        int word = BlEepromReadWord((UCHAR)(0xC4 + 2 * i));
        if (word < 0) {
            BlPost(0x34);
            return;
        }
        eeprom[2 * i] = (UCHAR)word;
        eeprom[2 * i + 1] = (UCHAR)(word >> 8);
    }
    UCHAR rows[PAD_ROWS * PAD_ROW];
    for (ULONG r = 0; r < PAD_ROWS; r++) {
        const UCHAR *e = eeprom + 10 * r;
        for (int j = 0; j < 9; j++) {
            rows[PAD_ROW * r + 2 * j] = e[j] >> 4;
            rows[PAD_ROW * r + 2 * j + 1] = e[j] & 0xF;
        }
        rows[PAD_ROW * r + 0x12] = e[9];
    }
    ULONG a, b;
    BlPadMeasure(a, b);
    BlPadApply(a, b, table + 2, rows, BlNv(0x101000));
    BlPost(0x32);
}

// --- The boot splash's copy for the kernel

// A splash blob ("XKSPLASH", version 2: a vector scene; length; Room bytes available): its whole size, 0 if there is none.
static ULONG BlSplashSize(const volatile UCHAR *Blob, ULONG Room) {
    static const char magic[8] = {'X', 'K', 'S', 'P', 'L', 'A', 'S', 'H'};
    if (Room < SPLASH_HEADER)
        return 0;
    for (int i = 0; i < 8; i++) {
        if (Blob[i] != (UCHAR)magic[i])
            return 0;
    }
    ULONG version = *(const volatile ULONG *)(Blob + 8), length = *(const volatile ULONG *)(Blob + 12);
    return version == 2 && length <= Room - SPLASH_HEADER ? SPLASH_HEADER + length : 0;
}

// Copy the splash to SPLASH_RAM: flash bank 1 (a 1 MiB image), else the copy that the payload of Bank points to (the flash boot bank, or a netboot download).
// The record says where it is (size 0: none).
static void BlCopySplash(ULONG Bank) {
    auto record = (volatile ULONG *)SPLASH_RECORD;
    record[0] = SPLASH_RECORD_MAGIC;
    record[1] = SPLASH_RAM;
    record[2] = 0;
    auto bank1 = (const volatile UCHAR *)SPLASH_BANK1;
    const volatile UCHAR *from = bank1;
    ULONG size = BlSplashSize(bank1, 0x40000);
    if (!size) {
        auto payload = (const volatile ULONG *)(Bank + 0x6000);
        ULONG offset = payload[6], room = payload[7];
        if (payload[0] == PAYLOAD_MAGIC && offset >= 0x6040 && offset < 0x40000 && room <= 0x40000 - offset) {
            from = (const volatile UCHAR *)(Bank + offset);
            size = BlSplashSize(from, room);
        }
    }
    if (!size || size > SPLASH_RAM_MAX)
        return;
    auto to = (UCHAR *)SPLASH_RAM;
    for (ULONG i = 0; i < size; i++)
        to[i] = from[i];
    record[2] = size;
}

// --- The GPU's memory interface settings

// The GPU's memory interface settings (NV2A 0x10B0-0x10E8), as the X-codes write them, in their order. On some cold boots some of them read other values when
// the 2BL starts, and the screen is then garbled: 0x10BC 0xFF885066 with every line of text drawn as one glyph repeated to the screen edge, 0x10B0 / 0x10E8
// with speckled textures (spec/oxos_internal/26 §4). When any differs, the 2BL writes them all again, through the write window.
// 1.6: the values boot/xcodes_1_6.inc writes, in its order (spec/stock/24 §5.3). 0x10B8 is left as it is: the X-codes take it from the EEPROM.
static const ULONG BlMemoryInterface16[] = {
    0x10B0, 0x01000010, 0x10CC, 0x66660000, 0x10D4, 0xF,        0x10B4, 0,          0x10BC, 0x5860,
    0x10C4, 0xAAAA0000, 0x10C8, 0x00007D67, 0x10D8, 0,          0x10DC, 0,          0x10E8, 0x04000000,
};
// 1.0-1.5: Cromwell's values.
static const ULONG BlMemoryInterfacePre16[] = {
    0x10B0, 0x07633461, 0x10CC, 0x66660000, 0x10B8, 0xFFFF0000, 0x10D4, 9,          0x10B4, 0,          0x10BC, 0x5866,
    0x10C4, 0x0351C858, 0x10C8, 0x30007D67, 0x10D8, 0,          0x10DC, 0xA0423635, 0x10E8, 0x0C6558C6,
};
constexpr ULONG MEMORY_INTERFACE_MAX = sizeof(BlMemoryInterfacePre16) / 8;

static void BlRestoreMemoryInterface() {
    const ULONG *settings = BlIs16 ? BlMemoryInterface16 : BlMemoryInterfacePre16;
    ULONG count = BlIs16 ? sizeof(BlMemoryInterface16) / 8 : sizeof(BlMemoryInterfacePre16) / 8;
    bool differ = false;
    for (ULONG i = 0; i < count; i++)
        differ |= BlNv(settings[2 * i]) != settings[2 * i + 1];
    if (!differ)
        return;
    alignas(32) ULONG pairs[2 * MEMORY_INTERFACE_MAX];
    for (ULONG i = 0; i < 2 * count; i++)
        pairs[i] = settings[i];
    BlWriteWindow(pairs, count);
}

#if XK_XCODE_ENTRY_SNAPSHOT
// Debug (serial builds, spec/oxos_internal/28 §4 G0): the memory set-up the X-codes leave, read at the 2BL's start before anything changes it, and the EEPROM
// bytes the 1.6 X-codes take their memory parameters from (0xC0-0xC3, read later, after the SMC challenge). Record at physical 0x2800 for the kernel's log:
// 'X16S', the count, then {what, value} pairs. "What" is an NV2A offset, a PCI configuration address (bit 31 set), or 0xEE0000nn for the EEPROM word at nn.
constexpr ULONG SNAPSHOT_RECORD = 0x2800, SNAPSHOT_MAGIC = 0x53363158, SNAPSHOT_MAX = 40;

static const ULONG BlSnapshotNv[] = {
    0x101000, 0x10B0, 0x10B8, 0x10CC, 0x10D4, 0x10B4, 0x10BC, 0x10C4, 0x10C8, 0x10D8, 0x10DC, 0x10E8,
    0x1210,   0x1214, 0x1218, 0x122C, 0x1250, 0x1002C4, 0x1002CC, 0x100200, 0x100204, 0x680500, 0x68050C,
};
static const ULONG BlSnapshotPci[] = {
    0x80000084, 0x80000344, 0x8000035C, 0x8000036C, 0x8000083C, 0x80000884, 0x80000808, 0x8000103C, 0x8000183C,
};

static void BlSnapshotAdd(ULONG What, ULONG Value) {
    auto record = (volatile ULONG *)SNAPSHOT_RECORD;
    ULONG n = record[1];
    if (n >= SNAPSHOT_MAX)
        return;
    record[2 + 2 * n] = What;
    record[3 + 2 * n] = Value;
    record[1] = n + 1;
}

static void BlSnapshotRegisters() {
    auto record = (volatile ULONG *)SNAPSHOT_RECORD;
    record[0] = SNAPSHOT_MAGIC;
    record[1] = 0;
    for (ULONG offset : BlSnapshotNv)
        BlSnapshotAdd(offset, BlNv(offset));
    for (ULONG address : BlSnapshotPci) {
        BlOut32(0xCF8, address);
        BlSnapshotAdd(address, BlIn32(0xCFC));
    }
}

static void BlSnapshotEeprom() {
    for (UCHAR command = 0xC0; command < 0xC4; command += 2)
        BlSnapshotAdd(0xEE000000 | command, (ULONG)BlEepromReadWord(command));
}
#else
static void BlSnapshotRegisters() {
}

static void BlSnapshotEeprom() {
}
#endif

// --- The 2BL's main line (from boot/start.S): checks and repairs, the chipset, the kernel's payload, then the kernel

extern "C" [[noreturn]] void BlMain() {
    BlPost(0x20);
#if XK_UNIVERSAL
    BlIs16 = BlHas16Gpu();
#endif
    BlSnapshotRegisters();
    BlCheckXcodeValues(XCODE_RECORD); // first: before the 2BL changes anything
    BlRestoreMemoryInterface();
    ((volatile ULONG *)NVPLL_RECORD)[0] = NVPLL_RECORD_MAGIC;
    BlCheckGpuClock(1); // before the pad calibration, like the X-codes (the clock first, then the pads)
    // The reference 2BL's order (spec/stock/21 §2): device 1 register 0x80 byte 0 = 0x02 (a byte cycle), the SMC challenge and SMC 0x01 = 0, device 1 register
    // 0x8C = 0x40000000, the pad calibration, then the AGP/host steps.
    BlOut32(0xCF8, 0x80000000 | 1 << 11 | 0x80);
    BlOut8(0xCFC, 0x02);
    BlAnswerSmcChallenge();
    BlPciWrite(1, 0x8C, 0x40000000);
    BlSnapshotEeprom();
    // One method per console, as the retail images: the 1.6's 5838 2BL always uses the EEPROM rows, the 5713 2BL always the table (spec/stock/21 §3.3,
    // §3.7).
    if (BlIs16)
        BlPadCalibrateFromEeprom();
    else
        BlPadCalibrate();
    BlSetUpChipset();
    // Boot status on the front LED (spec/oxos_internal/03_debug_serial.md §6): slow green blink while the 2BL runs.
    BlSmcTransfer(false, 0x08, 0x03);
    BlSmcTransfer(false, 0x07, 1);
    BlPost(0x23);
    ULONG bank = BANK; // where the kernel and key block come from: this flash bank, or a network download
#if XK_NETBOOT
    BlSmcTransfer(false, 0x08, 0xFF); // solid orange while it asks the network (spec/oxos_internal/09_netboot.md)
    BlSmcTransfer(false, 0x07, 1);
    UCHAR consoleMac[6] = {}; // EEPROM bytes 0x40-0x45 (the factory section is not encrypted), for the PC to tell the consoles apart
    for (int i = 0; i < 3; i++) {
        int word = BlEepromReadWord((UCHAR)(0x40 + 2 * i));
        if (word < 0)
            break;
        consoleMac[2 * i] = (UCHAR)word;
        consoleMac[2 * i + 1] = (UCHAR)(word >> 8);
    }
    if (const UCHAR *download = netboot::Boot(consoleMac))
        bank = (ULONG)download;
    BlSmcTransfer(false, 0x08, 0x03);
    BlSmcTransfer(false, 0x07, 1);
#endif
    // Where the kernel comes from, for the kernel's Kernel From Disk choice and its boot record (spec/oxos_internal/54 §5.1): physical 0x2390 'OXBS', then
    // 1 this flash bank or 2 a network download.
    ((volatile ULONG *)BOOT_SOURCE_RECORD)[1] = bank == BANK ? 1 : 2;
    ((volatile ULONG *)BOOT_SOURCE_RECORD)[0] = BOOT_SOURCE_MAGIC;
    auto payload = (const volatile XK_BOOT_PAYLOAD *)(bank + (PAYLOAD - BANK));
    if (payload->Magic != PAYLOAD_MAGIC || payload->KeysSize > sizeof(BlKeys))
        BlFail(0xE0);

    BlCopySplash(bank); // before the kernel is in RAM
    Inflater s = {(const UCHAR *)(bank + payload->KernelOffset), payload->KernelPacked, 0, 0, 0, (UCHAR *)KERNEL_PHYS, payload->KernelSize, 0, false};
    if (!Inflate(s) || s.OutPos != payload->KernelSize)
        BlFail(0xE1);
    BlPost(0x21);
    memcpy(BlKeys, (const void *)(bank + payload->KeysOffset), payload->KeysSize);

    auto pd = (volatile ULONG *)PAGE_DIRECTORY;
    for (ULONG i = 0; i < 1024; i++)
        pd[i] = 0;
    for (ULONG i = 0; i < 0x40; i++) {
        pd[i] = (i << 22) | 0xE3;         // present, writable, accessed, dirty, 4 MB
        pd[0x200 + i] = (i << 22) | 0xE3; // the same at 0x80000000
    }
    pd[0x300] = PAGE_DIRECTORY | 0x63;
    for (ULONG i = 0; i < 4; i++)
        pd[0x3F4 + i] = (0xFD000000 + (i << 22)) | 0xFB; // + write-through, cache-disabled
    pd[0x3FF] = 0xFFC00000 | 0xE3;

    auto image = (const UCHAR *)KERNEL_PHYS;
    ULONG nt = *(const ULONG *)(image + 0x3C);
    ULONG entry = *(const ULONG *)(image + nt + 0x34) + *(const ULONG *)(image + nt + 0x28); // ImageBase + entry RVA
    // DRAM refresh must be on when the kernel starts (spec/oxos_internal/20). boot/start.S makes sure of it after the X-codes; checked again here, after
    // everything the 2BL does, with its own record (physical 0x23D0: 'RFEN', then the value found).
    if (!(BlNv(0x100210) & 0x80000000)) {
        ((volatile ULONG *)0x23D0)[1] = BlNv(0x100210);
        BlNv(0x100210) = 0x80000000;
        ((volatile ULONG *)0x23D0)[0] = 0x4E454652; // 'RFEN'
    } else {
        ((volatile ULONG *)0x23D0)[0] = 0;
    }
    BlCheckGpuClock(3);
    BlCheckXcodeValues(XCODE_RECORD_END);
    BlPost(0x22);
    __asm__ volatile("fninit\n\t"
                     "movl %%cr4, %%eax\n\t"
                     "orl $0x610, %%eax\n\t"
                     "movl %%eax, %%cr4\n\t"
                     "movl %0, %%eax\n\t"
                     "movl %%eax, %%cr3\n\t"
                     "movl $0x80010031, %%eax\n\t"
                     "movl %%eax, %%cr0\n\t"
                     "pushl %1\n\t"
                     "pushl %2\n\t"
                     "call *%3\n\t"
                     :
                     : "i"(PAGE_DIRECTORY), "r"(BlKeys), "i"(BOOT_MAGIC), "r"(entry)
                     : "eax", "memory");
    BlFail(0xE2);
}
