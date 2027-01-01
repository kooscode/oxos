// oxos_boot_video.xbe: the boot video (spec/oxos_internal/38), built with XODK. The kernel starts it in place of the first title after a cold boot, and with
// boot_video_always = yes after every quick reboot that would start the dashboard or the disc (kernel/src/titles/title_loader.cpp, StartBootVideo). It plays
// the .mpg that boot_video_file in C:\OXOS\oxos_settings.ini names (XODK's player, xodk/media/video.hpp) until it ends or a button is pressed on any
// controller, then quick-reboots without touching the launch data page: the kernel then starts the title it ran in place of. Started from a dashboard it does
// the same, and the dashboard comes back. A missing or unplayable file is skipped; what happened goes to the debug log (the serial port of a SERIAL=1 kernel).
// From its start the screen shows the boot splash's last picture (kernel/splash/oxos_splash.svg, drawn by the kernel's vector renderer), so the splash
// carries on into the player and stays until the video's first frame (XODK keeps the picture through the mode set and the player's start).
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include <xodk.hpp>

#include <graphics/vector_renderer.h>
#include <ini_file/settings_ini.h>

#include "oxos_splash.h"

namespace {

namespace gamepad = xodk::input::gamepad;

constexpr char SETTINGS_FILE[] = "C:\\OXOS\\oxos_settings.ini";
constexpr char VIDEOS_FOLDER[] = "C:\\OXOS\\boot_videos\\";
constexpr long MAX_SETTINGS_BYTES = 0x10000;
// How long the splash stays before the video starts. The controllers are set up meanwhile: that takes the processor for most of a second, and a video that
// had started would stand still and then skip frames to catch up.
constexpr uint32_t SPLASH_HOLD_MS = 1000;

// The screen's size: the video's middle 640 x 480 is shown (spec/oxos_internal/38 §1: 16:9 video at 848 x 480).
constexpr int SCREEN_WIDTH = 640;
constexpr int SCREEN_HEIGHT = 480;

void Log(const char *Format, const char *Text) {
    char line[400];
    snprintf(line, sizeof(line), Format, Text);
    xodk::debug::output::Print("boot video: %s\n", line);
}

// Shows the boot splash's last picture, as the kernel's splash ends (without its File Manager line), in the 640 x 480 mode the player plays in. Nothing when
// the scene does not check or the mode cannot be set.
void ShowSplash() {
    namespace vr = oxos::graphics::vector_renderer;
    namespace video = xodk::graphics::video;
    static_assert(vr::W == SCREEN_WIDTH && vr::H == SCREEN_HEIGHT);
    unsigned scratchBytes = 0;
    if (vr::Check(OXOS_SPLASH_SCENE, sizeof(OXOS_SPLASH_SCENE), &scratchBytes)) {
        return;
    }
    std::vector<unsigned> scratch(scratchBytes / 4 + 1);
    std::vector<uint32_t> picture(vr::W * vr::H);
    vr::Render(OXOS_SPLASH_SCENE, sizeof(OXOS_SPLASH_SCENE), vr::END, picture.data(), scratch.data());
    // The kernel's splash stays on screen through the mode set: the same mode only switches the frame buffer, which starts as a copy of it.
    if (!video::SetMode(SCREEN_WIDTH, SCREEN_HEIGHT, 32, video::DEFAULT_REFRESH_HZ, video::StartPicture::KEEP)) {
        return;
    }
    uint8_t *framebuffer = video::GetFramebuffer();
    if (!framebuffer) {
        return;
    }
    memcpy(framebuffer, picture.data(), picture.size() * sizeof(uint32_t));
    video::FlushFramebuffer();
}

// The video file oxos_settings.ini names, as a path to open: a name in C:\OXOS\boot_videos\, or a full path with a drive letter; '/' becomes '\'. Empty when
// the file or the key is missing.
std::string FindVideoFile() {
    FILE *file = fopen(SETTINGS_FILE, "rb");
    if (!file) {
        return "";
    }
    static char text[MAX_SETTINGS_BYTES];
    size_t got = fread(text, 1, sizeof(text), file);
    fclose(file);
    BOOT_VIDEO_SETTINGS settings;
    uint32_t errors;
    oxos::ini_file::ReadBootVideoSettings(text, static_cast<uint32_t>(got), &settings, &errors);
    std::string path = settings.File;
    for (char &c : path) {
        if (c == '/') {
            c = '\\';
        }
    }
    if (path.empty() || (path.size() >= 2 && path[1] == ':')) {
        return path;
    }
    return VIDEOS_FOLDER + path;
}

// What happened, in the words of the debug log line spec/oxos_internal/38 names (`boot video: PATH: played to its end`).
const char *DescribeOpen(xodk::media::video::OpenResult Result) {
    using xodk::media::video::OpenResult;
    switch (Result) {
    case OpenResult::CANNOT_OPEN:
        return "missing, empty, too large or unreadable";
    case OpenResult::NOT_A_PROGRAM_STREAM:
    case OpenResult::NO_VIDEO:
    case OpenResult::MPEG2_NOT_SUPPORTED:
        return "no MPEG-1 or MPEG-2 video in it";
    case OpenResult::OUT_OF_MEMORY:
        return "out of memory";
    case OpenResult::SUCCESS:
        break;
    }
    return "?";
}

const char *DescribePlay(xodk::media::video::PlayResult Result) {
    using xodk::media::video::PlayResult;
    switch (Result) {
    case PlayResult::ENDED:
        return "played to its end";
    case PlayResult::STOPPED:
        return "stopped";
    case PlayResult::NO_DISPLAY:
        return "no display";
    case PlayResult::OUT_OF_MEMORY:
        return "out of memory";
    }
    return "?";
}

// The player's stop check: true when a button went down on any controller since the last check (XODK's gamepad events, which take controllers as they
// connect). A trigger pulled or a stick pushed is no button: a stick that rests off its middle must not skip the video.
bool IsButtonPressed(void *) {
    bool pressed = false;
    for (gamepad::ButtonEvent event; gamepad::NextButtonEvent(&event);)
        pressed |= event.pressed && gamepad::GetButtonKind(event.button) == gamepad::ButtonKind::BUTTON;
    return pressed;
}

// Quick-reboots; the launch data page is left as it is. XODK stops what it started first (the gamepad events' USB host).
[[noreturn]] void StartNextTitle() {
    xodk::title::QuickReboot();
}

} // namespace

int main() {
    namespace media = xodk::media::video;
    ShowSplash();
    (void)xodk::console::storage::MountHardDiskDrives();
    std::string path = FindVideoFile();
    if (path.empty()) {
        Log("%s names no boot_video_file", SETTINGS_FILE);
        StartNextTitle();
    }
    media::Video *clip = nullptr;
    media::OpenResult opened = media::Open(path.c_str(), &clip);
    if (opened != media::OpenResult::SUCCESS) {
        char line[400];
        snprintf(line, sizeof(line), "%s: %s", path.c_str(), DescribeOpen(opened));
        Log("%s", line);
        StartNextTitle();
    }
    gamepad::Start(false); // the pads arrive as they are found: the video does not wait for them
    media::PlayOptions options;
    options.fit = media::Fit::CROP;
    options.keepPicture = true; // the splash stays on screen until the video's first frame
    options.leadInMilliseconds = SPLASH_HOLD_MS;
    options.shouldStop = IsButtonPressed;
    media::PlayResult played = media::Play(*clip, options);
    media::Close(clip);
    char line[400];
    snprintf(line, sizeof(line), "%s: %s", path.c_str(), DescribePlay(played));
    Log("%s", line);
    StartNextTitle();
}
