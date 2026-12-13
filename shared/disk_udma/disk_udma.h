// The hard disk's UDMA mode (spec/oxos_internal/57): reading what the disk offers, switching the disk and the IDE controller to a mode, and the check read
// that tells whether transfers at it come back right. Used by the kernel settings module at a cold boot (kernel/modules/disk_transfer_mode.cpp, master_udma)
// and by the OXOS Boot Manager's UDMA tab (apps/oxos_boot_manager/udma_tests.cpp), which tests each mode while it runs. On the console only: it drives the
// IDE ports, the controller's PCI timing byte and the bus master itself, holding the channel (IdexChannelObject, export 357) while it does.
#pragma once
#include <c_library.h> // uint8_t, uint32_t: the kernel's in the kernel, else the standard headers

namespace oxos::disk_udma {

constexpr uint32_t STOCK_MODE = 2;   // the stock kernel's UDMA mode (spec/stock/04 §2)
constexpr uint32_t HIGHEST_MODE = 6; // the highest master_udma offers (user, 2026-12-10; spec 57 §2: 6 is not promised)

// What IDENTIFY DEVICE says about the disk.
struct DISK_IDENTITY {
    char Model[41];        // words 27-46, the padding spaces at both ends removed
    char Serial[21];       // words 10-19, the padding spaces at both ends removed
    uint32_t OfferedModes; // word 88 bits 0-6: bit n set, UDMA n offered (0 when word 53 says word 88 is not valid)
    uint32_t SelectedMode; // word 88 bits 8-14: the UDMA mode in use; 0xFF for none
};

// Reads the disk's identity, holding the channel; false when the channel stayed busy or the disk did not answer.
[[nodiscard]] bool ReadDiskIdentity(DISK_IDENTITY *Identity);

// The controller's UDMA timing byte for the disk (PCI bus 0, device 9, register 0x63; 0xC0 is the stock UDMA 2).
[[nodiscard]] uint8_t ReadControllerTiming();

enum class SWITCH_RESULT {
    SWITCHED,    // the controller's byte written, the disk took the mode and IDENTIFY shows it selected
    NOT_OFFERED, // IDENTIFY does not list the mode (and it was not to be tried anyway): nothing changed
    BUSY,        // the channel stayed busy for a second: nothing changed
    NOT_TAKEN,   // the disk refused it or did not select it: put back to UDMA 2
};

// Switches the disk and the controller to Mode (2 to HIGHEST_MODE), holding the channel; with a mode above 2 the disk is also told to keep it over a
// software reset (SET FEATURES 0x66, spec 57 §6). EvenUnlisted: a mode IDENTIFY's word 88 does not list is tried too (an IDE adapter may list less than
// it takes; the disk refusing it gives NOT_TAKEN).
[[nodiscard]] SWITCH_RESULT SwitchUdmaMode(uint32_t Mode, bool EvenUnlisted = false);

// The check read's memory: 64 KB of contiguous memory on a 64 KB boundary (one bus master entry covers it) and its entry in the page after it.
struct CHECK_MEMORY {
    uint8_t *Buffer;      // the 64 KB the transfers fill
    uint32_t *Prd;        // the bus master's entry: the buffer's physical address, then the byte count (0 = 64 KB) with the end bit
    uint32_t PrdPhysical; // the entry's physical address
};

[[nodiscard]] bool AllocateCheckMemory(CHECK_MEMORY *Memory);
void FreeCheckMemory(CHECK_MEMORY *Memory);

constexpr uint32_t CHECK_BYTES = 8u << 20; // the check read: the disk's first 8 MB

// What one check read saw.
struct CHECK_READ {
    uint8_t Digest[20];    // SHA-1 of the bytes read
    uint32_t Microseconds; // how long the transfers took (not the SHA-1)
    uint32_t FailedSector; // the chunk that failed, when it failed
};

// Reads the disk's first CHECK_BYTES by its own DMA, 64 KB per command, each given 200 ms (no retry; a chunk past it resets the channel), holding the
// channel for one chunk at a time; false on a failed chunk (spec 57 §4.1).
[[nodiscard]] bool ReadCheckBytes(const CHECK_MEMORY &Memory, CHECK_READ *Result);

// MB/s (10^6 bytes) for Bytes in Microseconds, in tenths: no floating point in the kernel.
[[nodiscard]] uint32_t RateTenths(uint64_t Bytes, uint32_t Microseconds);

} // namespace oxos::disk_udma
