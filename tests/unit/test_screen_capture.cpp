// The display's registers decoded, pixels to RGB, and the PNG writer (shared/screen_capture, spec/oxos_internal/48 §3.5, spec/oxos_internal/51 §6.3): the
// registers as xemu and a 1.6 console gave them, and PNGs checked against an independent reading of the format (every chunk's CRC, the stored blocks, the
// Adler-32, the pixels).
#include "kernel_test.h"

#include <cstring>
#include <vector>

#include <screen_capture/screen_capture.h>

using namespace oxos::screen_capture;

namespace {

// The registers for a mode: Pitch in bytes split into CR13 / CR19 / CR25 as the kernel writes them (spec/oxos_internal/02 §2a).
DISPLAY_REGISTERS MakeRegisters(uint32_t Start, uint32_t Width, uint32_t Height, uint32_t Pitch, uint8_t Depth, uint32_t GeneralControl) {
    uint32_t p8 = Pitch / 8, hde = Width / 8 - 1, vde = Height - 1; // the CRTC scanning the same width and lines as the output
    return {Start, Width - 1, Height - 1, GeneralControl, (uint8_t)(p8 & 0xFF), (uint8_t)((p8 >> 3) & 0xE0), (uint8_t)(((p8 >> 6) & 0x20) | ((vde >> 9) & 0x02)),
            (uint8_t)(0x80 | Depth), (uint8_t)(hde & 0xFF), (uint8_t)((hde >> 7) & 0x02), (uint8_t)(vde & 0xFF),
            (uint8_t)(((vde >> 7) & 0x02) | ((vde >> 3) & 0x40))};
}

uint32_t BitwiseCrc(const uint8_t *Data, size_t Size) {
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < Size; i++) {
        crc ^= Data[i];
        for (int k = 0; k < 8; k++)
            crc = crc & 1 ? 0xEDB88320u ^ (crc >> 1) : crc >> 1;
    }
    return ~crc;
}

uint32_t LoadBigEndian32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

bool AppendToVector(const void *Data, uint32_t Size, void *Context) {
    auto &out = *static_cast<std::vector<uint8_t> *>(Context);
    out.insert(out.end(), (const uint8_t *)Data, (const uint8_t *)Data + Size);
    return true;
}

// A PNG of Width x Height whose pixel (x, y) is (x, y, x ^ y) & 0xFF.
std::vector<uint8_t> WriteTestPng(uint32_t Width, uint32_t Height) {
    std::vector<uint8_t> out;
    PNG_WRITER writer = {AppendToVector, &out};
    EXPECT_TRUE(BeginPng(writer, Width, Height));
    std::vector<uint8_t> row(Width * 3);
    for (uint32_t y = 0; y < Height; y++) {
        for (uint32_t x = 0; x < Width; x++) {
            row[3 * x] = (uint8_t)x;
            row[3 * x + 1] = (uint8_t)y;
            row[3 * x + 2] = (uint8_t)(x ^ y);
        }
        EXPECT_TRUE(WritePngRow(writer, row.data()));
    }
    EXPECT_TRUE(EndPng(writer));
    return out;
}

// Reads Png as the format says, checking every CRC, the zlib stream's stored blocks and Adler-32; the raw scanlines (filter byte and RGB) in Raw.
void ReadTestPng(const std::vector<uint8_t> &Png, uint32_t &Width, uint32_t &Height, std::vector<uint8_t> &Raw) {
    static const uint8_t SIGNATURE[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    ASSERT_GE(Png.size(), 8u);
    ASSERT_EQ(memcmp(Png.data(), SIGNATURE, 8), 0);
    std::vector<uint8_t> idat;
    bool ended = false;
    for (size_t at = 8; at < Png.size();) {
        ASSERT_LE(at + 12, Png.size());
        uint32_t length = LoadBigEndian32(&Png[at]);
        ASSERT_LE(at + 12 + length, Png.size());
        EXPECT_EQ(LoadBigEndian32(&Png[at + 8 + length]), BitwiseCrc(&Png[at + 4], 4 + length)) << "chunk at " << at;
        std::string kind((const char *)&Png[at + 4], 4);
        if (kind == "IHDR") {
            Width = LoadBigEndian32(&Png[at + 8]);
            Height = LoadBigEndian32(&Png[at + 12]);
            EXPECT_EQ(Png[at + 16], 8);
            EXPECT_EQ(Png[at + 17], 2);
        } else if (kind == "IDAT") {
            idat.insert(idat.end(), &Png[at + 8], &Png[at + 8 + length]);
        } else if (kind == "IEND") {
            ended = true;
        }
        at += 12 + length;
    }
    EXPECT_TRUE(ended);
    ASSERT_GE(idat.size(), 6u);
    EXPECT_EQ(((uint32_t)idat[0] << 8 | idat[1]) % 31, 0u);
    size_t at = 2;
    for (bool last = false; !last;) {
        ASSERT_LE(at + 5, idat.size());
        last = idat[at] & 1;
        EXPECT_EQ(idat[at] & 6, 0) << "a stored block";
        uint32_t length = idat[at + 1] | idat[at + 2] << 8, inverse = idat[at + 3] | idat[at + 4] << 8;
        EXPECT_EQ(length ^ 0xFFFF, inverse);
        ASSERT_LE(at + 5 + length, idat.size());
        Raw.insert(Raw.end(), &idat[at + 5], &idat[at + 5 + length]);
        at += 5 + length;
    }
    ASSERT_EQ(at + 4, idat.size());
    uint32_t a = 1, b = 0;
    for (uint8_t c : Raw) {
        a = (a + c) % 65521;
        b = (b + a) % 65521;
    }
    EXPECT_EQ(LoadBigEndian32(&idat[at]), b << 16 | a);
}

} // namespace

// Decodes the modes seen.
TEST(ScreenCapture, DecodesModes) {
    DISPLAY display;
    // xemu, an XODK title: 640x480, 32 bits.
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0xED4000, 640, 480, 2560, 3, 0x00100030), display));
    EXPECT_EQ(display.Physical, 0xED4000u);
    EXPECT_EQ(display.Width, 640u);
    EXPECT_EQ(display.Height, 480u);
    EXPECT_EQ(display.Pitch, 2560u);
    EXPECT_EQ(display.Format, PIXEL_FORMAT::X8R8G8B8);
    EXPECT_STREQ(PixelFormatName(display.Format), "X8R8G8B8");
    // A 1.6, XODK Dash at 720p and a 16-bit 5:6:5 title at 720p (pitch 2560: CR19's bits).
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x37CC000, 1280, 720, 5120, 3, 0x00100030), display));
    EXPECT_EQ(display.Pitch, 5120u);
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x3850000, 1280, 720, 2560, 2, 0x00101030), display));
    EXPECT_EQ(display.Format, PIXEL_FORMAT::R5G6B5);
    EXPECT_EQ(display.Pitch, 2560u);
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x100000, 640, 480, 1280, 2, 0x00100030), display));
    EXPECT_EQ(display.Format, PIXEL_FORMAT::X1R5G5B5);
    // 1080i: 1920 pixels, pitch 7680 needs CR25's bit (bit 11 of the 8-byte units).
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x200000, 1920, 1080, 7680, 3, 0x00100030), display));
    EXPECT_EQ(display.Pitch, 7680u);
    EXPECT_EQ(display.Height, 1080u);
    // A retail title's 640-pixel 16-bit frame buffer (CR01 0x4F, pitch 1280) in a mode whose output is 720 pixels a line (2026-12-08).
    DISPLAY_REGISTERS narrow = MakeRegisters(0x1AF4000, 720, 480, 1280, 2, 0x00100030);
    narrow.Cr01 = 0x4F;
    ASSERT_TRUE(DecodeDisplay(narrow, display));
    EXPECT_EQ(display.Width, 640u);
    EXPECT_EQ(display.Height, 480u);
    EXPECT_EQ(display.Pitch, 1280u);
    EXPECT_FALSE(display.Widescreen);
    // The AV connector's widescreen line (port 0x80D6 bit 0; the kernel writes bit 28 of the mode word | 4): the same frame shown 16:9.
    narrow.WidescreenGpio = 0x05;
    ASSERT_TRUE(DecodeDisplay(narrow, display));
    EXPECT_TRUE(display.Widescreen);
    // A retail title's 640-pixel 32-bit frame buffer (pitch 2560) scanned 704 pixels a line (CR01 0x57) in a 720-pixel mode, its registers as read on the
    // debug kit (2026-12-12): the frame is the pitch's 640 pixels; the scan's last 64 come from the next row.
    DISPLAY_REGISTERS overscan = {0x1674000, 0x2CF, 0x1DF, 0x00100030, 0x40, 0x39, 0x10, 0x83, 0x57, 0x40, 0xDF, 0x3E, 0};
    ASSERT_TRUE(DecodeDisplay(overscan, display));
    EXPECT_EQ(display.Width, 640u);
    EXPECT_EQ(display.Height, 480u);
    EXPECT_EQ(display.Pitch, 2560u);
    EXPECT_EQ(display.Format, PIXEL_FORMAT::X8R8G8B8);
    // A retail title in 1080i on the 1.6, its registers as read (2026-12-08): the output 1920 x 1080, the CRTC 540 lines (CR12 0x1B, CR07 0xF0) with 4096
    // in its offset; the frame is 1920 x 540 at 8192 bytes a line.
    DISPLAY_REGISTERS fields = {0x1FE0000, 0x77F, 0x437, 0x00100030, 0x00, 0x5F, 0x00, 0x83, 0xEF, 0x00, 0x1B, 0xF0, 0x05};
    ASSERT_TRUE(DecodeDisplay(fields, display));
    EXPECT_EQ(display.Width, 1920u);
    EXPECT_EQ(display.Height, 540u);
    EXPECT_EQ(display.Pitch, 8192u);
    EXPECT_EQ(display.Format, PIXEL_FORMAT::X8R8G8B8);
}

// Refuses a display that is off.
TEST(ScreenCapture, DisplayOff) {
    DISPLAY display;
    EXPECT_FALSE(DecodeDisplay(MakeRegisters(0xED4000, 640, 480, 2560, 0, 0x00100030), display)) << "CR28 depth 0: off";
    EXPECT_FALSE(DecodeDisplay(MakeRegisters(0xED4000, 640, 480, 2560, 1, 0x00100030), display)) << "8 bits: not one of ours";
    EXPECT_FALSE(DecodeDisplay(MakeRegisters(0, 640, 480, 2560, 3, 0x00100030), display)) << "no frame buffer";
    EXPECT_FALSE(DecodeDisplay(MakeRegisters(0xED4000, 640, 480, 1280, 3, 0x00100030), display)) << "a pitch too small for 640 32-bit pixels";
}

// Keeps the frame buffer inside the memory.
TEST(ScreenCapture, FrameBufferBounds) {
    constexpr uint32_t MB64 = 64 << 20;
    DISPLAY display;
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x37CC000, 1280, 720, 5120, 3, 0x00100030), display)); // the 1.6's XODK Dash at 720p
    EXPECT_TRUE(FitsInMemory(display, MB64));
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x3F00000, 1280, 720, 2560, 2, 0x00101030), display)); // 1.8 MB from 63 MB: past 64 MB
    EXPECT_FALSE(FitsInMemory(display, MB64));
    EXPECT_TRUE(FitsInMemory(display, 128u << 20)) << "a debug kit's 128 MB";
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(0x8000000, 640, 480, 2560, 3, 0x00100030), display)); // an address above the RAM (a mode half set)
    EXPECT_FALSE(FitsInMemory(display, MB64));
    // Exactly up to the end: the last pixel's last byte is the RAM's last byte.
    ASSERT_TRUE(DecodeDisplay(MakeRegisters(MB64 - 2560 * 480, 640, 480, 2560, 3, 0x00100030), display));
    EXPECT_TRUE(FitsInMemory(display, MB64));
}

// Converts every format to RGB.
TEST(ScreenCapture, ConvertsFormats) {
    uint8_t rgb[6];
    const uint8_t argb[8] = {0x30, 0x20, 0x10, 0xFF, 0xFF, 0xFE, 0xFD, 0x00}; // B G R X, twice
    ConvertRow(argb, PIXEL_FORMAT::X8R8G8B8, 2, rgb);
    EXPECT_EQ(memcmp(rgb, "\x10\x20\x30\xFD\xFE\xFF", 6), 0);
    const uint8_t r5g6b5[4] = {0xFF, 0xFF, 0x00, 0xF8}; // white; pure red (0xF800)
    ConvertRow(r5g6b5, PIXEL_FORMAT::R5G6B5, 2, rgb);
    EXPECT_EQ(memcmp(rgb, "\xFF\xFF\xFF\xFF\x00\x00", 6), 0);
    const uint8_t mid565[2] = {0x10, 0x84}; // 0x8410: r 16, g 32, b 16 -> 132, 130, 132
    ConvertRow(mid565, PIXEL_FORMAT::R5G6B5, 1, rgb);
    EXPECT_EQ(rgb[0], 132);
    EXPECT_EQ(rgb[1], 130);
    EXPECT_EQ(rgb[2], 132);
    const uint8_t x1r5g5b5[4] = {0xE0, 0x03, 0x1F, 0x00}; // pure green (0x03E0); pure blue (0x001F)
    ConvertRow(x1r5g5b5, PIXEL_FORMAT::X1R5G5B5, 2, rgb);
    EXPECT_EQ(memcmp(rgb, "\x00\xFF\x00\x00\x00\xFF", 6), 0);
}

// Writes a valid PNG.
TEST(ScreenCapture, WritesPNG) {
    for (auto [width, height] : {std::pair<uint32_t, uint32_t>{1, 1}, {3, 2}, {640, 480}, {1280, 720}}) {
        std::vector<uint8_t> png = WriteTestPng(width, height);
        EXPECT_EQ(png.size(), PngSize(width, height)) << width << "x" << height;
        uint32_t readWidth = 0, readHeight = 0;
        std::vector<uint8_t> raw;
        ReadTestPng(png, readWidth, readHeight, raw);
        ASSERT_EQ(readWidth, width);
        ASSERT_EQ(readHeight, height);
        ASSERT_EQ(raw.size(), (size_t)height * (1 + width * 3)) << "640x480 and 1280x720 span many stored blocks";
        bool same = true;
        for (uint32_t y = 0; y < height && same; y++) {
            const uint8_t *line = &raw[y * (1 + width * 3)];
            same = line[0] == 0;
            for (uint32_t x = 0; x < width && same; x++)
                same = line[1 + 3 * x] == (uint8_t)x && line[2 + 3 * x] == (uint8_t)y && line[3 + 3 * x] == (uint8_t)(x ^ y);
        }
        EXPECT_TRUE(same) << width << "x" << height;
    }
}

// Stops writing once the output fails.
TEST(ScreenCapture, OutputFails) {
    struct COUNTER {
        uint32_t Calls, FailAt;
    } counter = {0, 3};
    PNG_WRITER writer = {[](const void *, uint32_t, void *Context) {
                             auto &c = *static_cast<COUNTER *>(Context);
                             return ++c.Calls < c.FailAt;
                         },
                         &counter};
    EXPECT_FALSE(BeginPng(writer, 4, 4));
    uint8_t row[12] = {};
    EXPECT_FALSE(WritePngRow(writer, row));
    EXPECT_FALSE(EndPng(writer));
    EXPECT_EQ(counter.Calls, 3u) << "nothing written after the failure";
}
