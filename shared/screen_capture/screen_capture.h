// What the display shows, as a picture: the NV2A's scan-out registers decoded (the frame buffer's address, size, pitch and pixel format), its pixels turned
// into 8-bit RGB, and a PNG written as it goes (spec/oxos_internal/48 §3.5, spec/oxos_internal/51 §6.3). Used by oxos_gdb's `monitor display` (for XODK's
// screenshots over the debugger) and oxos_igs's screenshot shortcut. This file makes no kernel calls and touches no hardware, so the host unit tests run
// it unchanged (tests/unit/test_screen_capture.cpp); the registers themselves are read in display_registers.cpp, on the console only.
#pragma once
#include <c_library.h> // uint8_t, uint32_t, size_t: from the SDK in an extension, else the standard headers

namespace oxos::screen_capture {

// The scanned-out frame buffer's pixel formats (PRAMDAC general control and CR28's depth, spec/stock/22 §2).
enum class PIXEL_FORMAT { X8R8G8B8, R5G6B5, X1R5G5B5 };

// The registers that say what the display scans out, as read (display_registers.cpp).
struct DISPLAY_REGISTERS {
    uint32_t Start;          // PCRTC_START (0x600800): the frame buffer's physical address
    uint32_t HDisplayEnd;    // FP_HDISPLAY_END (0x680820): active pixels - 1
    uint32_t VDisplayEnd;    // FP_VDISPLAY_END (0x680800): active lines - 1
    uint32_t GeneralControl; // PRAMDAC general control (0x680600): bit 12 set for 5:6:5 in 16 bits
    uint8_t Cr13, Cr19, Cr25; // the pitch in 8-byte units: CR13, CR19 bits 5-7 (bits 8-10), CR25 bit 5 (bit 11)
    uint8_t Cr28;            // the depth in bits 0-1: 3 32 bits, 2 16 bits; 0 the display is off
    uint8_t Cr01, Cr2D;      // the CRTC's horizontal display end, in 8-pixel units: CR01, CR2D bit 1 (bit 8); minus 1
    uint8_t Cr12, Cr07;      // the CRTC's vertical display end: CR12, CR07 bit 1 (bit 8) and bit 6 (bit 9), CR25 bit 1 (bit 10); minus 1
    uint8_t WidescreenGpio;  // port 0x80D6: bit 0 the AV connector's widescreen line, set at each mode change (spec/stock/17 §5 step 6)
};

// The frame buffer on screen.
struct DISPLAY {
    uint32_t Physical; // its physical address (the CPU reads it untiled at 0xF0000000 + Physical, through the GPU)
    uint32_t Width, Height;
    uint32_t Pitch;    // bytes from one line to the next
    PIXEL_FORMAT Format;
    bool Widescreen;   // the TV shows it 16:9 (a 16:9 mode, or a 4:3-sized frame drawn anamorphic), else 4:3
};

// Registers into Display; false while the display is off or shows something else (an unknown depth, no address, a pitch too small for the width). The
// width is the output's active width (FP_HDISPLAY_END), or the CRTC's when the frame buffer is narrower: a retail title drawing 640 pixels a line in a
// mode whose output is 720 wide (2026-12-08). When the CRTC scans half the output's lines (1080i: 540 a field), the frame holds those lines and the CRTC
// steps twice its offset from one to the next: a 1080i title's 1920 x 540 frame at 8192 bytes a line, with 4096 in the CRTC (2026-12-08).
bool DecodeDisplay(const DISPLAY_REGISTERS &Registers, DISPLAY &Display);
// The frame buffer's last byte lies inside the console's RAM (MemorySize bytes: 64 MB, or 128 MB on a debug kit). A display half set up (a title changing
// its mode) can name an address or a size past it, and a read there through the GPU's view (0xF0000000 + the address) never completes: the console locks
// up (the 1.6, 2026-12-07: screenshots taken while a title switched to 720p).
bool FitsInMemory(const DISPLAY &Display, uint32_t MemorySize);
const char *PixelFormatName(PIXEL_FORMAT Format); // "X8R8G8B8", "R5G6B5", "X1R5G5B5"
uint32_t BytesPerPixel(PIXEL_FORMAT Format);

// Width pixels of Format from Pixels (little-endian, as the frame buffer holds them) into Rgb, three bytes each (red, green, blue), 5- and 6-bit
// channels widened to 8 bits with their top bits repeated.
void ConvertRow(const uint8_t *Pixels, PIXEL_FORMAT Format, uint32_t Width, uint8_t *Rgb);

// A PNG written as it goes: 8-bit RGB, one IDAT chunk of stored (uncompressed) deflate blocks, so its size is known before the first row (PngSize) and
// nothing needs to be held back. Write takes each piece in order; once it fails, nothing more is written and every call returns false.
struct PNG_WRITER {
    bool (*Write)(const void *Data, uint32_t Size, void *Context);
    void *Context;
    // The writer's state (BeginPng sets it).
    uint32_t Width, Height, RowsLeft;
    uint32_t RawLeft;        // deflate's input still to come: per row a filter byte (0) and the row's bytes
    uint32_t BlockLeft;      // bytes still to come in the current stored block
    uint32_t Crc;            // the IDAT chunk's CRC so far
    uint32_t AdlerA, AdlerB; // zlib's Adler-32 of the raw data so far
    uint32_t AdlerPending;   // bytes added since the last reduction modulo 65521
    bool Failed;
};

uint32_t PngSize(uint32_t Width, uint32_t Height); // the whole file's bytes
bool BeginPng(PNG_WRITER &Writer, uint32_t Width, uint32_t Height); // the signature, IHDR, and the IDAT chunk's header and zlib's
bool WritePngRow(PNG_WRITER &Writer, const uint8_t *Rgb);           // the next row: Width pixels, three bytes each
bool EndPng(PNG_WRITER &Writer);                                     // after the last row: Adler-32, the IDAT's CRC, IEND

// The GPU's progress (display_registers.cpp's WaitForGpu): the command FIFO's DMA_PUT and DMA_GET and PGRAPH's status at the end of the wait.
struct GPU_STATE {
    uint32_t Put, Get, Status;
    bool Idle; // GET reached PUT and PGRAPH's status was 0
};

// A clock for WaitForGpu: Now's ticks, of which TicksPerMs make a millisecond; differences are taken modulo Mask + 1 (the ACPI timer's 24 bits).
struct GPU_WAIT_CLOCK {
    uint32_t (*Now)();
    uint32_t Mask;
    uint32_t TicksPerMs;
};

// Console only (display_registers.cpp). The registers, the CRTC's through PRMCIO's index and data ports with interrupts off, the index put back.
void ReadDisplayRegisters(DISPLAY_REGISTERS &Registers);
// One NV2A register (offset from 0xFD000000), for a fixed list of read-only registers (the profiler's OXOS-NV2A?, spec/oxos_internal/52 §4.16).
uint32_t ReadGpuRegister(uint32_t Offset);
// The FIFO's DMA_PUT and DMA_GET and PGRAPH's status, read without waiting (the profiler's sampler and OXOS-NV2A?).
void ReadGpuState(GPU_STATE &State);
// Waits until the GPU has done what it was given (FIFO GET = PUT, PGRAPH status 0), then SettleMs more so a flip waiting for the vertical blank is on
// screen; gives up after LimitMs, or once GET has not moved for StuckMs (a FIFO waiting on something the title would do). Only reads registers.
bool WaitForGpu(GPU_STATE &State, const GPU_WAIT_CLOCK &Clock, uint32_t LimitMs, uint32_t StuckMs, uint32_t SettleMs);

} // namespace oxos::screen_capture
