// oxos_trainers.xbe: Universal Trainers' menu (XODK, spec/oxos_internal/37 §4a). oxos_trainers.xos starts it in place of a game that has a trainer
// (oxos_title_redirect), with the launch data page the game was started with. It shows the game (its title image and name), its trainer, and a switch for the
// trainer and for each cheat, with the buttons of the cheats switched during the game (their "N keys" lines). Start Game is selected at the start, so A starts
// the game with the settings as they are. Changed switches are written to the game's section of C:\OXOS\extensions\oxos_trainers.ini first; then the page is
// put back and the game started through it, a launch oxos_trainers.xos lets through, and the trainer runs as the section says.
//
// Drawn with XODK's widgets (<xodk/ui/ui.hpp>) in OXOS's theme (apps/oxos_theme): the background, panels, buttons, the cheats' list, badges, hints,
// dialogs and the launch animation are the widgets'; the logo is assets/oxos_trainers_logo.svg, drawn by the kernel's vector renderer
// (shared/graphics/vector_renderer.cpp) into canvas textures; the reticle, the "+N" badge and the incompatible band are the menu's own drawing.
#include <oxos_kernel.h>
#include <xodk/graphics/canvas.hpp>
#include <xodk/input/gamepad.hpp>
#include <xodk/title/title.hpp>
#include <xodk/ui/ui.hpp>

#include "../../../../apps/oxos_theme/oxos_theme.hpp"
#include "../trainer_file.h"
#include "oxos_trainers_logo.h" // generated from assets/oxos_trainers_logo.svg (Makefile)
#include <graphics/vector_renderer.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <string>
#include <strings.h>
#include <vector>

namespace {

// --- Files: \Device\... paths

constexpr char INI_PATH[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\extensions\\oxos_trainers.ini";
constexpr char TRAINERS_FOLDER[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\trainers\\";
constexpr char SAVED_GAMES_FOLDER[] = "\\Device\\Harddisk0\\Partition1\\UDATA\\"; // E:\UDATA\<title ID>\TitleImage.xbx: the title image a game's saves keep
constexpr ULONG MAX_FILE_BYTES = 0x400000;                                        // the largest file read whole (the ini is about 200 KB)

NTSTATUS OpenFile(const char *path, ACCESS_MASK access, ULONG disposition, HANDLE &file) {
    ANSI_STRING name;
    RtlInitAnsiString(&name, path);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    return NtCreateFile(&file, access | SYNCHRONIZE, &attributes, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, disposition,
                        FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
}

// size bytes at offset of an open file: true when all of them were read.
bool ReadAt(HANDLE file, ULONG offset, void *buffer, ULONG size) {
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = offset;
    return NT_SUCCESS(NtReadFile(file, nullptr, nullptr, nullptr, &iosb, buffer, size, &at)) && iosb.Information == size;
}

// The whole file (at most MAX_FILE_BYTES).
bool ReadWholeFile(const char *path, std::string &data) {
    HANDLE file;
    if (!NT_SUCCESS(OpenFile(path, GENERIC_READ, FILE_OPEN, file)))
        return false;
    FILE_STANDARD_INFORMATION info;
    IO_STATUS_BLOCK iosb;
    bool ok = NT_SUCCESS(NtQueryInformationFile(file, &iosb, &info, sizeof(info), FileStandardInformation)) && info.EndOfFile.QuadPart <= MAX_FILE_BYTES;
    if (ok) {
        data.resize(static_cast<std::size_t>(info.EndOfFile.QuadPart));
        ok = data.empty() || ReadAt(file, 0, data.data(), data.size());
    }
    NtClose(file);
    return ok;
}

// Replaces the file with data.
bool WriteWholeFile(const char *path, const std::string &data) {
    HANDLE file;
    if (!NT_SUCCESS(OpenFile(path, GENERIC_WRITE, FILE_OVERWRITE_IF, file)))
        return false;
    IO_STATUS_BLOCK iosb;
    LARGE_INTEGER at;
    at.QuadPart = 0;
    bool ok = NT_SUCCESS(NtWriteFile(file, nullptr, nullptr, nullptr, &iosb, const_cast<char *>(data.data()), data.size(), &at)) &&
              iosb.Information == data.size();
    NtClose(file);
    return ok;
}

// The dword at offset of data, or 0 past its end.
ULONG ReadDword(const std::string &data, ULONG offset) {
    if (offset > data.size() || data.size() - offset < 4)
        return 0;
    ULONG value;
    std::memcpy(&value, data.data() + offset, 4);
    return value;
}

// Text the debug font can draw: printable ASCII, anything else '?'.
std::string MakePlainText(const char *text, std::size_t length) {
    std::string out;
    for (std::size_t i = 0; i < length && text[i]; i++)
        out += text[i] >= 0x20 && text[i] < 0x7F ? text[i] : '?';
    return out;
}

bool SameText(const std::string &a, const char *b) {
    return strcasecmp(a.c_str(), b) == 0;
}

// --- The game: the launch data page it was started with

constexpr char OWN_NAME[] = "\\oxos_trainers.xbe";

LAUNCH_DATA_PAGE SavedPage; // the page as the game's launcher wrote it, put back to start the game
char GamePath[sizeof(SavedPage.LaunchPath)];

// The game this menu was started for, from the launch data page's path ("\Device\...\folder;name.xbe"). Without a page, the disc: oxos_trainers.xos starts
// the menu in its place when the console starts it with no page (at power-on, a disc loaded in xemu), and the page made for it here has type 0xFFFFFFFF, which
// the kernel frees as it starts the disc, so the game still gets no launch data. False when the menu was started on its own (a page that names nothing,
// or the menu).
bool ReadLaunchPage() {
    auto page = static_cast<const LAUNCH_DATA_PAGE *>(LaunchDataPage);
    if (!page) {
        std::memset(&SavedPage, 0, sizeof(SavedPage));
        SavedPage.LaunchDataType = LAUNCH_DATA_NONE;
        std::snprintf(SavedPage.LaunchPath, sizeof(SavedPage.LaunchPath), "\\Device\\CdRom0;default.xbe");
    } else if (page->LaunchPath[0]) {
        std::memcpy(&SavedPage, page, sizeof(SavedPage));
    } else {
        return false;
    }
    std::snprintf(GamePath, sizeof(GamePath), "%s", SavedPage.LaunchPath);
    char *folderEnd = std::strchr(GamePath, ';');
    if (folderEnd)
        *folderEnd = '\\';
    std::size_t length = std::strlen(GamePath), own = std::strlen(OWN_NAME);
    return length < own || strcasecmp(GamePath + length - own, OWN_NAME) != 0; // a dashboard started the menu itself
}

// Starts the game as it was started before this menu: its launch data page as the launcher wrote it (the kernel's "already tried" flag cleared) and a quick
// reboot, as a dashboard starts a title. Without a game, the dashboard.
[[noreturn]] void StartGame(bool haveGame) {
    xodk::ui::Close();
    if (!haveGame)
        xodk::title::LaunchDashboard(xodk::title::DashboardPage::MAIN);
    if (!LaunchDataPage)
        LaunchDataPage = MmAllocateContiguousMemory(sizeof(LAUNCH_DATA_PAGE));
    std::memcpy(LaunchDataPage, &SavedPage, sizeof(SavedPage));
    static_cast<LAUNCH_DATA_PAGE *>(LaunchDataPage)->Flags = 0;
    MmPersistContiguousMemory(LaunchDataPage, sizeof(LAUNCH_DATA_PAGE), TRUE);
    xodk::title::QuickReboot(); // runs XODK's exit steps, leaves the page as written here
}

// --- The game's XBE: its title ID, name and title image

constexpr ULONG XBE_BASE_ADDRESS = 0x104, XBE_HEADERS_SIZE = 0x108, XBE_TIMESTAMP = 0x114, XBE_CERTIFICATE = 0x118;
constexpr ULONG XBE_SECTION_COUNT = 0x11C, XBE_SECTION_HEADERS = 0x120;
constexpr ULONG CERTIFICATE_TITLE_ID = 0x08, CERTIFICATE_TITLE_NAME = 0x0C, TITLE_NAME_CHARS = 40;
constexpr ULONG SECTION_HEADER_BYTES = 0x38, SECTION_RAW_ADDRESS = 0x0C, SECTION_RAW_SIZE = 0x10, SECTION_NAME = 0x14;
constexpr ULONG MAX_HEADER_BYTES = 0x10000; // the image header, read whole
constexpr ULONG MAX_IMAGE_BYTES = 0x40000;  // the largest title image read
constexpr char TITLE_IMAGE_SECTION[] = "$$XTIMAGE";

struct GAME {
    ULONG TitleId = 0;
    std::string Name;  // the certificate's title name
    std::string Image; // its title image (an XPR0 texture), or empty
    ULONG Timestamp = 0; // the image header's build timestamp: which build of the game this is (trainers are made for one)
};

bool ReadGame(const char *path, GAME &game) {
    HANDLE file;
    if (!NT_SUCCESS(OpenFile(path, GENERIC_READ, FILE_OPEN, file)))
        return false;
    std::string header(0x200, '\0');
    bool ok = ReadAt(file, 0, header.data(), header.size());
    ULONG size = std::min(ReadDword(header, XBE_HEADERS_SIZE), MAX_HEADER_BYTES);
    if (ok && size > header.size()) {
        header.resize(size);
        ok = ReadAt(file, 0, header.data(), size);
    }
    ULONG base = ReadDword(header, XBE_BASE_ADDRESS);
    ULONG certificate = ReadDword(header, XBE_CERTIFICATE) - base;
    if (ok) {
        game.TitleId = ReadDword(header, certificate + CERTIFICATE_TITLE_ID);
        game.Timestamp = ReadDword(header, XBE_TIMESTAMP);
        for (ULONG i = 0; i < TITLE_NAME_CHARS && certificate + CERTIFICATE_TITLE_NAME + 2 * i + 2 <= header.size(); i++) {
            auto c = static_cast<unsigned char>(header[certificate + CERTIFICATE_TITLE_NAME + 2 * i]);
            if (!c && !header[certificate + CERTIFICATE_TITLE_NAME + 2 * i + 1])
                break;
            game.Name += c >= 0x20 && c < 0x7F && !header[certificate + CERTIFICATE_TITLE_NAME + 2 * i + 1] ? static_cast<char>(c) : '?';
        }
        ULONG sections = ReadDword(header, XBE_SECTION_COUNT), headers = ReadDword(header, XBE_SECTION_HEADERS) - base;
        for (ULONG i = 0; i < sections && i < 256; i++) {
            ULONG at = headers + i * SECTION_HEADER_BYTES, name = ReadDword(header, at + SECTION_NAME) - base;
            if (name + sizeof(TITLE_IMAGE_SECTION) > header.size() || std::memcmp(header.data() + name, TITLE_IMAGE_SECTION, sizeof(TITLE_IMAGE_SECTION)))
                continue;
            ULONG raw = ReadDword(header, at + SECTION_RAW_ADDRESS), rawSize = ReadDword(header, at + SECTION_RAW_SIZE);
            if (rawSize && rawSize <= MAX_IMAGE_BYTES) {
                game.Image.resize(rawSize);
                if (!ReadAt(file, raw, game.Image.data(), rawSize))
                    game.Image.clear();
            }
        }
    }
    NtClose(file);
    return ok;
}

// The title image a game's saved games keep (E:\UDATA\<title ID>\TitleImage.xbx), for a game whose XBE has none.
void ReadSavedGamesImage(GAME &game) {
    char path[96];
    std::snprintf(path, sizeof(path), "%s%08lx\\TitleImage.xbx", SAVED_GAMES_FOLDER, game.TitleId);
    if (!ReadWholeFile(path, game.Image) || game.Image.size() > MAX_IMAGE_BYTES)
        game.Image.clear();
}

// --- Title images: XPR0 textures (a header, then the texture), DXT-compressed or 32-bit, decoded to ARGB8888

constexpr ULONG XPR_MAGIC = 0x30525058; // "XPR0"
constexpr ULONG XPR_HEADER_SIZE = 0x08, XPR_TEXTURE_DATA = 0x10, XPR_TEXTURE_FORMAT = 0x18, XPR_TEXTURE_SIZE = 0x1C;
constexpr ULONG FORMAT_A8R8G8B8 = 0x06, FORMAT_X8R8G8B8 = 0x07, FORMAT_DXT1 = 0x0C, FORMAT_DXT3 = 0x0E, FORMAT_DXT5 = 0x0F; // swizzled or compressed
constexpr ULONG FORMAT_LINEAR_A8R8G8B8 = 0x12, FORMAT_LINEAR_X8R8G8B8 = 0x1E;

struct PICTURE {
    int Width = 0, Height = 0;
    std::vector<uint32_t> Pixels; // ARGB8888, row by row
};

uint32_t Expand565(unsigned c) {
    unsigned r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

// a weighted mix of two ARGB colours, wa:wb
uint32_t MixColours(uint32_t a, uint32_t b, unsigned wa, unsigned wb) {
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8)
        out |= ((((a >> shift) & 0xFF) * wa + ((b >> shift) & 0xFF) * wb) / (wa + wb)) << shift;
    return out;
}

// A pixel's place in a swizzled texture: the bits of x and y interleaved, x first, while both have bits left.
ULONG FindSwizzledIndex(ULONG x, ULONG y, ULONG width, ULONG height) {
    ULONG index = 0, bit = 1;
    for (ULONG mask = 1; mask < width || mask < height; mask <<= 1) {
        if (mask < width) {
            index |= x & mask ? bit : 0;
            bit <<= 1;
        }
        if (mask < height) {
            index |= y & mask ? bit : 0;
            bit <<= 1;
        }
    }
    return index;
}

// One 4x4 block of a DXT1/3/5 texture into the picture at (x, y).
void DecodeBlock(const unsigned char *block, ULONG format, PICTURE &picture, int x, int y) {
    const unsigned char *colour = format == FORMAT_DXT1 ? block : block + 8;
    unsigned c0 = colour[0] | colour[1] << 8, c1 = colour[2] | colour[3] << 8;
    uint32_t palette[4] = {Expand565(c0), Expand565(c1), 0, 0};
    if (format != FORMAT_DXT1 || c0 > c1) {
        palette[2] = MixColours(palette[0], palette[1], 2, 1);
        palette[3] = MixColours(palette[0], palette[1], 1, 2);
    } else {
        palette[2] = MixColours(palette[0], palette[1], 1, 1);
        palette[3] = 0; // transparent
    }
    ULONG indexes = colour[4] | colour[5] << 8 | colour[6] << 16 | static_cast<ULONG>(colour[7]) << 24;
    unsigned alphas[8] = {block[0], block[1]};
    if (format == FORMAT_DXT5) {
        // Eight levels between the two, or six and then 0 and 255.
        for (int i = 2; i < 8; i++) {
            if (alphas[0] > alphas[1])
                alphas[i] = ((8 - i) * alphas[0] + (i - 1) * alphas[1]) / 7;
            else
                alphas[i] = i < 6 ? ((6 - i) * alphas[0] + (i - 1) * alphas[1]) / 5 : i == 6 ? 0 : 255;
        }
    }
    unsigned long long alphaBits = 0;
    for (int i = 7; i >= 2; i--)
        alphaBits = alphaBits << 8 | block[i];
    for (int i = 0; i < 16; i++) {
        uint32_t pixel = palette[(indexes >> (2 * i)) & 3];
        if (format == FORMAT_DXT3) {
            unsigned a = (block[i / 2] >> (4 * (i & 1))) & 15;
            pixel = (pixel & 0xFFFFFF) | (a * 17) << 24;
        } else if (format == FORMAT_DXT5) {
            pixel = (pixel & 0xFFFFFF) | alphas[(alphaBits >> (3 * i)) & 7] << 24;
        }
        int px = x + (i & 3), py = y + i / 4;
        if (px < picture.Width && py < picture.Height)
            picture.Pixels[py * picture.Width + px] = pixel;
    }
}

// The title image's pixels: false for a texture this does not decode.
bool DecodeTitleImage(const std::string &xpr, PICTURE &picture) {
    if (ReadDword(xpr, 0) != XPR_MAGIC)
        return false;
    ULONG format = ReadDword(xpr, XPR_TEXTURE_FORMAT), kind = (format >> 8) & 0xFF;
    ULONG width = 1u << ((format >> 20) & 15), height = 1u << ((format >> 24) & 15), size = ReadDword(xpr, XPR_TEXTURE_SIZE);
    if (size) { // a linear texture of any size
        width = (size & 0xFFF) + 1;
        height = ((size >> 12) & 0xFFF) + 1;
    }
    ULONG data = ReadDword(xpr, XPR_HEADER_SIZE) + ReadDword(xpr, XPR_TEXTURE_DATA);
    bool dxt = kind == FORMAT_DXT1 || kind == FORMAT_DXT3 || kind == FORMAT_DXT5;
    bool argb = kind == FORMAT_A8R8G8B8 || kind == FORMAT_X8R8G8B8 || kind == FORMAT_LINEAR_A8R8G8B8 || kind == FORMAT_LINEAR_X8R8G8B8;
    ULONG bytes = dxt ? ((width + 3) / 4) * ((height + 3) / 4) * (kind == FORMAT_DXT1 ? 8 : 16) : width * height * 4;
    if ((!dxt && !argb) || width > 1024 || height > 1024 || data > xpr.size() || xpr.size() - data < bytes)
        return false;
    picture.Width = width;
    picture.Height = height;
    picture.Pixels.assign(width * height, 0);
    auto pixels = reinterpret_cast<const unsigned char *>(xpr.data() + data);
    if (dxt) {
        ULONG blockBytes = kind == FORMAT_DXT1 ? 8 : 16, across = (width + 3) / 4;
        for (ULONG by = 0; by < (height + 3) / 4; by++) {
            for (ULONG bx = 0; bx < across; bx++)
                DecodeBlock(pixels + (by * across + bx) * blockBytes, kind, picture, bx * 4, by * 4);
        }
        return true;
    }
    bool swizzled = kind == FORMAT_A8R8G8B8 || kind == FORMAT_X8R8G8B8, opaque = kind == FORMAT_X8R8G8B8 || kind == FORMAT_LINEAR_X8R8G8B8;
    for (ULONG y = 0; y < height; y++) {
        for (ULONG x = 0; x < width; x++) {
            ULONG at = swizzled ? FindSwizzledIndex(x, y, width, height) : y * width + x;
            uint32_t pixel;
            std::memcpy(&pixel, pixels + 4 * at, 4);
            picture.Pixels[y * width + x] = opaque ? pixel | 0xFF000000u : pixel;
        }
    }
    return true;
}

// --- The trainer file (.etm, trainer_file.h): its name, author and cheats

struct TRAINER {
    std::string Name, Author;
    std::vector<std::string> Cheats;
    std::vector<bool> Defaults; // each cheat's switch in the file
};

// A trainer from its file's bytes: false when they are not one.
bool ParseTrainer(const std::string &data, TRAINER &trainer) {
    if (data.size() < ETM_HEADER_BYTES || data.size() > ETM_MAX_BYTES)
        return false;
    std::vector<std::string> texts;
    for (ULONG at = ReadDword(data, ETM_TEXTS); texts.size() < ETM_MAX_CHEATS + 2 && ReadDword(data, at); at += 4) {
        ULONG text = ReadDword(data, at);
        if (text >= data.size())
            break;
        texts.push_back(MakePlainText(data.data() + text, data.size() - text));
    }
    if (texts.size() < 2)
        return false;
    trainer.Name = texts[0];
    trainer.Author = texts[1];
    ULONG switches = ReadDword(data, ETM_SWITCHES);
    for (std::size_t i = 2; i < texts.size(); i++) {
        trainer.Cheats.push_back(texts[i]);
        trainer.Defaults.push_back(switches + i - 2 < data.size() && data[switches + i - 2]);
    }
    return true;
}

bool ReadTrainer(const char *file, TRAINER &trainer) {
    std::string path = std::string(TRAINERS_FOLDER) + file, data;
    return ReadWholeFile(path.c_str(), data) && ParseTrainer(data, trainer);
}

// --- The game's section of oxos_trainers.ini: read, and written back with the switches changed

struct KEY_LINE {
    std::string Key;                    // the text before '=', trimmed
    std::string Value;                  // the text after it, trimmed
    std::size_t ValueStart, ValueBytes; // where the value is in the file
    std::size_t LineStart, LineEnd;     // the whole line, its line end included
};

std::string IniText;               // all of oxos_trainers.ini
std::vector<KEY_LINE> SectionKeys; // the game's section
std::size_t SectionEnd;            // after the section's last key line: where a missing key is added
std::string LineEnd = "\r\n";      // as the file has them

bool IsBlank(char c) {
    return c == ' ' || c == '\t';
}

// The game's section, [XXXXXXXX] (its title ID): false without one.
bool ReadSection(ULONG titleId) {
    if (!ReadWholeFile(INI_PATH, IniText))
        return false;
    if (IniText.find("\r\n") == std::string::npos)
        LineEnd = "\n";
    char name[12];
    std::snprintf(name, sizeof(name), "[%08lX]", titleId);
    bool inside = false, found = false;
    for (std::size_t line = 0; line < IniText.size();) {
        std::size_t end = IniText.find('\n', line);
        end = end == std::string::npos ? IniText.size() : end + 1;
        std::size_t start = line, stop = end;
        while (start < stop && IsBlank(IniText[start]))
            start++;
        while (stop > start && (IniText[stop - 1] == '\n' || IniText[stop - 1] == '\r' || IsBlank(IniText[stop - 1])))
            stop--;
        if (start < stop && IniText[start] == '[') {
            if (found)
                break;
            inside = strncasecmp(IniText.c_str() + start, name, std::strlen(name)) == 0;
            found = inside;
            if (inside)
                SectionEnd = end;
        } else if (inside && start < stop && IniText[start] != ';' && IniText[start] != '#') {
            std::size_t equals = IniText.find('=', start);
            if (equals != std::string::npos && equals < stop) {
                std::size_t keyEnd = equals, valueStart = equals + 1;
                while (keyEnd > start && IsBlank(IniText[keyEnd - 1]))
                    keyEnd--;
                while (valueStart < stop && IsBlank(IniText[valueStart]))
                    valueStart++;
                SectionKeys.push_back(
                    {IniText.substr(start, keyEnd - start), IniText.substr(valueStart, stop - valueStart), valueStart, stop - valueStart, line, end});
                SectionEnd = end;
            }
        }
        line = end;
    }
    return found;
}

// The number N of a cheat line "N. name", or 0 when the key is not one.
unsigned CheatNumber(const std::string &key) {
    if (key.empty() || key[0] < '0' || key[0] > '9')
        return 0;
    char *end;
    unsigned long number = std::strtoul(key.c_str(), &end, 10);
    return *end == '.' ? static_cast<unsigned>(number) : 0;
}

const KEY_LINE *FindKey(const char *key) {
    for (const KEY_LINE &line : SectionKeys) {
        if (SameText(line.Key, key))
            return &line;
    }
    return nullptr;
}

const KEY_LINE *FindCheat(unsigned number) {
    for (const KEY_LINE &line : SectionKeys) {
        if (CheatNumber(line.Key) == number)
            return &line;
    }
    return nullptr;
}

// The cheat number of a keys line "N keys", or 0 when the key is not one.
unsigned KeysCheatNumber(const std::string &key) {
    if (key.empty() || key[0] < '0' || key[0] > '9')
        return 0;
    char *end;
    unsigned long number = std::strtoul(key.c_str(), &end, 10);
    while (IsBlank(*end))
        end++;
    return SameText(end, "keys") ? static_cast<unsigned>(number) : 0;
}

// Text without the blanks at its ends.
std::string TrimText(const std::string &text) {
    std::size_t start = 0, stop = text.size();
    while (start < stop && IsBlank(text[start]))
        start++;
    while (stop > start && IsBlank(text[stop - 1]))
        stop--;
    return text.substr(start, stop - start);
}

// Text cut at each separator, each piece trimmed; empty pieces left out.
std::vector<std::string> SplitText(const std::string &text, char separator) {
    std::vector<std::string> pieces;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= text.size(); i++) {
        if (i < text.size() && text[i] != separator)
            continue;
        std::string piece = TrimText(text.substr(start, i - start));
        if (!piece.empty())
            pieces.push_back(piece);
        start = i + 1;
    }
    return pieces;
}

// In-game keys as the ini writes them, "BUTTON + BUTTON, BUTTON + BUTTON": the buttons of each combination.
using KEYS = std::vector<std::vector<std::string>>;

KEYS ReadCombinations(const std::string &text) {
    KEYS combinations;
    for (const std::string &combination : SplitText(text, ','))
        combinations.push_back(SplitText(combination, '+'));
    return combinations;
}

// The in-game keys of each of cheats cheats, from the section's "N keys = ..." lines (none for a cheat without one).
std::vector<KEYS> ReadCheatKeys(std::size_t cheats) {
    std::vector<KEYS> keys(cheats);
    for (const KEY_LINE &line : SectionKeys) {
        unsigned number = KeysCheatNumber(line.Key);
        if (number >= 1 && number <= cheats)
            keys[number - 1] = ReadCombinations(line.Value);
    }
    return keys;
}

// Some cheat has in-game keys.
bool HaveAnyKeys(const std::vector<KEYS> &keys) {
    for (const KEYS &cheat : keys) {
        if (!cheat.empty())
            return true;
    }
    return false;
}

// --- The title's trainers: "trainer N = FILE | build TIMESTAMP ... | keys N: BUTTON + BUTTON; ..." lines (spec/oxos_internal/37 §2), the menu's choice

struct CHOICE {
    std::string File;                   // its file in the trainers folder
    std::vector<ULONG> Builds;          // the game builds it is made for (XBE timestamps); empty: any build, or not known
    std::vector<KEYS> Keys;             // its cheats' in-game keys, by cheat number - 1 (shorter than its cheats when the last ones have none)
    bool Loaded = false, Readable = false;
    TRAINER Trainer;                    // once loaded: its name, author and cheats
    std::vector<bool> On;               // its switches as set in the menu
};

// The number N of a line "trainer N", or 0.
unsigned TrainerLineNumber(const std::string &key) {
    if (key.size() < 9 || strncasecmp(key.c_str(), "trainer", 7) != 0 || !IsBlank(key[7]))
        return 0;
    char *end;
    unsigned long number = std::strtoul(key.c_str() + 8, &end, 10);
    return *end == '\0' ? static_cast<unsigned>(number) : 0;
}

// The section's trainers in the order of their numbers; current (trainer =) among them, first when the lines leave it out.
std::vector<CHOICE> ReadChoices(const std::string &current) {
    std::vector<std::pair<unsigned, CHOICE>> numbered;
    for (const KEY_LINE &line : SectionKeys) {
        unsigned number = TrainerLineNumber(line.Key);
        std::vector<std::string> fields = SplitText(line.Value, '|');
        if (!number || fields.empty())
            continue;
        CHOICE choice;
        choice.File = fields[0];
        for (std::size_t i = 1; i < fields.size(); i++) {
            if (strncasecmp(fields[i].c_str(), "build ", 6) == 0) {
                for (const std::string &build : SplitText(fields[i].substr(6), ' ')) {
                    char *end;
                    ULONG timestamp = std::strtoul(build.c_str(), &end, 16);
                    if (*end == '\0')
                        choice.Builds.push_back(timestamp);
                }
            } else if (strncasecmp(fields[i].c_str(), "keys ", 5) == 0) {
                for (const std::string &cheat : SplitText(fields[i].substr(5), ';')) {
                    std::size_t colon = cheat.find(':');
                    unsigned long number = std::strtoul(cheat.c_str(), nullptr, 10);
                    if (colon == std::string::npos || number < 1 || number > ETM_MAX_CHEATS)
                        continue;
                    if (choice.Keys.size() < number)
                        choice.Keys.resize(number);
                    choice.Keys[number - 1] = ReadCombinations(cheat.substr(colon + 1));
                }
            }
        }
        numbered.push_back({number, choice});
    }
    std::stable_sort(numbered.begin(), numbered.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });
    std::vector<CHOICE> choices;
    for (auto &entry : numbered)
        choices.push_back(entry.second);
    bool listed = std::any_of(choices.begin(), choices.end(), [&](const CHOICE &choice) {
        return SameText(choice.File, current.c_str());
    });
    if (!listed) {
        CHOICE own;
        own.File = current;
        choices.insert(choices.begin(), own);
    }
    return choices;
}

// --- Writing the section back

struct EDIT {
    std::size_t At, Bytes; // the bytes of IniText replaced
    std::string Text;      // by this
};

// Text with the edits made, in the order of their place in it; at one place the added text (no bytes replaced) first, then in the order given.
std::string MakeEdits(const std::string &text, std::vector<EDIT> &edits) {
    std::stable_sort(edits.begin(), edits.end(), [](const EDIT &a, const EDIT &b) {
        return a.At < b.At || (a.At == b.At && a.Bytes == 0 && b.Bytes != 0);
    });
    std::string edited;
    std::size_t copied = 0;
    for (const EDIT &edit : edits) {
        edited.append(text, copied, edit.At - copied);
        edited += edit.Text;
        copied = edit.At + edit.Bytes;
    }
    edited.append(text, copied, std::string::npos);
    return edited;
}

// IniText with the edits made, written to the ini.
bool WriteEdits(std::vector<EDIT> &edits) {
    return WriteWholeFile(INI_PATH, MakeEdits(IniText, edits));
}

// A cheat's name as a key: no '=', no leading '[', ';' or '#' (they would end the key or make the line a section or a comment).
std::string MakeKeyText(const std::string &name) {
    std::string key = name;
    std::replace(key.begin(), key.end(), '=', '-');
    std::size_t start = key.find_first_not_of("[;# ");
    key = start == std::string::npos ? "" : TrimText(key.substr(start));
    return key.empty() ? "(no name)" : key;
}

// The section with the trainer's and each cheat's switch, written back: only the values change; a missing line is added at the section's end.
bool WriteSection(bool enabled, const std::vector<bool> &on, const TRAINER &trainer) {
    std::vector<EDIT> edits;
    auto set = [&](const KEY_LINE *line, const std::string &newLine, const char *value) {
        if (line)
            edits.push_back({line->ValueStart, line->ValueBytes, value});
        else
            edits.push_back({SectionEnd, 0, newLine + value + LineEnd});
    };
    set(FindKey("trainer_enabled"), "trainer_enabled = ", enabled ? "yes" : "no");
    for (std::size_t i = 0; i < on.size(); i++) {
        std::string key = std::to_string(i + 1) + ". " + MakeKeyText(trainer.Cheats[i]) + " = ";
        set(FindCheat(i + 1), key, on[i] ? "yes" : "no");
    }
    return WriteEdits(edits);
}

// The section for another of its trainers: trainer =, trainer_enabled and the cheat and keys lines replaced by the new trainer's, where the first of them was;
// its other lines (title, the trainer lines) stay as they are.
bool WriteOtherTrainer(bool enabled, const CHOICE &choice, const std::vector<bool> &on, const std::vector<KEYS> &keys) {
    std::string block = "trainer = " + choice.File + LineEnd + "trainer_enabled = " + (enabled ? "yes" : "no") + LineEnd;
    for (std::size_t i = 0; i < on.size(); i++) {
        block += std::to_string(i + 1) + ". " + MakeKeyText(choice.Trainer.Cheats[i]) + " = " + (on[i] ? "yes" : "no") + LineEnd;
        if (i >= keys.size() || keys[i].empty())
            continue;
        block += std::to_string(i + 1) + " keys = ";
        for (std::size_t c = 0; c < keys[i].size(); c++) {
            for (std::size_t b = 0; b < keys[i][c].size(); b++)
                block += (b ? " + " : c ? ", " : "") + keys[i][c][b];
        }
        block += LineEnd;
    }
    std::vector<EDIT> edits;
    for (const KEY_LINE &line : SectionKeys) {
        if (SameText(line.Key, "trainer") || SameText(line.Key, "trainer_enabled") || CheatNumber(line.Key) || KeysCheatNumber(line.Key)) {
            edits.push_back({line.LineStart, line.LineEnd - line.LineStart, edits.empty() ? block : ""});
        }
    }
    if (edits.empty())
        edits.push_back({SectionEnd, 0, block});
    return WriteEdits(edits);
}

// --- New and deleted trainers: the trainers folder against the ini, first thing at every start of the menu (spec/oxos_internal/37 §7.3)
//
// A first pass lists the folder's file names and the names the ini knows (trainer =, trainer N =, the [unusable trainers] section); only the files it does not
// know are read. Each is added to the section of each title ID it lists, as that title's next "trainer N" (the section's own trainer becoming trainer 1), or
// gets a new section; a file OXOS cannot use as a trainer gets a line in [unusable trainers], so it is not read again. The lines of names whose files are
// gone are removed (RemoveDeletedTrainers): a section whose trainer = file is gone gets another of its trainers, switched off (RechooseTrainers), and a
// section left without any is removed, so the menu no longer comes up for that game. The ini is written once, when something changed, before the game's
// section is read: a trainer copied in for this game can be chosen at once. With more than NEW_TRAINERS_SHOWN new files the menu shows a refresh screen
// meanwhile (ShowRefresh). How long each part took is written to C:\OXOS\log\oxos_trainers_scan.log when the extension's section of oxos_extensions.ini
// says logging_enabled = yes.

constexpr char TRAINERS_FOLDER_NAME[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\trainers";
constexpr char SCAN_LOG_PATH[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\log\\oxos_trainers_scan.log";
constexpr char UNUSABLE_SECTION[] = "unusable trainers";
constexpr std::size_t NEW_TRAINERS_SHOWN = 50; // more new trainers than this: the refresh screen while they are read

constexpr char EXTENSIONS_INI_PATH[] = "\\Device\\Harddisk0\\Partition2\\OXOS\\oxos_extensions.ini";

// The menu may write its log file: the extension's section of oxos_extensions.ini, [oxos_trainers], says logging_enabled = yes (spec 34 §5.1, the
// same switch the kernel and the SDK apply to the extension's oxos_log lines).
bool IsLoggingEnabled() {
    std::string ini;
    if (!ReadWholeFile(EXTENSIONS_INI_PATH, ini))
        return false;
    bool inside = false;
    for (std::size_t line = 0; line < ini.size();) {
        std::size_t end = ini.find('\n', line);
        end = end == std::string::npos ? ini.size() : end + 1;
        std::string text = ini.substr(line, end - line);
        while (!text.empty() && (text.back() == '\r' || text.back() == '\n'))
            text.pop_back();
        text = TrimText(text);
        std::size_t equals = text.find('=');
        if (!text.empty() && text[0] == '[')
            inside = SameText(text, "[oxos_trainers]");
        else if (inside && equals != std::string::npos && SameText(TrimText(text.substr(0, equals)), "logging_enabled"))
            return SameText(TrimText(text.substr(equals + 1)), "yes");
        line = end;
    }
    return false;
}

constexpr NTSTATUS LISTING_ENDED = static_cast<NTSTATUS>(0x80000006); // STATUS_NO_MORE_FILES: a folder listing's end
constexpr NTSTATUS LISTING_EMPTY = static_cast<NTSTATUS>(0xC000000F); // STATUS_NO_SUCH_FILE: the first query of an empty folder

// The names of the .etm files in C:\OXOS\trainers: false when the folder could not be read to its end (no file is then taken for deleted).
bool ListTrainerFiles(std::vector<std::string> &names) {
    ANSI_STRING name;
    RtlInitAnsiString(&name, TRAINERS_FOLDER_NAME);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, &name, OBJ_CASE_INSENSITIVE, nullptr, nullptr);
    IO_STATUS_BLOCK iosb;
    HANDLE folder;
    if (!NT_SUCCESS(NtOpenFile(&folder, FILE_LIST_DIRECTORY | SYNCHRONIZE, &attributes, &iosb, FILE_SHARE_READ,
                               FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT)))
        return false;
    alignas(8) static unsigned char buffer[16384];
    bool complete = false;
    for (bool first = true;; first = false) {
        NTSTATUS status = NtQueryDirectoryFile(folder, nullptr, nullptr, nullptr, &iosb, buffer, sizeof(buffer), FileDirectoryInformation, nullptr, first);
        if (!NT_SUCCESS(status)) {
            complete = status == LISTING_ENDED || status == LISTING_EMPTY;
            break;
        }
        for (ULONG offset = 0;;) {
            auto entry = reinterpret_cast<FILE_DIRECTORY_INFORMATION *>(buffer + offset);
            std::string file(entry->FileName, entry->FileNameLength);
            if (!(entry->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && file.size() > 4 && SameText(file.substr(file.size() - 4), ".etm"))
                names.push_back(file);
            if (!entry->NextEntryOffset)
                break;
            offset += entry->NextEntryOffset;
        }
    }
    NtClose(folder);
    return complete;
}

std::string MakeLowerCase(std::string text) {
    for (char &c : text)
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return text;
}

// The game builds a trainer checks for (the XBE timestamp at 0x10114, compared in its code): "4158CC50", several separated by spaces; "hidden" when it reads
// 0x10114 but its compare is not plain code (a checksum), "unknown" when its code does not read 0x10114 as such (no check, or an encoded body). The menu
// takes both for any build; the pack's index reads them properly.
std::string ReadTrainerBuilds(const std::string &data) {
    static const unsigned char TIMESTAMP[4] = {0x14, 0x01, 0x01, 0x00};
    auto byteAt = [&](std::size_t at) {
        return at < data.size() ? static_cast<unsigned char>(data[at]) : 0;
    };
    std::vector<ULONG> builds;
    bool reads = false;
    for (std::size_t at = 1; at + 4 <= data.size(); at++) {
        if (std::memcmp(data.data() + at, TIMESTAMP, 4) != 0)
            continue;
        reads = true;
        unsigned char op = byteAt(at - 1), before = at >= 2 ? byteAt(at - 2) : 0;
        std::size_t immediate = 0;
        if (op == 0x3D && before == 0x81) {
            immediate = at + 4; // cmp dword [0x10114], imm32
        } else if (op == 0xA1 || (before == 0x8B && (op & 0xC7) == 0x05)) {
            for (std::size_t next = at + 4; next < at + 16 && !immediate; next++) { // mov reg, [0x10114] ... cmp reg, imm32
                if (byteAt(next) == 0x3D || (byteAt(next) == 0x81 && byteAt(next + 1) >= 0xF8))
                    immediate = byteAt(next) == 0x3D ? next + 1 : next + 2;
            }
        } else if (op >= 0xB8 && op <= 0xBF && byteAt(at + 4) == 0x81 && byteAt(at + 5) >= 0x38 && byteAt(at + 5) <= 0x3F) {
            immediate = at + 6; // mov reg, 0x10114; cmp dword [reg], imm32
        }
        ULONG build = immediate ? ReadDword(data, immediate) : 0;
        if (build >= 0x30000000 && build <= 0x48000000 && std::find(builds.begin(), builds.end(), build) == builds.end())
            builds.push_back(build);
    }
    if (builds.empty())
        return reads ? "hidden" : "unknown";
    std::sort(builds.begin(), builds.end());
    std::string text;
    for (ULONG build : builds) {
        char hex[12];
        std::snprintf(hex, sizeof(hex), "%s%08lX", text.empty() ? "" : " ", build);
        text += hex;
    }
    return text;
}

// A title ID a trainer lists: two capital letters (the publisher) and a number. The list often has no terminating 0, so what follows the last ID is other data.
bool IsTitleId(ULONG id) {
    ULONG a = id >> 24, b = (id >> 16) & 0xFF;
    return a >= 'A' && a <= 'Z' && b >= 'A' && b <= 'Z';
}

// One section of the ini as the scan sees it.
struct SCANNED_SECTION {
    std::size_t End = 0;         // after its last key line: where lines are added
    std::string Trainer;         // its trainer =
    unsigned LastNumber = 0;     // its highest "trainer N"
    std::size_t Start = 0;       // where it begins when it is removed: the blank line and comment lines right above its [header], or the header
    bool Removed = false;        // removed by this scan: none of its trainers is left
};

// A line of the ini that names a trainer file.
struct LISTED_LINE {
    std::string File;            // the file's name, lower case
    std::size_t Start, End;      // the line, its line end included
    std::size_t Section;         // its section, in SCAN::Sections
    bool Chosen;                 // trainer = (else trainer N =, or a line of [unusable trainers])
};

struct SCAN {
    std::string Ini;                                   // the ini as read
    std::string LineEnd = "\r\n";                      // as the file has them
    std::vector<std::pair<std::string, SCANNED_SECTION>> Sections; // by name, lower case
    std::vector<std::string> Known;                    // the trainer file names the ini knows, lower case
    std::vector<LISTED_LINE> Listed;                   // the lines that name them
    std::vector<EDIT> Edits;                           // the lines added and removed
    std::size_t Unusable = 0;                          // of the new files, those [unusable trainers] got
    std::size_t Deleted = 0;                           // the files the ini names that are gone from the folder
    std::vector<std::string> Rechoose;                 // the sections whose trainer = file is gone, but not all their trainers
};

// What the last scan found, for the menu started on its own (DrawRefreshDone).
struct SCAN_RESULT {
    std::size_t Files = 0;    // trainer files in the folder
    std::size_t Added = 0;    // new ones added to the ini as trainers
    std::size_t Unusable = 0; // new ones OXOS cannot use
    std::size_t Deleted = 0;  // files the ini named that are gone, their lines removed
    bool Written = true;      // the ini was written, or did not need to be
};

SCAN_RESULT ScanResult;

SCANNED_SECTION *FindScannedSection(SCAN &scan, const std::string &name) {
    for (auto &section : scan.Sections) {
        if (section.first == name && !section.second.Removed)
            return &section.second;
    }
    return nullptr;
}

// The ini's sections and the trainer file names it knows. Only section lines, "trainer..." lines and the [unusable trainers] section's lines are taken
// apart; every other line only moves its section's end (the console reads the 245 KB ini at every start of the menu).
void ReadScannedIni(SCAN &scan) {
    if (scan.Ini.find("\r\n") == std::string::npos && !scan.Ini.empty())
        scan.LineEnd = "\n";
    const char *text = scan.Ini.data();
    std::size_t size = scan.Ini.size();
    SCANNED_SECTION *section = nullptr;
    bool unusable = false;
    std::size_t above = std::string::npos; // the blank line and comment lines right above this line: where they start
    for (std::size_t line = 0; line < size;) {
        const char *newline = static_cast<const char *>(std::memchr(text + line, '\n', size - line));
        std::size_t end = newline ? newline - text + 1 : size, start = line;
        while (start < end && IsBlank(text[start]))
            start++;
        char first = start < end ? text[start] : '\n';
        bool trainerLine = (first == 't' || first == 'T') && end - start > 7 && strncasecmp(text + start, "trainer", 7) == 0;
        if (first == '[') {
            const char *close = static_cast<const char *>(std::memchr(text + start, ']', end - start));
            if (close) {
                std::size_t removalStart = above == std::string::npos ? line : above;
                scan.Sections.push_back({MakeLowerCase(std::string(text + start + 1, close)), SCANNED_SECTION{end, "", 0, removalStart}});
                section = &scan.Sections.back().second;
                unusable = scan.Sections.back().first == UNUSABLE_SECTION;
            }
        } else if (section && first != ';' && first != '#' && first != '\r' && first != '\n') {
            section->End = end;
            if (trainerLine || unusable) {
                std::string lineText(text + start, end - start);
                std::size_t equals = lineText.find('=');
                if (equals != std::string::npos) {
                    std::string key = TrimText(lineText.substr(0, equals)), value = lineText.substr(equals + 1);
                    while (!value.empty() && (value.back() == '\r' || value.back() == '\n'))
                        value.pop_back();
                    value = TrimText(value);
                    unsigned number = TrainerLineNumber(key);
                    std::size_t index = scan.Sections.size() - 1;
                    if (unusable) {
                        scan.Known.push_back(MakeLowerCase(key));
                        scan.Listed.push_back({scan.Known.back(), line, end, index, false});
                    }
                    if (SameText(key, "trainer"))
                        section->Trainer = value;
                    section->LastNumber = std::max(section->LastNumber, number);
                    if (!unusable && (number || SameText(key, "trainer"))) {
                        scan.Known.push_back(MakeLowerCase(TrimText(value.substr(0, value.find('|')))));
                        scan.Listed.push_back({scan.Known.back(), line, end, index, number == 0});
                    }
                }
            }
        }
        if (first == '\r' || first == '\n')
            above = line;
        else if (first == ';' || first == '#')
            above = above == std::string::npos ? line : above;
        else
            above = std::string::npos;
        line = end;
    }
}

// A trainer line for file: "trainer N = FILE | build ...".
std::string MakeTrainerLine(SCAN &scan, unsigned number, const std::string &file, const std::string &builds) {
    return "trainer " + std::to_string(number) + " = " + file + " | build " + builds + scan.LineEnd;
}

// A new file, read and added to the ini (to its titles' sections, a new section, or [unusable trainers]).
void AddTrainer(SCAN &scan, const std::string &file) {
    std::string data;
    TRAINER trainer;
    std::vector<ULONG> ids;
    bool read = ReadWholeFile((std::string(TRAINERS_FOLDER) + file).c_str(), data) && ParseTrainer(data, trainer);
    for (int i = 0; read && i < 3; i++) {
        ULONG id = ReadDword(data, ReadDword(data, ETM_TITLE_IDS) + 4 * i);
        if (IsTitleId(id))
            ids.push_back(id);
    }
    const char *unusable = nullptr;
    if (!read)
        unusable = "not a trainer file";
    else if (ReadDword(data, ETM_HELPER_ENTRY))
        unusable = "needs a dashboard's helper routines";
    else if (ids.empty())
        unusable = "no title ID";
    if (unusable) {
        SCANNED_SECTION *section = FindScannedSection(scan, UNUSABLE_SECTION);
        if (!section) {
            scan.Edits.push_back({scan.Ini.size(), 0, scan.LineEnd + "[" + UNUSABLE_SECTION + "]" + scan.LineEnd});
            scan.Sections.push_back({UNUSABLE_SECTION, SCANNED_SECTION{scan.Ini.size(), "", 0}});
            section = &scan.Sections.back().second;
        }
        scan.Edits.push_back({section->End, 0, file + " = " + unusable + scan.LineEnd});
        scan.Unusable++;
        return;
    }
    std::string builds = ReadTrainerBuilds(data);
    for (ULONG id : ids) {
        char name[12];
        std::snprintf(name, sizeof(name), "%08lx", id);
        SCANNED_SECTION *section = FindScannedSection(scan, name);
        if (!section) {
            // A title new to the ini: its section, with this trainer, off, and its cheats as the file has them.
            char header[16];
            std::snprintf(header, sizeof(header), "[%08lX]", id);
            std::string text = scan.LineEnd + "; " + MakeKeyText(trainer.Name) + scan.LineEnd + header + scan.LineEnd;
            text += "title = " + MakeKeyText(trainer.Name) + scan.LineEnd + "trainer = " + file + scan.LineEnd + "trainer_enabled = no" + scan.LineEnd;
            for (std::size_t i = 0; i < trainer.Cheats.size(); i++)
                text += std::to_string(i + 1) + ". " + MakeKeyText(trainer.Cheats[i]) + " = " + (trainer.Defaults[i] ? "yes" : "no") + scan.LineEnd;
            scan.Edits.push_back({scan.Ini.size(), 0, text});
            scan.Sections.push_back({name, SCANNED_SECTION{scan.Ini.size(), file, 0}});
            continue;
        }
        if (section->Trainer.empty()) {
            // A section without a trainer (or written by hand without one): this one becomes its trainer.
            scan.Edits.push_back({section->End, 0, "trainer = " + file + scan.LineEnd});
            section->Trainer = file;
            continue;
        }
        if (!section->LastNumber) {
            // The section's own trainer becomes trainer 1.
            std::string own;
            ReadWholeFile((std::string(TRAINERS_FOLDER) + section->Trainer).c_str(), own);
            scan.Edits.push_back({section->End, 0, MakeTrainerLine(scan, 1, section->Trainer, own.empty() ? "unknown" : ReadTrainerBuilds(own))});
            section->LastNumber = 1;
        }
        section->LastNumber++;
        scan.Edits.push_back({section->End, 0, MakeTrainerLine(scan, section->LastNumber, file, builds)});
    }
}

// The lines of the trainer files the ini names that are gone from the folder (present: the folder's names, lower case, sorted), removed. A section whose
// trainer = file is gone keeps its other trainers and gets one of them after the ini is written (RechooseTrainers); with none left it is removed.
void RemoveDeletedTrainers(SCAN &scan, const std::vector<std::string> &present) {
    auto isGone = [&](const LISTED_LINE &listed) {
        return !std::binary_search(present.begin(), present.end(), listed.File);
    };
    std::vector<std::string> gone;
    for (const LISTED_LINE &listed : scan.Listed) {
        if (isGone(listed))
            gone.push_back(listed.File);
    }
    std::sort(gone.begin(), gone.end());
    scan.Deleted = std::unique(gone.begin(), gone.end()) - gone.begin();
    if (!scan.Deleted)
        return;
    for (std::size_t s = 0; s < scan.Sections.size(); s++) {
        bool chosenGone = false, otherLeft = false;
        for (const LISTED_LINE &listed : scan.Listed) {
            if (listed.Section != s)
                continue;
            if (listed.Chosen)
                chosenGone = isGone(listed);
            else if (!isGone(listed))
                otherLeft = true;
        }
        if (!chosenGone)
            continue;
        SCANNED_SECTION &section = scan.Sections[s].second;
        if (otherLeft) {
            scan.Rechoose.push_back(scan.Sections[s].first);
            continue;
        }
        scan.Edits.push_back({section.Start, section.End - section.Start, ""});
        section.Removed = true;
    }
    for (const LISTED_LINE &listed : scan.Listed) {
        if (isGone(listed) && !listed.Chosen && !scan.Sections[listed.Section].second.Removed)
            scan.Edits.push_back({listed.Start, listed.End - listed.Start, ""});
    }
}

// Each section whose trainer = file is gone: the first of its trainers that can be read becomes its trainer, switched off, with that trainer's cheats as
// its file has them and its keys (written as the menu writes a choice). False when a section could not be written.
bool RechooseTrainers(const std::vector<std::string> &sections) {
    bool written = true;
    for (const std::string &name : sections) {
        SectionKeys.clear();
        const KEY_LINE *current = ReadSection(std::strtoul(name.c_str(), nullptr, 16)) ? FindKey("trainer") : nullptr;
        if (!current)
            continue;
        for (CHOICE &choice : ReadChoices(current->Value)) {
            if (!ReadTrainer(choice.File.c_str(), choice.Trainer))
                continue;
            written = WriteOtherTrainer(false, choice, choice.Trainer.Defaults, choice.Keys) && written;
            break;
        }
    }
    SectionKeys.clear();
    return written;
}

// The scan: false only when the ini could not be written. With more than NEW_TRAINERS_SHOWN new trainers, showProgress (when given) is called before each
// is read and once at the end, with how many are done of how many.
bool ScanTrainers(void (*showProgress)(std::size_t done, std::size_t total)) {
    ULONGLONG frequency = static_cast<ULONGLONG>(KeQueryPerformanceFrequency().QuadPart);
    auto now = [&]() {
        return static_cast<ULONGLONG>(KeQueryPerformanceCounter().QuadPart);
    };
    // Milliseconds with one decimal ("12.3"), without floating point in the formatting.
    auto milliseconds = [&](ULONGLONG from, ULONGLONG to) {
        ULONGLONG tenths = (to - from) * 10000 / frequency;
        char text[24];
        std::snprintf(text, sizeof(text), "%lu.%lu", static_cast<unsigned long>(tenths / 10), static_cast<unsigned long>(tenths % 10));
        return std::string(text);
    };
    ULONGLONG start = now();
    std::vector<std::string> files;
    bool complete = ListTrainerFiles(files);
    ULONGLONG listed = now();
    SCAN scan;
    ReadWholeFile(INI_PATH, scan.Ini);
    ReadScannedIni(scan);
    std::sort(scan.Known.begin(), scan.Known.end());
    if (complete) {
        std::vector<std::string> present;
        for (const std::string &file : files)
            present.push_back(MakeLowerCase(file));
        std::sort(present.begin(), present.end());
        RemoveDeletedTrainers(scan, present);
    }
    std::vector<std::string> added;
    for (const std::string &file : files) {
        if (!std::binary_search(scan.Known.begin(), scan.Known.end(), MakeLowerCase(file)))
            added.push_back(file);
    }
    ULONGLONG compared = now();
    bool showing = showProgress && added.size() > NEW_TRAINERS_SHOWN;
    for (std::size_t i = 0; i < added.size(); i++) {
        if (showing)
            showProgress(i, added.size());
        AddTrainer(scan, added[i]);
    }
    if (showing)
        showProgress(added.size(), added.size());
    ULONGLONG read = now();
    // An ini that was empty or missing gets a first line saying what it is.
    if (scan.Ini.empty() && !scan.Edits.empty()) {
        std::string first = "; C:\\OXOS\\extensions\\oxos_trainers.ini: Universal Trainers, built by the trainer menu from C:\\OXOS\\trainers\\.";
        scan.Edits.insert(scan.Edits.begin(), {0, 0, first + scan.LineEnd});
    }
    bool written = scan.Edits.empty() || WriteWholeFile(INI_PATH, MakeEdits(scan.Ini, scan.Edits));
    if (written)
        written = RechooseTrainers(scan.Rechoose);
    ScanResult = {files.size(), added.size() - scan.Unusable, scan.Unusable, scan.Deleted, written};
    ULONGLONG done = now();
    std::string log = "Trainer scan: " + std::to_string(files.size()) + " files listed in " + milliseconds(start, listed) + " ms; the ini (" +
                      std::to_string(scan.Ini.size() / 1024) + " KB, " + std::to_string(scan.Known.size()) + " names) read and compared in " +
                      milliseconds(listed, compared) + " ms; " + std::to_string(added.size()) + " new read and added in " + milliseconds(compared, read) +
                      " ms; " + std::to_string(scan.Deleted) + " deleted removed; " +
                      (scan.Edits.empty() ? "nothing to write" : written ? "ini written" : "ini NOT written") + " in " + milliseconds(read, done) +
                      " ms. Total " + milliseconds(start, done) + " ms.\r\n";
    if (IsLoggingEnabled())
        WriteWholeFile(SCAN_LOG_PATH, log);
    return written;
}

// --- Drawing: XODK's widgets in OXOS's theme

namespace canvas = xodk::graphics::canvas;
namespace gamepad = xodk::input::gamepad;
namespace ui = xodk::ui;
using ui::Blend;
using ui::Colour;
using ui::Rect;

constexpr float HEIGHT = 480; // the widgets' screen is 480 units tall, 640 or 854 wide (ui::GetScreenArea)
constexpr float PI = std::numbers::pi_v<float>;

// A ring's arc from angle a0 to a1 (radians), width wide, added to what is under it: the reticle's.
void StrokeArc(float cx, float cy, float r, float width, float a0, float a1, Colour colour) {
    int steps = std::max(2, static_cast<int>((a1 - a0) * r / 4));
    std::vector<canvas::Vertex> vertices;
    std::vector<int> indexes;
    for (int i = 0; i <= steps; i++) {
        float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(steps), c = std::cos(a), s = std::sin(a);
        vertices.push_back({{cx + (r + width / 2) * c, cy + (r + width / 2) * s}, colour, {}});
        vertices.push_back({{cx + (r - width / 2) * c, cy + (r - width / 2) * s}, colour, {}});
        if (i) {
            int k = 2 * i;
            indexes.insert(indexes.end(), {k - 2, k - 1, k, k, k - 1, k + 1});
        }
    }
    canvas::DrawGeometry(nullptr, vertices.data(), static_cast<int>(vertices.size()), indexes.data(), static_cast<int>(indexes.size()), Blend::ADD);
}

// STOPGAP until XODK's button glyphs have the D-pad's directions: a small triangle pointing left (direction -1) or right (1), its point at x.
void DrawArrow(float x, float y, int direction, Colour colour) {
    float back = x - 7.0f * static_cast<float>(direction);
    ui::FillPolygon({{x, y + 5}, {back, y}, {back, y + 10}}, colour, colour);
}

// --- The logo: assets/oxos_trainers_logo.svg's two pictures (the X in metal, then green), the top LOGO_HEIGHT rows of the 640x480 scene

constexpr float LOGO_WIDTH = 640;
constexpr int LOGO_HEIGHT = 104;

canvas::Texture *LogoStart, *LogoEnd; // the logo's two pictures, added to what is under them

void MakeLogo() {
    namespace vr = oxos::graphics::vector_renderer;
    unsigned scratchBytes = 0;
    if (vr::Check(OXOS_TRAINERS_LOGO_SCENE, sizeof(OXOS_TRAINERS_LOGO_SCENE), &scratchBytes))
        return;
    std::vector<unsigned> scratch(scratchBytes / 4 + 1), frame(vr::W * vr::H);
    std::vector<uint32_t> picture(vr::W * LOGO_HEIGHT);
    for (vr::Phase phase : {vr::START, vr::END}) {
        vr::Render(OXOS_TRAINERS_LOGO_SCENE, sizeof(OXOS_TRAINERS_LOGO_SCENE), phase, frame.data(), scratch.data());
        for (std::size_t i = 0; i < picture.size(); i++)
            picture[i] = frame[i] | 0xFF000000u;
        (phase == vr::START ? LogoStart : LogoEnd) = canvas::CreateTexture(vr::W, LOGO_HEIGHT, picture.data(), canvas::Filter::LINEAR);
    }
}

// The logo at the top: the metal X fades in, turns green (as the boot splash does), then breathes.
void DrawLogo() {
    float t = ui::GetTime(), fadeIn = ui::SmoothStep(t / 0.5f), toGreen = ui::SmoothStep((t - 0.5f) / 1.0f);
    Rect where{(ui::GetScreenArea().w - LOGO_WIDTH) / 2, 2, LOGO_WIDTH, static_cast<float>(LOGO_HEIGHT)};
    if (LogoStart && toGreen < 1)
        canvas::DrawTexture(LogoStart, where, Colour{1, 1, 1, fadeIn * (1 - toGreen)}, Blend::ADD);
    if (LogoEnd && toGreen > 0) {
        float breath = t > 1.5f ? 0.12f * (1 + std::sin((t - 1.5f) * 2.2f)) : 0;
        canvas::DrawTexture(LogoEnd, where, Colour{1, 1, 1, std::min(1.0f, toGreen + breath)}, Blend::ADD);
        if (breath > 0)
            canvas::DrawTexture(LogoEnd, where, Colour{1, 1, 1, breath}, Blend::ADD);
    }
}

// --- The menu

constexpr float EDGE = 22; // the screen's edge to the card, and the list to the other edge
constexpr float CARD_Y = 136, CARD_W = 186, CARD_H = 306, GAP = 12;
constexpr float LIST_Y = 136, LIST_H = 306;
constexpr float START_Y = LIST_Y + 12, START_H = 42;
constexpr float TRAINER_Y = START_Y + START_H + 12, ROW_H = 26;
constexpr float CHEATS_Y = TRAINER_Y + ROW_H + 26; // the first cheat row
constexpr int MOST_VISIBLE_CHEATS = 7; // one fewer when the trainer has in-game keys: the keys strip takes the last row
constexpr float IMAGE_SIZE = 128;
constexpr float SWITCH_W = 44, SWITCH_H = 18;
constexpr float SWITCH_FROM_END = 56; // the switches, from the list's inner end
constexpr float HINTS_Y = HEIGHT - 32;

enum ITEM { START_ITEM = 0, TRAINER_ITEM = 1, FIRST_CHEAT = 2 };

struct MENU {
    bool HaveGame = false;         // the menu was started for a game (the launch data page names one)
    bool HaveTrainer = false;      // the game has a trainer that could be read
    bool HaveSection = false;      // the ini has the game's section (the scan removes it when all the game's trainers were deleted)
    const char *Problem = nullptr; // why there is no trainer to set (the screen says so; A starts the game)
    GAME Game;                     // the game's name, title ID, build and title image, from its XBE
    TRAINER Trainer;               // the trainer shown: its name, author, cheats and their defaults
    bool Enabled = false;          // its TRAINER switch
    std::vector<bool> On;          // each cheat's switch
    std::vector<KEYS> Keys;        // each cheat's in-game keys: combinations of buttons
    bool HaveKeys = false;         // some cheat has them
    std::vector<CHOICE> Choices;   // the title's trainers, LEFT and RIGHT switch between them
    int Choice = 0;                // the one shown
    int SavedChoice = 0;           // the one the section names (trainer =)
    bool Changed = false;          // a switch or the trainer was changed: Start Game saves the section
    int Selected = START_ITEM;     // the selected row: Start Game, the trainer, or a cheat
    ui::ListState CheatList;          // the cheats' list: its scroll, its selection bar, when its selection moved (the marquees)
    PICTURE Picture;                  // the title image, decoded
    canvas::Texture *Image = nullptr; // and as a texture, once the screen is open
    bool Saved = true;                // the section was written, or did not need to be
};

MENU Menu; // everything the menu shows, and where it is

// How many cheat rows the list shows.
int CountVisibleCheats() {
    return Menu.HaveKeys ? MOST_VISIBLE_CHEATS - 1 : MOST_VISIBLE_CHEATS;
}

int CountItems() {
    return Menu.HaveTrainer ? FIRST_CHEAT + static_cast<int>(Menu.On.size()) : 1;
}

// The menu's contents: the game from the launch data page, its section, its trainer, its title image.
void LoadMenu() {
    Menu.HaveGame = ReadLaunchPage();
    if (!Menu.HaveGame) {
        Menu.Problem = "Start a game that has a trainer.";
        return;
    }
    if (!ReadGame(GamePath, Menu.Game)) {
        Menu.Problem = "The game's XBE cannot be read.";
        return;
    }
    if (Menu.Game.Image.empty())
        ReadSavedGamesImage(Menu.Game);
    if (!DecodeTitleImage(Menu.Game.Image, Menu.Picture))
        Menu.Picture = {};
    Menu.HaveSection = ReadSection(Menu.Game.TitleId);
    const KEY_LINE *file = Menu.HaveSection ? FindKey("trainer") : nullptr;
    if (!file || !ReadTrainer(file->Value.c_str(), Menu.Trainer)) {
        Menu.Problem = file ? "Its trainer file cannot be read." : "No trainer for this game.";
        return;
    }
    Menu.Choices = ReadChoices(file->Value);
    for (std::size_t i = 0; i < Menu.Choices.size(); i++) {
        if (SameText(Menu.Choices[i].File, file->Value.c_str()))
            Menu.Choice = Menu.SavedChoice = static_cast<int>(i);
    }
    Menu.HaveTrainer = true;
    const KEY_LINE *enabled = FindKey("trainer_enabled");
    Menu.Enabled = enabled && SameText(enabled->Value, "yes");
    for (std::size_t i = 0; i < Menu.Trainer.Cheats.size(); i++) {
        const KEY_LINE *line = FindCheat(i + 1);
        Menu.On.push_back(line ? SameText(line->Value, "yes") : static_cast<bool>(Menu.Trainer.Defaults[i]));
    }
    // The keys: the section's "N keys" lines, else the trainer line's.
    Menu.Keys = ReadCheatKeys(Menu.Trainer.Cheats.size());
    const CHOICE &choice = Menu.Choices[Menu.Choice];
    if (!HaveAnyKeys(Menu.Keys)) {
        for (std::size_t i = 0; i < Menu.Keys.size() && i < choice.Keys.size(); i++)
            Menu.Keys[i] = choice.Keys[i];
    }
    Menu.HaveKeys = HaveAnyKeys(Menu.Keys);
}

void Select(int item) {
    Menu.Selected = std::clamp(item, 0, CountItems() - 1);
}

// The trainer is made for the running game's build (or for any build, or its build is not known).
bool FitsGame(const CHOICE &choice) {
    return choice.Builds.empty() || std::find(choice.Builds.begin(), choice.Builds.end(), Menu.Game.Timestamp) != choice.Builds.end();
}

// The shown trainer can be switched on: it is made for this build of the game. One made for another build stays off: the build is read from the
// trainer's own check, so on this build it would patch nothing, or patch the wrong places and crash the game.
bool CanSwitchOn() {
    return Menu.HaveTrainer && FitsGame(Menu.Choices[Menu.Choice]);
}

// The trainer runs in the game: switched on, and made for this build (Start Game saves it off otherwise).
bool IsTrainerOn() {
    return Menu.Enabled && CanSwitchOn();
}

// The next (step 1) or previous (-1) of the title's trainers, skipping files that cannot be read; each keeps its switches as set while the menu runs, and a
// trainer shown for the first time starts with its own defaults.
void SwitchTrainer(int step) {
    int count = static_cast<int>(Menu.Choices.size());
    if (!Menu.HaveTrainer || count < 2)
        return;
    CHOICE &shown = Menu.Choices[Menu.Choice];
    shown.Loaded = true;
    shown.Readable = true;
    shown.Trainer = Menu.Trainer;
    shown.On = Menu.On;
    shown.Keys = Menu.Keys;
    int next = Menu.Choice;
    bool found = false;
    for (int tries = 1; tries < count && !found; tries++) {
        next = (next + step + count) % count;
        CHOICE &choice = Menu.Choices[next];
        if (!choice.Loaded) {
            choice.Loaded = true;
            choice.Readable = ReadTrainer(choice.File.c_str(), choice.Trainer);
            choice.On = choice.Trainer.Defaults;
            choice.Keys.resize(choice.Trainer.Cheats.size());
        }
        found = choice.Readable;
    }
    if (!found)
        return;
    Menu.Choice = next;
    Menu.Trainer = Menu.Choices[next].Trainer;
    Menu.On = Menu.Choices[next].On;
    Menu.Keys = Menu.Choices[next].Keys;
    Menu.HaveKeys = HaveAnyKeys(Menu.Keys);
    Menu.Changed = true;
    Menu.CheatList = {};
    Select(std::min(Menu.Selected, static_cast<int>(FIRST_CHEAT)));
}

// A on the trainer's row or a cheat's: its switch flips (not for a trainer made for another build).
void Toggle() {
    if (!CanSwitchOn() || Menu.Selected == START_ITEM)
        return;
    if (Menu.Selected == TRAINER_ITEM)
        Menu.Enabled = !Menu.Enabled;
    else
        Menu.On[Menu.Selected - FIRST_CHEAT] = !Menu.On[Menu.Selected - FIRST_CHEAT];
    Menu.Changed = true;
}

// STOPGAP until XODK has an on/off switch among its controls (it has radio buttons, choices and check boxes): a pill with a knob, in the accent and to
// the right when on, "ON" on it then.
void DrawSwitch(float x, float y, bool on, float dim) {
    const ui::Theme &theme = ui::GetTheme();
    Rect track{x, y, SWITCH_W, SWITCH_H};
    ui::FillRounded(track, SWITCH_H / 2, ui::FadeColour(on ? theme.accentDark : theme.track, dim),
                    ui::FadeColour(on ? theme.accent : ui::MakeColour(0x2C3829), dim));
    ui::StrokeRounded(track, SWITCH_H / 2, 1, ui::FadeColour(on ? theme.accentLight : theme.metal, 0.8f * dim));
    float knobX = x + SWITCH_H / 2 + (on ? SWITCH_W - SWITCH_H : 0);
    if (on)
        ui::FillCircle(knobX, y + SWITCH_H / 2, 12, ui::FadeColour(theme.accent, 0.25f * dim), Blend::ADD);
    ui::FillCircle(knobX, y + SWITCH_H / 2, SWITCH_H / 2 - 2, ui::FadeColour(on ? theme.accentPale : ui::MakeColour(0x9AA894), dim));
    if (on)
        ui::DrawText(x + 6, y + 5, "ON", ui::FadeColour(theme.accentDeep, dim));
}

// The panels: the game card at the left, the list at the right to the screen's other edge.
Rect GetListRect() {
    float x = EDGE + CARD_W + GAP;
    return Rect{x, LIST_Y, ui::GetScreenArea().w - EDGE - x, LIST_H};
}

// The game card: the title image in a turning reticle, the trainer's badge (+N cheats) and its name, author and the title ID. slide: 0 off the screen's
// left, 1 in place.
void DrawCard(float slide) {
    const ui::Theme &theme = ui::GetTheme();
    float t = ui::GetTime();
    Rect card{EDGE - (1 - slide) * 240, CARD_Y, CARD_W, CARD_H};
    ui::DrawPanel(card);
    float cx = card.x + CARD_W / 2, cy = CARD_Y + 18 + IMAGE_SIZE / 2;
    // The reticle: an outer ring in four arcs turning one way, an inner one the other way, tick marks.
    float spin = t * 0.6f;
    for (int i = 0; i < 4; i++) {
        float from = spin + static_cast<float>(i) * PI / 2;
        StrokeArc(cx, cy, 84, 2, from + 0.25f, from + PI / 2 - 0.25f, ui::FadeColour(theme.accent, 0.55f));
    }
    for (int i = 0; i < 3; i++) {
        float from = -spin * 1.6f + static_cast<float>(i) * 2.094f;
        StrokeArc(cx, cy, 78, 1, from, from + 1.2f, ui::FadeColour(theme.accentLight, 0.3f));
    }
    for (int i = 0; i < 4; i++) {
        float a = static_cast<float>(i) * PI / 2;
        canvas::DrawLine(cx + 86 * std::cos(a), cy + 86 * std::sin(a), cx + 92 * std::cos(a), cy + 92 * std::sin(a), ui::FadeColour(theme.accentLight, 0.8f),
                         Blend::ADD);
    }
    // The image, popping in, with a glow and corner brackets.
    float pop = ui::SmoothStep((t - 0.3f) / 0.5f), size = IMAGE_SIZE * (0.6f + 0.4f * pop);
    float ix = cx - size / 2, iy = cy - size / 2;
    ui::DrawGlow(Rect{ix, iy, size, size}, 4, ui::FadeColour(theme.accent, 0.18f * pop * (0.8f + 0.2f * std::sin(t * 3))), 14);
    ui::FillRounded(Rect{ix - 2, iy - 2, size + 4, size + 4}, 4, ui::MakeColour(0x000000, pop), ui::MakeColour(0x000000, pop));
    if (Menu.Image) {
        canvas::DrawTexture(Menu.Image, Rect{ix, iy, size, size}, Colour{1, 1, 1, pop}, Blend::BLEND);
    } else {
        ui::FillDown(Rect{ix, iy, size, size}, ui::MakeColour(0x14301A, pop), ui::MakeColour(0x06100A, pop));
        ui::DrawText(cx - 12, cy - 12, "?", ui::FadeColour(theme.accent, pop), 3);
    }
    float b = 6 + 2 * std::sin(t * 2.5f), arm = 16;
    const float corners[4][4] = {{ix - b, iy - b, 1, 1}, {ix + size + b, iy - b, -1, 1}, {ix - b, iy + size + b, 1, -1},
                                 {ix + size + b, iy + size + b, -1, -1}}; // x, y, and which way the arms go
    std::vector<Rect> arms;
    for (const auto &c : corners) {
        arms.push_back(Rect{std::min(c[0], c[0] + c[2] * arm), c[1] - (c[3] < 0 ? 2 : 0), arm, 2});
        arms.push_back(Rect{c[0] - (c[2] < 0 ? 2 : 0), std::min(c[1], c[1] + c[3] * arm), 2, arm});
    }
    canvas::FillRects(arms.data(), static_cast<int>(arms.size()), ui::FadeColour(theme.accentLight, pop), Blend::BLEND);
    // The badge: a hexagon with +N, the classic name of a trainer with N cheats.
    float by = CARD_Y + IMAGE_SIZE + 52;
    if (Menu.HaveTrainer) {
        char count[8];
        std::snprintf(count, sizeof(count), "+%u", static_cast<unsigned>(Menu.On.size()));
        float w = std::max(64.0f, ui::MeasureText(count, 3) + 30), hx = cx - w / 2;
        bool on = IsTrainerOn();
        ui::FillPolygon({{hx + 12, by}, {hx + w - 12, by}, {hx + w, by + 17}, {hx + w - 12, by + 34}, {hx + 12, by + 34}, {hx, by + 17}},
                        ui::FadeColour(on ? theme.accent : theme.metal, 0.9f), ui::FadeColour(on ? theme.accentDark : ui::MakeColour(0x2A3326), 0.9f));
        if (on)
            ui::DrawGlow(Rect{hx + 6, by + 2, w - 12, 30}, 8, ui::FadeColour(theme.accent, 0.12f), 10);
        ui::DrawShadowedText(cx - ui::MeasureText(count, 3) / 2, by + 6, count, on ? theme.accentPale : ui::MakeColour(0xC9D3C2), 3);
        ui::DrawCentredText(cx, by + 40, "CHEATS", theme.dimText);
        float ty = by + 58;
        for (const std::string &line : ui::WrapText(Menu.Trainer.Name, 21)) {
            if (ty > CARD_Y + CARD_H - 40)
                break;
            ui::DrawCentredText(cx, ty, line, theme.text);
            ty += 11;
        }
        ty += 2;
        for (const std::string &line : ui::WrapText(Menu.Trainer.Author, 21)) {
            if (ty > CARD_Y + CARD_H - 30)
                break;
            ui::DrawCentredText(cx, ty, line, theme.dimText);
            ty += 11;
        }
    }
    if (Menu.Game.TitleId) {
        char id[24];
        std::snprintf(id, sizeof(id), "TITLE ID %08lX", Menu.Game.TitleId);
        ui::DrawCentredText(cx, CARD_Y + CARD_H - 16, id, ui::FadeColour(theme.accent, 0.7f));
    }
}

// One cheat's row: its number, its name (scrolling when the selected one is too long), a KEY badge for an in-game-key cheat, its switch at switchX.
void DrawCheat(int cheat, const Rect &row, float switchX, float dim) {
    const ui::Theme &theme = ui::GetTheme();
    std::string name = Menu.Trainer.Cheats[cheat];
    bool key = !Menu.Keys[cheat].empty();
    std::size_t tag = name.find("(IGKey)");
    if (tag != std::string::npos) {
        name.erase(tag, 7);
        key = true;
    }
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    bool selected = Menu.Selected == FIRST_CHEAT + cheat;
    float x = row.x + 12, y = row.y;
    char number[4];
    std::snprintf(number, sizeof(number), "%02d", cheat + 1);
    ui::DrawText(x, y + 9, number, ui::FadeColour(selected ? theme.accentLight : theme.metal, dim));
    float badgeX = switchX - 4 - ui::MeasureBadge("KEY"), nameX = x + 22, nameW = badgeX - 8 - nameX;
    std::size_t characters = std::max<std::size_t>(16, static_cast<std::size_t>(nameW / 16));
    if (name.size() > characters && selected) {
        // Too long for its room: it scrolls.
        float offset = ui::FindMarqueeOffset(ui::MeasureText(name, 2) - nameW, ui::GetTime() - Menu.CheatList.selectedSince);
        ui::ClipScope clip(Rect{nameX, y, nameW, ROW_H});
        ui::DrawShadowedText(nameX - offset, y + 5, name, ui::FadeColour(theme.text, dim), 2);
    } else {
        ui::DrawShadowedText(nameX, y + 5, ui::ShortenText(name, characters), ui::FadeColour(selected ? theme.accentPale : theme.text, dim), 2);
    }
    if (key)
        ui::DrawBadge(badgeX, y + 6, "KEY", ui::FadeColour(theme.warning, 0.85f * dim));
    DrawSwitch(switchX, y + 4, Menu.On[cheat], dim);
}

// The keys strip under the cheats, its top at y: the selected cheat's in-game keys as button caps ("RIGHT STICK + D-PAD DOWN", combinations side by side,
// scrolling when they do not fit), or what the KEY badge means.
void DrawKeys(float x, float w, float y) {
    const ui::Theme &theme = ui::GetTheme();
    ui::FillAcross(Rect{x, y - 3, w / 2, 1}, ui::FadeColour(theme.warning, 0), ui::FadeColour(theme.warning, 0.45f));
    ui::FillAcross(Rect{x + w / 2, y - 3, w / 2, 1}, ui::FadeColour(theme.warning, 0.45f), ui::FadeColour(theme.warning, 0));
    int cheat = Menu.Selected - FIRST_CHEAT;
    if (cheat < 0 || Menu.Keys[cheat].empty()) {
        ui::DrawCentredText(x + w / 2, y + 7, "KEY: SWITCHED IN THE GAME WITH BUTTONS", ui::FadeColour(theme.warning, 0.55f));
        return;
    }
    ui::DrawText(x + 4, y + 7, "IN GAME", theme.warning);
    float left = x + 68, room = x + w - left;
    // The width of the buttons, to scroll them when they do not fit.
    const std::vector<std::vector<std::string>> &combinations = Menu.Keys[cheat];
    float width = 0;
    for (std::size_t c = 0; c < combinations.size(); c++) {
        width += c ? ui::MeasureText(" OR ") : 0;
        for (std::size_t b = 0; b < combinations[c].size(); b++)
            width += (b ? 16 : 0) + ui::MeasureBadge(combinations[c][b]);
    }
    float offset = width > room ? ui::FindMarqueeOffset(width - room, ui::GetTime() - Menu.CheatList.selectedSince) : 0;
    ui::ClipScope clip(Rect{left, y, room, 20});
    float at = left - offset;
    for (std::size_t c = 0; c < combinations.size(); c++) {
        if (c) {
            ui::DrawText(at, y + 7, " OR ", theme.dimText);
            at += ui::MeasureText(" OR ");
        }
        for (std::size_t b = 0; b < combinations[c].size(); b++) {
            if (b) {
                ui::DrawText(at + 4, y + 7, "+", theme.warning);
                at += 16;
            }
            at += ui::DrawBadge(at, y + 2, combinations[c][b], ui::FadeColour(theme.warning, 0.9f));
        }
    }
}

// The trainer is made for another build of the game: a red band across the cheats' area, rising to the right, "[ VERSION NOT COMPATIBLE ]" along it in
// white (each letter upright, stepped along the band).
void DrawIncompatible(const Rect &area) {
    constexpr char TEXT_ACROSS[] = "[ VERSION NOT COMPATIBLE ]";
    constexpr float SCALE = 1.5f, RISE = 60, HALF = 15;
    float x = area.x, w = area.w, middle = area.y + area.h / 2;
    auto bandY = [&](float at) {
        return middle + RISE / 2 - RISE * (at - x) / w;
    };
    ui::FillPolygon({{x, bandY(x) - HALF + 3}, {x + w, bandY(x + w) - HALF + 3}, {x + w, bandY(x + w) + HALF + 3}, {x, bandY(x) + HALF + 3}},
                    ui::MakeColour(0x000000, 0.45f), ui::MakeColour(0x000000, 0.45f));
    ui::FillPolygon({{x, bandY(x) - HALF}, {x + w, bandY(x + w) - HALF}, {x + w, bandY(x + w) + HALF}, {x, bandY(x) + HALF}}, ui::MakeColour(0xE0342A, 0.92f),
                    ui::MakeColour(0x9A1410, 0.92f));
    float step = 8 * SCALE, start = x + (w - ui::MeasureText(TEXT_ACROSS, SCALE)) / 2;
    for (std::size_t i = 0; TEXT_ACROSS[i]; i++) {
        float at = start + static_cast<float>(i) * step;
        ui::DrawShadowedText(at, bandY(at + step / 2) - 4 * SCALE, std::string(1, TEXT_ACROSS[i]), ui::MakeColour(0xFFFFFF), SCALE);
    }
}

// The list: Start Game, the trainer's switch, the cheats' heading and the cheats with their switches, the keys strip. slide: 0 off the screen's right, 1 in
// place.
void DrawList(float slide) {
    const ui::Theme &theme = ui::GetTheme();
    Rect panel = GetListRect();
    panel.x += (1 - slide) * 440;
    ui::DrawPanel(panel);
    float inner = panel.x + 12, innerW = panel.w - 24, switchX = inner + innerW - SWITCH_FROM_END;
    if (!Menu.HaveTrainer && Menu.Problem)
        ui::DrawText(inner + 8, TRAINER_Y + 20, Menu.Problem, theme.warning);
    ui::BoxButtonOptions start;
    start.textScale = 3;
    start.shine = true;
    ui::DrawBoxButton(Rect{inner, START_Y, innerW, START_H}, Menu.HaveGame ? "START GAME" : "DASHBOARD", Menu.Selected == START_ITEM, start);
    if (!Menu.HaveTrainer)
        return;
    // The trainer's switch, then the cheats under a heading.
    bool trainerSelected = Menu.Selected == TRAINER_ITEM, trainerOn = IsTrainerOn();
    if (trainerSelected)
        ui::DrawSelectionBar(Rect{inner, TRAINER_Y, innerW, ROW_H});
    ui::DrawShadowedText(inner + 12, TRAINER_Y + 5, "TRAINER", trainerSelected ? theme.accentPale : theme.text, 2);
    ui::DrawText(inner + 140, TRAINER_Y + 9, trainerOn ? "ON IN THE GAME" : "OFF", trainerOn ? theme.accent : theme.dimText);
    DrawSwitch(switchX, TRAINER_Y + 4, trainerOn, CanSwitchOn() ? 1.0f : 0.45f);
    unsigned on = static_cast<unsigned>(std::count(Menu.On.begin(), Menu.On.end(), true));
    char heading[40];
    std::snprintf(heading, sizeof(heading), "CHEATS  %u OF %u ON", on, static_cast<unsigned>(Menu.On.size()));
    ui::DrawHeading(inner, TRAINER_Y + ROW_H + 10 - ui::HEADING_HEIGHT / 2, innerW, heading);
    Rect area{inner, CHEATS_Y, innerW, static_cast<float>(CountVisibleCheats()) * ROW_H};
    bool fits = CanSwitchOn();
    float dim = !fits ? 0.25f : Menu.Enabled ? 1.0f : 0.45f;
    int selected = Menu.Selected >= FIRST_CHEAT ? Menu.Selected - FIRST_CHEAT : -1;
    ui::ListView list = ui::BeginList(area, static_cast<int>(Menu.On.size()), ROW_H, selected, Menu.CheatList);
    for (int i = 0; i < static_cast<int>(Menu.On.size()); i++) {
        if (ui::IsRowVisible(list, i))
            DrawCheat(i, ui::ListRow(list, i), switchX, dim);
    }
    if (!fits)
        DrawIncompatible(area);
    ui::EndList(list);
    if (Menu.HaveKeys)
        DrawKeys(inner, innerW, area.y + area.h + 6);
}

// The buttons' hints at the bottom, side by side: A (what it does on the selected row; nothing on the rows of a trainer made for another build), START
// (Start Game, while a row other than Start Game is selected: there A does it), LEFT and RIGHT (the trainer, when the title has several), BACK (to the
// dashboard, without the game and without saving); SAVED AT START at the right while something changed.
void DrawHints() {
    const ui::Theme &theme = ui::GetTheme();
    bool onRow = Menu.Selected != START_ITEM && Menu.HaveTrainer;
    const char *start = Menu.HaveGame ? "START GAME" : "DASHBOARD";
    std::vector<ui::Hint> hints;
    if (!onRow || CanSwitchOn())
        hints.push_back({ui::GamepadGlyph(gamepad::Button::A), onRow ? "ON/OFF" : start});
    if (onRow)
        hints.push_back({ui::GamepadGlyph(gamepad::Button::START), start});
    float x = ui::DrawHints(30, HINTS_Y, hints);
    if (Menu.HaveTrainer && Menu.Choices.size() > 1) {
        // STOPGAP until XODK's glyphs have the D-pad's directions: the arrows drawn here.
        DrawArrow(x + 2, HINTS_Y + 4, -1, theme.accentLight);
        DrawArrow(x + 21, HINTS_Y + 4, 1, theme.accentLight);
        ui::DrawText(x + 28, HINTS_Y + 5, "TRAINER", theme.text);
        x += 28 + ui::MeasureText("TRAINER") + 22;
    }
    if (Menu.HaveGame)
        ui::DrawHint(x, HINTS_Y, {ui::GamepadGlyph(gamepad::Button::BACK), "EXIT"});
    if (Menu.Changed) {
        float textX = ui::GetScreenArea().w - 30 - ui::MeasureText("SAVED AT START");
        ui::DrawLamp(textX - 10, HINTS_Y + 9, ui::Lamp::WAITING);
        ui::DrawText(textX, HINTS_Y + 5, "SAVED AT START", theme.warning);
    }
}

// The game's name under the logo; for a title with several trainers, "2 OF 8" beside it between arrows (LEFT and RIGHT switch), green when the trainer is
// made for this build of the game, amber when it is made for another (DrawIncompatible crosses its cheats out).
void DrawGameName() {
    const ui::Theme &theme = ui::GetTheme();
    float t = ui::GetTime(), appear = ui::SmoothStep((t - 0.2f) / 0.5f), y = LOGO_HEIGHT + 4, width = ui::GetScreenArea().w;
    bool choosing = Menu.HaveTrainer && Menu.Choices.size() > 1, fits = true;
    std::string tag;
    if (choosing) {
        fits = FitsGame(Menu.Choices[Menu.Choice]);
        char text[48];
        std::snprintf(text, sizeof(text), "%d OF %d", Menu.Choice + 1, static_cast<int>(Menu.Choices.size()));
        tag = text;
    }
    float tagW = choosing ? ui::MeasureBadge(tag) + 2 * 16 : 0; // the tag and an arrow on each side
    std::size_t characters = static_cast<std::size_t>((width - 40 - tagW - 12) / 16);
    std::string name = ui::ShortenText(Menu.Game.Name, std::min<std::size_t>(36, characters));
    float w = ui::MeasureText(name, 2), x = (width - w - (choosing ? 12 + tagW : 0)) / 2;
    ui::DrawGlowingText(x, y, name, ui::FadeColour(theme.accentPale, appear), ui::FadeColour(theme.accent, 0.12f * appear), 2);
    if (!choosing)
        return;
    // STOPGAP until XODK has a selector (a value between left and right arrows): the arrows drawn here, the value as a badge.
    float left = x + w + 12, bob = 1.5f * std::sin(t * 5);
    Colour colour = fits ? theme.accent : theme.warning;
    DrawArrow(left + 8 - bob, y + 3, -1, ui::FadeColour(colour, appear));
    float badge = ui::DrawBadge(left + 16, y, tag, ui::FadeColour(fits ? theme.accentLight : theme.warning, appear));
    DrawArrow(left + 16 + badge + 8 + bob, y + 3, 1, ui::FadeColour(colour, appear));
}

// The whole menu, as a frame shows it and as it stands behind the launch animation.
void DrawMenu() {
    DrawLogo();
    if (!Menu.Game.Name.empty())
        DrawGameName();
    float slide = ui::SmoothStep((ui::GetTime() - 0.15f) / 0.45f);
    DrawCard(slide);
    DrawList(slide);
    DrawHints();
}

// The refresh screen, while many new trainers are read (more than NEW_TRAINERS_SHOWN): the logo, and a box for work under way that says how far it is;
// drawn about ten times a second (and at the end), so drawing costs the scan little.
void ShowRefresh(std::size_t done, std::size_t total) {
    using Clock = std::chrono::steady_clock;
    static Clock::time_point shown; // when it was drawn last
    Clock::time_point now = Clock::now();
    if (shown != Clock::time_point{} && now - shown < std::chrono::milliseconds(100) && done < total)
        return;
    shown = now;
    for (gamepad::ButtonEvent event; gamepad::NextButtonEvent(&event);) {
        // Presses while the scan runs do nothing.
    }
    char line[48];
    std::snprintf(line, sizeof(line), "NEW TRAINERS: %u OF %u", static_cast<unsigned>(done), static_cast<unsigned>(total));
    ui::Dialog box;
    box.kind = ui::DialogKind::WAIT;
    box.title = "TRAINER REFRESH IN PROGRESS";
    box.detail = std::string(line) + "\nONCE: THE NEXT START IS QUICK";
    box.progress = total ? static_cast<float>(done) / static_cast<float>(total) : 0;
    ui::BeginFrame();
    DrawLogo();
    ui::DrawDialog(ui::GetScreenArea(), box);
    ui::EndFrame();
}

// The menu started on its own (from a dashboard), with no game: what the scan did, until A or START (this is how an empty ini is built from the trainers
// folder, spec/oxos_internal/37 §7.3); then the dashboard.
[[noreturn]] void ShowRefreshDone() {
    ui::Dialog box;
    box.kind = ui::DialogKind::NOTICE;
    box.title = ScanResult.Added || ScanResult.Unusable || ScanResult.Deleted ? "TRAINER REFRESH COMPLETE" : "TRAINERS UP TO DATE";
    char line[64];
    if (ScanResult.Added) {
        std::snprintf(line, sizeof(line), "%u NEW TRAINERS ADDED\n", static_cast<unsigned>(ScanResult.Added));
        box.detail += line;
    }
    if (ScanResult.Unusable) {
        std::snprintf(line, sizeof(line), "%u FILES ARE NOT USABLE TRAINERS\n", static_cast<unsigned>(ScanResult.Unusable));
        box.detail += line;
    }
    if (ScanResult.Deleted) {
        std::snprintf(line, sizeof(line), "%u DELETED TRAINERS REMOVED\n", static_cast<unsigned>(ScanResult.Deleted));
        box.detail += line;
    }
    std::snprintf(line, sizeof(line), "%u TRAINERS IN C:\\OXOS\\TRAINERS", static_cast<unsigned>(ScanResult.Files));
    box.detail += line;
    if (!ScanResult.Written)
        box.alert = "THE SETTINGS COULD NOT BE SAVED";
    box.ok = "EXIT";
    box.closeWithB = false;
    // STOPGAP until ui::Notify takes more buttons that close a notice: START closes this one too, as it starts the game on the menu, so the loop is the
    // menu's own, and with it the legend (A EXIT at the bottom, which only Ask, Notify and Wait draw).
    for (bool closed = false; !closed;) {
        for (gamepad::ButtonEvent event; !closed && gamepad::NextButtonEvent(&event);)
            closed = event.pressed && (event.button == gamepad::Button::START || ui::PressDialog(box, event.button) != ui::DialogAnswer::NONE);
        ui::BeginFrame();
        DrawLogo();
        ui::DrawDialog(ui::GetScreenArea(), box);
        ui::DrawHints(30, HINTS_Y, {{ui::GamepadGlyph(gamepad::Button::A), box.ok}});
        ui::EndFrame();
    }
    ui::PlayLaunch("", DrawLogo, 0.75f);
    StartGame(false);
}

// Start Game chosen (A on it, or START): the changed switches saved, the launch animation saying how the trainer runs, the game. leaving (BACK): nothing
// saved, the dashboard.
[[noreturn]] void Leave(bool leaving) {
    std::string text = "DASHBOARD";
    if (!leaving && Menu.HaveTrainer) {
        bool on = IsTrainerOn(), changed = Menu.Changed || on != Menu.Enabled;
        if (changed && Menu.Choice != Menu.SavedChoice)
            Menu.Saved = WriteOtherTrainer(on, Menu.Choices[Menu.Choice], Menu.On, Menu.Keys);
        else if (changed)
            Menu.Saved = WriteSection(on, Menu.On, Menu.Trainer);
        Menu.Enabled = on;
        unsigned count = static_cast<unsigned>(std::count(Menu.On.begin(), Menu.On.end(), true));
        char line[48];
        if (Menu.Enabled)
            std::snprintf(line, sizeof(line), "TRAINER ON: %u CHEAT%s", count, count == 1 ? "" : "S");
        else
            std::snprintf(line, sizeof(line), "TRAINER OFF");
        text = line;
    } else if (!leaving) {
        text.clear();
    }
    ui::PlayLaunch(text, [] {
        DrawMenu();
        // STOPGAP until the launch animation takes a second line: the warning stands behind it, and fades with the screen.
        if (!Menu.Saved)
            ui::DrawCentredText(ui::GetScreenArea().w / 2, HEIGHT / 2 + 20, "THE SETTINGS COULD NOT BE SAVED", ui::GetTheme().warning);
    }, 0.75f);
    StartGame(Menu.HaveGame && !leaving);
}

} // namespace

int main() {
    // The names come from the game's XBE and the trainer files and are shown as written; the menu's own labels are written in capitals.
    ui::Theme theme = oxos_theme::Make();
    theme.capitals = false;
    // The screen first, for the refresh screen; then the scan for new trainers, before the game's section is read (spec/oxos_internal/37 §7.3).
    bool screen = ui::Open(theme);
    if (screen)
        MakeLogo();
    ScanTrainers(screen ? ShowRefresh : nullptr);
    LoadMenu();
    if (!screen || (Menu.HaveGame && !Menu.HaveSection))
        StartGame(Menu.HaveGame); // no screen, or no trainers left for the game: the game as it was asked for
    if (!Menu.HaveGame)
        ShowRefreshDone();
    if (!Menu.Picture.Pixels.empty())
        Menu.Image = canvas::CreateTexture(Menu.Picture.Width, Menu.Picture.Height, Menu.Picture.Pixels.data(), canvas::Filter::LINEAR);
    // A, B, START, BACK; up and down (the D-pad or the left stick, repeating while held) move; left and right switch the trainer.
    for (;;) {
        for (gamepad::ButtonEvent event; gamepad::NextButtonEvent(&event);) {
            if (!event.pressed)
                continue;
            ui::Direction direction = ui::GetDirection(event.button);
            if (direction == ui::Direction::UP || direction == ui::Direction::DOWN)
                Select(Menu.Selected + (direction == ui::Direction::UP ? -1 : 1));
            else if (event.repeat)
                continue;
            else if (direction == ui::Direction::LEFT || direction == ui::Direction::RIGHT)
                SwitchTrainer(direction == ui::Direction::LEFT ? -1 : 1);
            else if (event.button == gamepad::Button::A && Menu.Selected == START_ITEM)
                Leave(false);
            else if (event.button == gamepad::Button::A)
                Toggle();
            else if (event.button == gamepad::Button::B)
                Select(START_ITEM);
            else if (event.button == gamepad::Button::START)
                Leave(false);
            else if (event.button == gamepad::Button::BACK && Menu.HaveGame)
                Leave(true);
        }
        ui::BeginFrame();
        DrawMenu();
        ui::EndFrame();
    }
}
