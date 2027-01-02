// C:\OXOS\oxos_settings.ini, the kernel's own options: the parser (shared/ini_file/settings_ini.h).
#include <ini_file/settings_ini.h>
#include <ini_file/ini_file.h>
#include <c_library.h>

namespace oxos::ini_file {

namespace {

constexpr char DASHBOARD_SECTION[] = "dashboard";
constexpr char DASHBOARD_KEY[] = "dashboard_"; // followed by its number, 1 to INI_MAX_DASHBOARDS

bool IsSection(const INI_LINE &Line, const char *Name) {
    return Line.TextLength == strlen(Name) && strncasecmp(Line.Text, Name, Line.TextLength) == 0;
}

// A value without the quotes around it.
void Unquote(const char *&Value, uint32_t &Length) {
    if (Length >= 2 && Value[0] == '"' && Value[Length - 1] == '"') {
        Value++;
        Length -= 2;
    }
}

} // namespace

bool FindDashboard(const char *Text, uint32_t Length, uint32_t Number, char (&Path)[INI_REDIRECT_MAX_PATH + 1]) {
    const uint32_t prefix = sizeof(DASHBOARD_KEY) - 1;
    if (Number < 1 || Number > INI_MAX_DASHBOARDS)
        return false;
    bool found = false;
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, DASHBOARD_SECTION);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY || line.TextLength != prefix + 1 || strncasecmp(line.Text, DASHBOARD_KEY, prefix) != 0 ||
            line.Text[prefix] != static_cast<char>('0' + Number))
            continue;
        const char *value = line.Value;
        uint32_t valueLength = line.ValueLength;
        Unquote(value, valueLength);
        found = valueLength && RedirectDevicePath(value, valueLength, Path);
    }
    return found;
}

namespace {

constexpr char BOOT_VIDEO_SECTION[] = "boot_video";
constexpr char KEY_ENABLED[] = "boot_video_enabled";
constexpr char KEY_ALWAYS[] = "boot_video_always";
constexpr char KEY_FILE[] = "boot_video_file";
constexpr char YES[] = "yes";

bool IsYes(const INI_LINE &Line) {
    return Line.ValueLength == 3 && strncasecmp(Line.Value, YES, 3) == 0;
}

// boot_video_file: the value without the quotes around it; empty when it is too long.
void CopyFileName(const INI_LINE &Line, char (&File)[BOOT_VIDEO_MAX_FILE + 1]) {
    const char *from = Line.Value;
    uint32_t length = Line.ValueLength;
    Unquote(from, length);
    File[0] = 0;
    // The value lies inside the file's text, which has no terminating 0: strlcpy would measure the source on past the value, to the buffer's end and beyond
    // (a bug check when the buffer ended just before an unmapped page).
    if (length <= BOOT_VIDEO_MAX_FILE) {
        memcpy(File, from, length);
        File[length] = 0;
    }
}

} // namespace

void ReadBootVideoSettings(const char *Text, uint32_t Length, BOOT_VIDEO_SETTINGS *Settings, uint32_t *Errors) {
    memset(Settings, 0, sizeof(*Settings));
    *Errors = 0;
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, BOOT_VIDEO_SECTION);
            if (line.Kind == INI_LINE_KIND::BAD_SECTION)
                (*Errors)++;
            continue;
        }
        if (line.Kind == INI_LINE_KIND::BAD_LINE) {
            (*Errors)++;
            continue;
        }
        if (!inSection)
            continue;
        if (IsKey(line, KEY_ENABLED))
            Settings->Enabled = IsYes(line);
        else if (IsKey(line, KEY_ALWAYS))
            Settings->Always = IsYes(line);
        else if (IsKey(line, KEY_FILE))
            CopyFileName(line, Settings->File);
    }
}

constexpr char TOASTS_SECTION[] = "toasts";
constexpr char KEY_TOASTS_ENABLED[] = "enabled";
constexpr char KEY_SHOW_VIDEO_MODE[] = "show_video_mode";

// A yes / no switch: Key in Section, Default unless the file says the other ("yes" or "no", any case; anything else keeps Default; a key given twice, the
// last one counts).
static bool ReadSwitch(const char *Text, uint32_t Length, const char *Section, const char *Key, bool Default) {
    bool value = Default, inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, Section);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY || !IsKey(line, Key))
            continue;
        if (IsYes(line))
            value = true;
        else if (line.ValueLength == 2 && (line.Value[0] | 0x20) == 'n' && (line.Value[1] | 0x20) == 'o')
            value = false;
        else
            value = Default;
    }
    return value;
}

bool ReadToastsEnabled(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, TOASTS_SECTION, KEY_TOASTS_ENABLED, true);
}

bool ReadShowVideoMode(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, TOASTS_SECTION, KEY_SHOW_VIDEO_MODE, true);
}

constexpr char KEY_TOAST_LOCATION[] = "toast_location";
constexpr char KEY_TEXT_COLOR[] = "text_color";
constexpr char KEY_BACKGROUND_COLOR[] = "bg_color";
constexpr char KEY_BORDER_COLOR[] = "border_color";

// toast_location's names and their places.
struct TOAST_LOCATION_NAME {
    const char *Name;
    uint32_t Place;
};
constexpr TOAST_LOCATION_NAME TOAST_LOCATIONS[] = {{"TopLeft", 0},    {"TopCenter", 1},    {"TopRight", 2},
                                                   {"BottomLeft", 6}, {"BottomCenter", 7}, {"BottomRight", 8}};

static bool IsBlank(char Character) {
    return Character == ' ' || Character == '\t';
}

// Three numbers from 0 to 255 with commas between them (blanks around a number allowed) as 0xRRGGBB in *Color; false, *Color untouched: not that.
static bool ReadColor(const char *Value, uint32_t Length, uint32_t *Color) {
    uint32_t color = 0, at = 0;
    for (uint32_t part = 0; part < 3; part++) {
        while (at < Length && IsBlank(Value[at]))
            at++;
        uint32_t number = 0, digits = 0;
        for (; at < Length && Value[at] >= '0' && Value[at] <= '9' && digits < 4; at++, digits++)
            number = number * 10 + (uint32_t)(Value[at] - '0');
        if (digits == 0 || number > 255)
            return false;
        while (at < Length && IsBlank(Value[at]))
            at++;
        if (part < 2 && (at >= Length || Value[at++] != ','))
            return false;
        color = color << 8 | number;
    }
    if (at != Length)
        return false;
    *Color = color;
    return true;
}

void ReadToastLook(const char *Text, uint32_t Length, TOAST_LOOK_SETTINGS *Look) {
    const TOAST_LOOK_SETTINGS defaults = *Look;
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, TOASTS_SECTION);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY)
            continue;
        const char *value = line.Value;
        uint32_t length = line.ValueLength;
        Unquote(value, length);
        if (IsKey(line, KEY_TOAST_LOCATION)) {
            Look->Place = defaults.Place;
            for (const TOAST_LOCATION_NAME &location : TOAST_LOCATIONS) {
                if (length == strlen(location.Name) && strncasecmp(value, location.Name, length) == 0)
                    Look->Place = location.Place;
            }
        } else if (IsKey(line, KEY_TEXT_COLOR)) {
            Look->TextColor = defaults.TextColor;
            ReadColor(value, length, &Look->TextColor);
        } else if (IsKey(line, KEY_BACKGROUND_COLOR)) {
            Look->BackgroundColor = defaults.BackgroundColor;
            ReadColor(value, length, &Look->BackgroundColor);
        } else if (IsKey(line, KEY_BORDER_COLOR)) {
            Look->BorderColor = defaults.BorderColor;
            ReadColor(value, length, &Look->BorderColor);
        }
    }
}

constexpr char COMPATIBILITY_SECTION[] = "compatibility";
constexpr char KEY_SHOW_EXFAT_AS_FATX[] = "show_exfat_as_fatx";
constexpr char KEY_REPORTED_KERNEL_VERSION[] = "reported_kernel_version";
constexpr char KEY_LAUNCH_DVD_AT_BOOT[] = "launch_dvd_at_boot";
constexpr char KEY_ALLOW_BROKEN_XBE[] = "allow_broken_xbe";
constexpr char KEY_SKIP_DISK_CHECK[] = "skip_disk_check";
constexpr char KEY_FORCE_480P[] = "force_480p";
constexpr char KEY_UPSCALE_480P[] = "upscale_480p_to_720p";

bool ReadLaunchDvdAtBoot(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, COMPATIBILITY_SECTION, KEY_LAUNCH_DVD_AT_BOOT, true);
}

bool ReadAllowBrokenXbe(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, COMPATIBILITY_SECTION, KEY_ALLOW_BROKEN_XBE, false);
}

bool ReadSkipDiskCheck(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, COMPATIBILITY_SECTION, KEY_SKIP_DISK_CHECK, false);
}

bool ReadForce480p(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, COMPATIBILITY_SECTION, KEY_FORCE_480P, true);
}

uint32_t ReadUpscale480p(const char *Text, uint32_t Length) {
    static constexpr const char *VALUES[] = {"normal", "wide-bilinear", "wide-nn", "wide-sharp"};
    uint32_t choice = 0;
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, COMPATIBILITY_SECTION);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY || !IsKey(line, KEY_UPSCALE_480P))
            continue;
        const char *value = line.Value;
        uint32_t length = line.ValueLength;
        Unquote(value, length);
        choice = 0;
        for (uint32_t i = 0; i < 4; i++) {
            if (strlen(VALUES[i]) == length && memcmp(value, VALUES[i], length) == 0)
                choice = i + 1;
        }
    }
    return choice;
}

bool ReadShowExfatAsFatx(const char *Text, uint32_t Length) {
    return ReadSwitch(Text, Length, COMPATIBILITY_SECTION, KEY_SHOW_EXFAT_AS_FATX, false);
}

// "A.B.C.D": four decimal numbers from 0 to 65535 separated by dots, and nothing else.
static bool ParseKernelVersion(const char *Value, uint32_t Length, KERNEL_VERSION_NUMBERS *Version) {
    uint16_t numbers[4];
    uint32_t at = 0;
    for (uint32_t i = 0; i < 4; i++) {
        if (i && (at >= Length || Value[at++] != '.'))
            return false;
        uint32_t number = 0, digits = 0;
        for (; at < Length && Value[at] >= '0' && Value[at] <= '9' && digits <= 5; at++, digits++)
            number = number * 10 + static_cast<uint32_t>(Value[at] - '0');
        if (!digits || number > 0xFFFF)
            return false;
        numbers[i] = static_cast<uint16_t>(number);
    }
    if (at != Length)
        return false;
    *Version = {numbers[0], numbers[1], numbers[2], numbers[3]};
    return true;
}

KERNEL_VERSION_SETTING ReadReportedKernelVersion(const char *Text, uint32_t Length, KERNEL_VERSION_NUMBERS *Version) {
    KERNEL_VERSION_SETTING result = KERNEL_VERSION_SETTING::MISSING;
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, COMPATIBILITY_SECTION);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY || !IsKey(line, KEY_REPORTED_KERNEL_VERSION))
            continue;
        const char *value = line.Value;
        uint32_t valueLength = line.ValueLength;
        Unquote(value, valueLength);
        result = ParseKernelVersion(value, valueLength, Version) ? KERNEL_VERSION_SETTING::READ : KERNEL_VERSION_SETTING::NOT_UNDERSTOOD;
    }
    return result;
}

constexpr char KEY_MASTER_UDMA[] = "master_udma";

UDMA_MODE_SETTING ReadMasterUdma(const char *Text, uint32_t Length, uint32_t *Mode) {
    UDMA_MODE_SETTING result = UDMA_MODE_SETTING::MISSING;
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, COMPATIBILITY_SECTION);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY || !IsKey(line, KEY_MASTER_UDMA))
            continue;
        const char *value = line.Value;
        uint32_t valueLength = line.ValueLength;
        Unquote(value, valueLength);
        bool understood = valueLength == 1 && value[0] >= '2' && value[0] <= '6';
        if (understood)
            *Mode = static_cast<uint32_t>(value[0] - '0');
        result = understood ? UDMA_MODE_SETTING::READ : UDMA_MODE_SETTING::NOT_UNDERSTOOD;
    }
    return result;
}

constexpr char KERNEL_FROM_DISK_SECTION[] = "kernel_from_disk";
constexpr char KEY_KERNEL_FROM_DISK_ENABLED[] = "kernel_from_disk_enabled";
constexpr char KEY_KERNEL_FROM_DISK_FILE[] = "kernel_from_disk_file";

void ReadKernelFromDiskSettings(const char *Text, uint32_t Length, KERNEL_FROM_DISK_SETTINGS *Settings) {
    memset(Settings, 0, sizeof(*Settings));
    Settings->Enabled = ReadSwitch(Text, Length, KERNEL_FROM_DISK_SECTION, KEY_KERNEL_FROM_DISK_ENABLED, false);
    bool inSection = false;
    INI_READER reader = {Text, Text + Length};
    INI_LINE line;
    while (NextLine(&reader, &line)) {
        if (line.Kind == INI_LINE_KIND::SECTION || line.Kind == INI_LINE_KIND::BAD_SECTION) {
            inSection = line.Kind == INI_LINE_KIND::SECTION && IsSection(line, KERNEL_FROM_DISK_SECTION);
            continue;
        }
        if (!inSection || line.Kind != INI_LINE_KIND::KEY || !IsKey(line, KEY_KERNEL_FROM_DISK_FILE))
            continue;
        const char *value = line.Value;
        uint32_t valueLength = line.ValueLength;
        Unquote(value, valueLength);
        Settings->File[0] = Settings->Path[0] = 0;
        // The value lies inside the file's text, which has no terminating 0 (CopyFileName).
        if (!valueLength || valueLength > INI_REDIRECT_MAX_PATH || !RedirectDevicePath(value, valueLength, Settings->Path)) {
            Settings->Path[0] = 0;
            continue;
        }
        memcpy(Settings->File, value, valueLength);
        Settings->File[valueLength] = 0;
    }
}

void ReadBootOnce(const char *Text, uint32_t Length, KERNEL_FROM_DISK_SETTINGS *Settings) {
    const char *end = static_cast<const char *>(memchr(Text, '\n', Length));
    uint32_t length = end ? static_cast<uint32_t>(end - Text) : Length;
    while (length && (Text[length - 1] == '\r' || Text[length - 1] == ' ' || Text[length - 1] == '\t'))
        length--;
    while (length && (*Text == ' ' || *Text == '\t')) {
        Text++;
        length--;
    }
    Unquote(Text, length);
    Settings->BootOnce = true;
    Settings->File[0] = Settings->Path[0] = 0;
    Settings->Enabled = !(length == 5 && strncasecmp(Text, "flash", 5) == 0);
    if (!Settings->Enabled || !length || length > INI_REDIRECT_MAX_PATH || !RedirectDevicePath(Text, length, Settings->Path)) {
        Settings->Path[0] = 0;
        return;
    }
    memcpy(Settings->File, Text, length);
    Settings->File[length] = 0;
}

} // namespace oxos::ini_file
