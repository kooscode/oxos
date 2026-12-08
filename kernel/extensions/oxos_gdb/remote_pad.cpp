// Remote pads (remote_pad.h, spec/oxos_internal/52 §4.7): an OXOS-PAD query parsed into an original pad report and handed to oxos_usb, through the function
// it exports (oxos_usb_remote_pad), found in its image's export table through the kernel's extension list.
#include "remote_pad.h"

namespace remote_pad {

namespace {

constexpr char QUERY[] = "OXOS-PAD";
constexpr ULONG QUERY_LENGTH = sizeof(QUERY) - 1;
constexpr ULONG REPORT_BYTES = 20;

using SET_REMOTE_PAD = BOOLEAN (*)(ULONG Player, const UCHAR *Report);

// The names a request may use: digital buttons (bits of the report's byte 2) and analog buttons (bytes 4-11, pressed is 255).
struct BUTTON {
    const char *Name;
    UCHAR Byte; // 2: digital (Bit), else the analog button's byte
    UCHAR Bit;
};
constexpr BUTTON BUTTONS[] = {{"up", 2, 0x01},     {"down", 2, 0x02},  {"left", 2, 0x04}, {"right", 2, 0x08}, {"start", 2, 0x10}, {"back", 2, 0x20},
                              {"ls", 2, 0x40},     {"rs", 2, 0x80},    {"a", 4, 0},       {"b", 5, 0},       {"x", 6, 0},       {"y", 7, 0},
                              {"black", 8, 0},     {"white", 9, 0},    {"lt", 10, 0},     {"rt", 11, 0}};
constexpr const char *STICKS[] = {"lx", "ly", "rx", "ry"}; // bytes 12, 14, 16, 18

// oxos_usb's oxos_usb_remote_pad, from its image's export table, asked of the kernel at every request and never kept: oxos_usb may be unloaded (a title
// ending) while this extension still answers, and its function must not be called then. Null while the kernel's extension list does not have oxos_usb
// loaded. From the network's DPC: the kernel unloads extensions at passive level, so oxos_usb stays mapped from here to the call.
SET_REMOTE_PAD FindOxosUsb() {
    for (ULONG i = 0, extensions = oxos_extension_count(); i < extensions; i++) {
        OXOS_EXTENSION_INFO info = {sizeof(info)};
        if (!oxos_extension_info(i, &info) || strcmp(info.Name, "oxos_usb") != 0 || !(info.State & OXOS_EXTENSION_LOADED) || !info.Base)
            continue;
        // Every offset checked against the image the kernel mapped: nothing outside it is read or called.
        auto base = (const UCHAR *)info.Base;
        ULONG size = info.ImageSize, peAt = *(const ULONG *)(base + 0x3C);
        if (size < 0x40 || peAt > size - 0x80)
            return nullptr;
        ULONG exportsAt = *(const ULONG *)(base + peAt + 0x78);
        if (!exportsAt || exportsAt > size - 0x28)
            return nullptr;
        const UCHAR *exports = base + exportsAt;
        ULONG names = *(const ULONG *)(exports + 0x18), count = *(const ULONG *)(exports + 0x14);
        ULONG functionsAt = *(const ULONG *)(exports + 0x1C), namesAt = *(const ULONG *)(exports + 0x20), ordinalsAt = *(const ULONG *)(exports + 0x24);
        if (names > 64 || count > 64 || functionsAt > size - 4 * count || namesAt > size - 4 * names || ordinalsAt > size - 2 * names)
            return nullptr;
        constexpr char NAME[] = "oxos_usb_remote_pad";
        for (ULONG n = 0; n < names; n++) {
            ULONG nameAt = ((const ULONG *)(base + namesAt))[n];
            if (nameAt > size - sizeof(NAME) || memcmp(base + nameAt, NAME, sizeof(NAME)) != 0)
                continue;
            USHORT ordinal = ((const USHORT *)(base + ordinalsAt))[n];
            ULONG functionAt = ordinal < count ? ((const ULONG *)(base + functionsAt))[ordinal] : 0;
            return functionAt && functionAt < size ? (SET_REMOTE_PAD)(base + functionAt) : nullptr;
        }
        return nullptr;
    }
    return nullptr;
}

// A decimal number, a '-' allowed; false when Text holds anything else.
bool ParseNumber(const char *Text, ULONG Length, LONG &Value) {
    ULONG i = Length && Text[0] == '-' ? 1 : 0;
    if (i == Length)
        return false;
    LONG value = 0;
    for (; i < Length; i++) {
        if (Text[i] < '0' || Text[i] > '9' || value > 100000)
            return false;
        value = value * 10 + (Text[i] - '0');
    }
    Value = Length && Text[0] == '-' ? -value : value;
    return true;
}

// Word (its Length bytes) is Name.
bool IsWord(const char *Word, ULONG Length, const char *Name) {
    return strlen(Name) == Length && !strncasecmp(Word, Name, Length);
}

// "buttons=a+start+...": each name pressed fully into Report; false for a name it does not know.
bool PressButtons(const char *Names, ULONG Length, UCHAR *Report) {
    for (ULONG start = 0; start < Length;) {
        ULONG end = start;
        while (end < Length && Names[end] != '+')
            end++;
        bool known = false;
        for (const BUTTON &b : BUTTONS) {
            if (IsWord(Names + start, end - start, b.Name)) {
                Report[b.Byte] |= b.Byte == 2 ? b.Bit : 0xFF;
                known = true;
            }
        }
        if (!known && end > start)
            return false;
        start = end + 1;
    }
    return true;
}

// One "key=value" or "off" into Report / Port / Off; false for one it does not know or a value out of range.
bool ApplyWord(const char *Word, ULONG Length, UCHAR *Report, LONG &Port, bool &Off) {
    if (IsWord(Word, Length, "off")) {
        Off = true;
        return true;
    }
    ULONG eq = 0;
    while (eq < Length && Word[eq] != '=')
        eq++;
    if (eq == Length)
        return false;
    const char *value = Word + eq + 1;
    ULONG valueLength = Length - eq - 1;
    if (IsWord(Word, eq, "buttons"))
        return PressButtons(value, valueLength, Report);
    LONG number;
    if (!ParseNumber(value, valueLength, number))
        return false;
    if (IsWord(Word, eq, "port")) {
        Port = number;
        return number >= 1 && number <= 4;
    }
    for (const BUTTON &b : BUTTONS) {
        if (b.Byte != 2 && IsWord(Word, eq, b.Name)) {
            Report[b.Byte] = (UCHAR)number;
            return number >= 0 && number <= 255;
        }
    }
    for (ULONG s = 0; s < 4; s++) {
        if (IsWord(Word, eq, STICKS[s])) {
            *(SHORT *)(Report + 12 + 2 * s) = (SHORT)number;
            return number >= -32768 && number <= 32767;
        }
    }
    return false;
}

uint32_t Reply(uint8_t *Out, uint32_t Size, const char *Text, LONG Port) {
    int n = Port ? snprintf((char *)Out, Size, "OXOS-PAD port=%ld %s\n", Port, Text) : snprintf((char *)Out, Size, "OXOS-PAD %s\n", Text);
    return n > 0 && (uint32_t)n < Size ? (uint32_t)n : 0;
}

} // namespace

uint32_t Answer(const uint8_t *Query, uint32_t Length, uint8_t *Out, uint32_t Size) {
    if (Length < QUERY_LENGTH || memcmp(Query, QUERY, QUERY_LENGTH) != 0 || (Length > QUERY_LENGTH && Query[QUERY_LENGTH] != ' '))
        return 0;
    UCHAR report[REPORT_BYTES] = {0x00, REPORT_BYTES};
    LONG port = 0;
    bool off = false;
    auto text = (const char *)Query;
    for (ULONG at = QUERY_LENGTH; at < Length;) {
        while (at < Length && text[at] == ' ')
            at++;
        ULONG end = at;
        while (end < Length && text[end] != ' ')
            end++;
        if (end > at && !ApplyWord(text + at, end - at, report, port, off))
            return Reply(Out, Size, "error bad request", 0);
        at = end;
    }
    if (!port)
        return Reply(Out, Size, "error port=1-4 missing", 0);
    SET_REMOTE_PAD setRemotePad = FindOxosUsb();
    if (!setRemotePad)
        return Reply(Out, Size, "error oxos_usb is not running", port);
    setRemotePad((ULONG)port - 1, off ? nullptr : report);
    return Reply(Out, Size, off ? "off" : "ok", port);
}

} // namespace remote_pad
