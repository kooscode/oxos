// The display's registers decoded, pixels to RGB, and the PNG writer (screen_capture.h). No kernel calls, no hardware: the host unit tests run it.
#include <screen_capture/screen_capture.h>

namespace oxos::screen_capture {

namespace {

constexpr uint32_t STORED_BLOCK_MAX = 65535; // a stored deflate block's most bytes
constexpr uint32_t ADLER_BASE = 65521;       // zlib's Adler-32 modulus
constexpr uint32_t ADLER_RUN = 5552;         // bytes Adler-32's sums take before they must be reduced (zlib's NMAX)

// CRC-32 (PNG's, the polynomial 0xEDB88320 reflected), one entry per byte value, made by the compiler.
struct CRC_TABLE {
    uint32_t Entries[256];
    constexpr CRC_TABLE() : Entries() {
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            Entries[n] = c;
        }
    }
};
constexpr CRC_TABLE CRC = CRC_TABLE();

uint32_t UpdateCrc(uint32_t Crc, const uint8_t *Data, uint32_t Size) {
    for (uint32_t i = 0; i < Size; i++)
        Crc = CRC.Entries[(Crc ^ Data[i]) & 0xFF] ^ (Crc >> 8);
    return Crc;
}

void StoreBigEndian32(uint8_t *Out, uint32_t Value) {
    Out[0] = (uint8_t)(Value >> 24);
    Out[1] = (uint8_t)(Value >> 16);
    Out[2] = (uint8_t)(Value >> 8);
    Out[3] = (uint8_t)Value;
}

// Bytes out, as they are (the signature, chunk lengths and CRCs).
bool Emit(PNG_WRITER &Writer, const void *Data, uint32_t Size) {
    if (!Writer.Failed && Size && !Writer.Write(Data, Size, Writer.Context))
        Writer.Failed = true;
    return !Writer.Failed;
}

// Bytes of the IDAT chunk's data: counted into its CRC.
bool EmitChunkData(PNG_WRITER &Writer, const uint8_t *Data, uint32_t Size) {
    Writer.Crc = UpdateCrc(Writer.Crc, Data, Size);
    return Emit(Writer, Data, Size);
}

// deflate's input: stored blocks of up to 65535 bytes, each after its five-byte header; counted into Adler-32.
bool EmitRaw(PNG_WRITER &Writer, const uint8_t *Data, uint32_t Size) {
    while (Size && !Writer.Failed) {
        if (!Writer.BlockLeft) {
            uint32_t length = Writer.RawLeft < STORED_BLOCK_MAX ? Writer.RawLeft : STORED_BLOCK_MAX;
            uint8_t header[5] = {(uint8_t)(Writer.RawLeft == length ? 1 : 0), (uint8_t)length, (uint8_t)(length >> 8), (uint8_t)~length,
                                 (uint8_t)(~length >> 8)};
            EmitChunkData(Writer, header, sizeof(header));
            Writer.BlockLeft = length;
        }
        uint32_t piece = Size < Writer.BlockLeft ? Size : Writer.BlockLeft;
        for (uint32_t i = 0; i < piece; i++) {
            Writer.AdlerA += Data[i];
            Writer.AdlerB += Writer.AdlerA;
            if (++Writer.AdlerPending == ADLER_RUN) {
                Writer.AdlerA %= ADLER_BASE;
                Writer.AdlerB %= ADLER_BASE;
                Writer.AdlerPending = 0;
            }
        }
        EmitChunkData(Writer, Data, piece);
        Writer.BlockLeft -= piece;
        Writer.RawLeft -= piece;
        Data += piece;
        Size -= piece;
    }
    return !Writer.Failed;
}

uint32_t RawSize(uint32_t Width, uint32_t Height) {
    return Height * (1 + Width * 3);
}

// The IDAT chunk's data: zlib's two header bytes, the stored blocks with their headers, Adler-32.
uint32_t IdatSize(uint32_t Width, uint32_t Height) {
    uint32_t raw = RawSize(Width, Height), blocks = (raw + STORED_BLOCK_MAX - 1) / STORED_BLOCK_MAX;
    return 2 + raw + 5 * blocks + 4;
}

} // namespace

bool DecodeDisplay(const DISPLAY_REGISTERS &Registers, DISPLAY &Display) {
    uint32_t depth = Registers.Cr28 & 3;
    if (depth == 3)
        Display.Format = PIXEL_FORMAT::X8R8G8B8;
    else if (depth == 2)
        Display.Format = Registers.GeneralControl & 0x1000 ? PIXEL_FORMAT::R5G6B5 : PIXEL_FORMAT::X1R5G5B5;
    else
        return false;
    Display.Physical = Registers.Start & 0x0FFFFFFF;
    Display.Widescreen = Registers.WidescreenGpio & 1;
    Display.Width = (Registers.HDisplayEnd & 0xFFF) + 1;
    Display.Height = (Registers.VDisplayEnd & 0xFFF) + 1;
    Display.Pitch = ((uint32_t)Registers.Cr13 | (uint32_t)(Registers.Cr19 & 0xE0) << 3 | (uint32_t)(Registers.Cr25 & 0x20) << 6) * 8;
    uint32_t crtcLines = ((uint32_t)Registers.Cr12 | (uint32_t)(Registers.Cr07 & 0x02) << 7 | (uint32_t)(Registers.Cr07 & 0x40) << 3 |
                          (uint32_t)(Registers.Cr25 & 0x02) << 9) + 1;
    if (crtcLines * 2 == Display.Height) { // scanned as fields: one field's lines, twice the offset apart
        Display.Height = crtcLines;
        Display.Pitch *= 2;
    } else if (crtcLines < Display.Height) { // a 480-line frame scaled to 720 lines
        Display.Height = crtcLines;
    }
    if (Display.Pitch < Display.Width * BytesPerPixel(Display.Format)) {
        uint32_t crtcWidth = ((uint32_t)Registers.Cr01 | (uint32_t)(Registers.Cr2D & 0x02) << 7) * 8 + 8;
        if (crtcWidth < Display.Width)
            Display.Width = crtcWidth;
        // A scan up to an eighth wider than the frame's rows (a 640-pixel frame scanned 704 a line: its last pixels come from the next row) shows the
        // frame: the rows' width.
        uint32_t rowWidth = Display.Pitch / BytesPerPixel(Display.Format);
        if (rowWidth < Display.Width && rowWidth * 8 >= Display.Width * 7)
            Display.Width = rowWidth;
    }
    return Display.Physical && Display.Pitch >= Display.Width * BytesPerPixel(Display.Format);
}

bool FitsInMemory(const DISPLAY &Display, uint32_t MemorySize) {
    uint64_t end = (uint64_t)Display.Physical + (uint64_t)Display.Pitch * (Display.Height - 1) + (uint64_t)Display.Width * BytesPerPixel(Display.Format);
    return Display.Height && end <= MemorySize;
}

const char *PixelFormatName(PIXEL_FORMAT Format) {
    return Format == PIXEL_FORMAT::X8R8G8B8 ? "X8R8G8B8" : Format == PIXEL_FORMAT::R5G6B5 ? "R5G6B5" : "X1R5G5B5";
}

uint32_t BytesPerPixel(PIXEL_FORMAT Format) {
    return Format == PIXEL_FORMAT::X8R8G8B8 ? 4 : 2;
}

void ConvertRow(const uint8_t *Pixels, PIXEL_FORMAT Format, uint32_t Width, uint8_t *Rgb) {
    for (uint32_t x = 0; x < Width; x++, Rgb += 3) {
        if (Format == PIXEL_FORMAT::X8R8G8B8) {
            const uint8_t *p = Pixels + 4 * x; // B G R X in memory
            Rgb[0] = p[2];
            Rgb[1] = p[1];
            Rgb[2] = p[0];
            continue;
        }
        uint32_t v = (uint32_t)Pixels[2 * x] | (uint32_t)Pixels[2 * x + 1] << 8;
        uint32_t r, g, b = v & 31;
        if (Format == PIXEL_FORMAT::R5G6B5) {
            r = v >> 11 & 31;
            g = v >> 5 & 63;
            Rgb[1] = (uint8_t)(g << 2 | g >> 4);
        } else {
            r = v >> 10 & 31;
            g = v >> 5 & 31;
            Rgb[1] = (uint8_t)(g << 3 | g >> 2);
        }
        Rgb[0] = (uint8_t)(r << 3 | r >> 2);
        Rgb[2] = (uint8_t)(b << 3 | b >> 2);
    }
}

uint32_t PngSize(uint32_t Width, uint32_t Height) {
    return 8 + (12 + 13) + (12 + IdatSize(Width, Height)) + 12;
}

bool BeginPng(PNG_WRITER &Writer, uint32_t Width, uint32_t Height) {
    Writer.Width = Width;
    Writer.Height = Writer.RowsLeft = Height;
    Writer.RawLeft = RawSize(Width, Height);
    Writer.BlockLeft = 0;
    Writer.AdlerA = 1;
    Writer.AdlerB = 0;
    Writer.AdlerPending = 0;
    Writer.Failed = false;
    static const uint8_t SIGNATURE[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    uint8_t ihdr[4 + 4 + 13 + 4] = {0, 0, 0, 13, 'I', 'H', 'D', 'R'};
    StoreBigEndian32(ihdr + 8, Width);
    StoreBigEndian32(ihdr + 12, Height);
    ihdr[16] = 8; // bits per channel
    ihdr[17] = 2; // RGB; compression, filter and interlace methods 0
    StoreBigEndian32(ihdr + 21, ~UpdateCrc(0xFFFFFFFF, ihdr + 4, 4 + 13));
    uint8_t idat[8] = {0, 0, 0, 0, 'I', 'D', 'A', 'T'};
    StoreBigEndian32(idat, IdatSize(Width, Height));
    static const uint8_t ZLIB_HEADER[2] = {0x78, 0x01}; // deflate, 32 KB window, no dictionary; 0x7801 is a multiple of 31
    if (!Emit(Writer, SIGNATURE, sizeof(SIGNATURE)) || !Emit(Writer, ihdr, sizeof(ihdr)) || !Emit(Writer, idat, sizeof(idat)))
        return false;
    Writer.Crc = UpdateCrc(0xFFFFFFFF, idat + 4, 4);
    return EmitChunkData(Writer, ZLIB_HEADER, sizeof(ZLIB_HEADER));
}

bool WritePngRow(PNG_WRITER &Writer, const uint8_t *Rgb) {
    if (Writer.Failed || !Writer.RowsLeft)
        return false;
    static const uint8_t FILTER_NONE = 0;
    Writer.RowsLeft--;
    return EmitRaw(Writer, &FILTER_NONE, 1) && EmitRaw(Writer, Rgb, Writer.Width * 3);
}

bool EndPng(PNG_WRITER &Writer) {
    if (Writer.Failed || Writer.RowsLeft)
        return false;
    uint8_t adler[4];
    StoreBigEndian32(adler, (Writer.AdlerB % ADLER_BASE) << 16 | (Writer.AdlerA % ADLER_BASE));
    if (!EmitChunkData(Writer, adler, sizeof(adler)))
        return false;
    uint8_t end[4 + 12] = {};
    StoreBigEndian32(end, ~Writer.Crc);
    end[8] = 'I';
    end[9] = 'E';
    end[10] = 'N';
    end[11] = 'D';
    StoreBigEndian32(end + 12, ~UpdateCrc(0xFFFFFFFF, end + 8, 4));
    return Emit(Writer, end, sizeof(end));
}

} // namespace oxos::screen_capture
