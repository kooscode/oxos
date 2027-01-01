// The toasts' display (spec/oxos_internal/36 §3): each run-loop round, once the title has set its video mode, the next toast is drawn with the OXOS font,
// turned into YUY2 and put on the GPU's video overlay (PVIDEO), which the CRTC blends over the title's own picture; it comes off when its time is up. The
// overlay registers a title uses are put back afterwards, and a title that has the overlay on keeps it (§7).
#include <toasts/toasts.h>
#include <toasts/toast_layout.h>
#include <core/core.h>
#include <diagnostics/diagnostics.h>
#include <graphics/graphics.h>
#include <hardware/video/video.h>
#include <memory/memory.h>
#include <runtime/runtime.h>

namespace xk::toasts {

// --- The overlay registers (spec/oxos_internal/36 §3.1), at 0xFD000000

constexpr ULONG NV2A_BASE = 0xFD000000;
constexpr ULONG PVIDEO_BUFFER = 0x8700, PVIDEO_STOP = 0x8704;
// Each of these is a pair: buffer 0's register, then buffer 1's 4 bytes on.
constexpr ULONG PVIDEO_BASE = 0x8900, PVIDEO_LIMIT = 0x8908, PVIDEO_LUMINANCE = 0x8910, PVIDEO_CHROMINANCE = 0x8918, PVIDEO_OFFSET = 0x8920,
                PVIDEO_SIZE_IN = 0x8928, PVIDEO_POINT_IN = 0x8930, PVIDEO_DS_DX = 0x8938, PVIDEO_DT_DY = 0x8940, PVIDEO_POINT_OUT = 0x8948,
                PVIDEO_SIZE_OUT = 0x8950, PVIDEO_FORMAT = 0x8958;
constexpr ULONG PVIDEO_FORMAT_YUY2 = 1 << 16;           // with the row pitch in bytes in the low bits; bit 20 (colour key) clear
constexpr ULONG PVIDEO_BUFFER_IN_USE = 0x11;            // buffer 0 or 1 shown
constexpr ULONG PVIDEO_SCALE_SHIFT = 20;                // DS_DX / DT_DY: source pixels per screen pixel, 1 << 20 for 1:1
constexpr ULONG PVIDEO_COLOR_NEUTRAL = 0x00001000;      // LUMINANCE / CHROMINANCE: contrast 1.0, brightness 0
constexpr ULONG PVIDEO_LIMIT_ALL = 0x07FFFFFF;          // buffer 0 may be anywhere in the first 128 MB
// The flat-panel timing's vertical and horizontal display end, the mode's active height and width minus one (written at every mode set,
// hardware/video/video.cpp). The height places the overlay; the width only when the CRTC's frame width (hardware::video::ScreenWidth) is not known: a
// 640-pixel frame in a 720-pixel SD line is stretched by the flat panel, and a toast placed by 720 came out right of centre (console, 2026-11-23).
constexpr ULONG DISPLAY_END_HEIGHT = 0x680800, DISPLAY_END_WIDTH = 0x680820;

// The registers a toast writes (both buffers'), in the order they are put back.
constexpr ULONG SAVED_REGISTERS[] = {PVIDEO_BASE,         PVIDEO_BASE + 4,       PVIDEO_LIMIT,        PVIDEO_LIMIT + 4,     PVIDEO_LUMINANCE,
                                     PVIDEO_LUMINANCE + 4, PVIDEO_CHROMINANCE,    PVIDEO_CHROMINANCE + 4, PVIDEO_OFFSET,     PVIDEO_OFFSET + 4,
                                     PVIDEO_SIZE_IN,      PVIDEO_SIZE_IN + 4,    PVIDEO_POINT_IN,     PVIDEO_POINT_IN + 4,  PVIDEO_DS_DX,
                                     PVIDEO_DS_DX + 4,    PVIDEO_DT_DY,          PVIDEO_DT_DY + 4,    PVIDEO_POINT_OUT,     PVIDEO_POINT_OUT + 4,
                                     PVIDEO_SIZE_OUT,     PVIDEO_SIZE_OUT + 4,   PVIDEO_FORMAT,       PVIDEO_FORMAT + 4,    PVIDEO_STOP,
                                     PVIDEO_BUFFER};
constexpr ULONG SAVED_COUNT = sizeof(SAVED_REGISTERS) / sizeof(SAVED_REGISTERS[0]);

static volatile ULONG &Register(ULONG Offset) {
    return *(volatile ULONG *)(NV2A_BASE + Offset);
}

// Writes a buffer register for both buffers: only buffer 0 is flipped in, but a title's GPU set-up resets both (KeepToastScale).
static void SetBuffers(ULONG Offset, ULONG Value) {
    Register(Offset) = Value;
    Register(Offset + 4) = Value;
}

// --- The toast on screen

static QUEUED_TOAST Current;           // the toast taken from the queue: waiting for the overlay, or on screen
static bool Taken;                     // Current holds a toast
static bool Showing;                   // Current is on screen
static ULONG TakenAt, ShownAt;         // KeTickCount when it was taken and shown
static PVOID Picture;                  // its picture (contiguous memory), null when none
static ULONG Saved[SAVED_COUNT];       // the overlay's registers before it showed
static ULONG ShownOffset;              // the picture's physical address, as written to PVIDEO_OFFSET
static ULONG ShownSizeIn, ShownScaleX, ShownScaleY; // the toast's PVIDEO_SIZE_IN, DS_DX and DT_DY, put back by KeepToastScale
static ULONG HeldSizeIn, HeldScaleX, HeldScaleY;    // the same as the registers read them back (the scale's low bits are dropped): what KeepToastScale checks

// The picture is half the box's size each way, and the overlay doubles it: the font is made of 2 x 2 dots anyway, and "Video Mode: 720p 16:9" takes 2 pages
// instead of 7. Its rows are PictureStride pixels apart (TOAST_WIDTH_STEP: the overlay's pitch rule).
constexpr ULONG PICTURE_SHRINK = 2, PICTURE_FRAME = 2, PICTURE_PADDING_TOP = TOAST_PADDING_TOP / PICTURE_SHRINK;
static_assert(TOAST_SCALE == PICTURE_SHRINK);
static ULONG PictureStride(TOAST_BOX Box) {
    return (Box.Width / PICTURE_SHRINK + TOAST_WIDTH_STEP - 1) / TOAST_WIDTH_STEP * TOAST_WIDTH_STEP;
}

// Draws Toast into a new picture: first in X8R8G8B8, in movable system memory, then turned into YUY2 in the picture. Null without memory.
static PVOID DrawToast(const QUEUED_TOAST &Toast, TOAST_BOX Box) {
    ULONG stride = PictureStride(Box), width = Box.Width / PICTURE_SHRINK, height = Box.Height / PICTURE_SHRINK, pixels = stride * height;
    auto canvas = (ULONG *)MmAllocateSystemMemory(pixels * 4, PAGE_READWRITE);
    if (!canvas)
        return nullptr;
    // The picture: contiguous (the overlay reads it by its physical address), below the stock kernel's image end where no title claims memory, and from free
    // pages only, so a running title's pages are never moved (spec/oxos_internal/34 §8.2). Nothing is kept for it between toasts: a
    // reserve taken at each launch cost every title 8 pages (spec/oxos_internal/36 §6).
    auto image = (ULONG *)memory::AllocateKeptMemory(pixels * 2, 0, OXOS_KEPT_MEMORY_HIGHEST, PAGE_READWRITE | PAGE_WRITECOMBINE);
    // A title can have taken all of it (its own allocations get these pages too): then free pages anywhere, while it has enough others left.
    constexpr ULONG PAGES_LEFT = 24;
    if (!image && memory::AvailablePages >= PAGES_LEFT)
        image = (ULONG *)memory::AllocateKeptMemory(pixels * 2, 0, 0x07FFFFFF, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (image) {
        for (ULONG i = 0; i < pixels; i++) {
            ULONG x = i % stride, y = i / stride;
            bool frame = x < PICTURE_FRAME || x >= width - PICTURE_FRAME || y < PICTURE_FRAME || y >= height - PICTURE_FRAME;
            canvas[i] = frame ? ToastLook.FrameColor : ToastLook.BackgroundColor;
        }
        char line[OXOS_TOAST_LINE_MAX + 1];
        ULONG y = PICTURE_PADDING_TOP;
        for (const char *p = Toast.Text; *p; y += TOAST_LINE_HEIGHT / PICTURE_SHRINK) {
            ULONG length = 0;
            while (p[length] && p[length] != '\n')
                length++;
            memcpy(line, p, length);
            line[length] = 0;
            graphics::DrawText(canvas, stride, TOAST_PADDING_X / PICTURE_SHRINK, y, line, TOAST_SCALE / PICTURE_SHRINK, ToastLook.TextColor);
            p += length + (p[length] == '\n');
        }
        for (ULONG i = 0; i < pixels; i += 2)
            image[i / 2] = ConvertToYUY2(canvas[i], canvas[i + 1]);
    }
    MmFreeSystemMemory(canvas, pixels * 4);
    return image;
}

// Puts Current on the overlay. False without memory for its picture.
static bool ShowToast() {
    TOAST_BOX box = MeasureToast(Current.Text);
    Picture = DrawToast(Current, box);
    if (!Picture)
        return false;
    ULONG modeWidth = hardware::video::ScreenWidth, modeHeight = hardware::video::ScreenUpscaled ? 480 : Register(DISPLAY_END_HEIGHT) + 1;
    if (modeWidth < 320 || modeWidth > 1920)
        modeWidth = Register(DISPLAY_END_WIDTH) + 1;
    if (modeWidth < 320 || modeWidth > 1920 || modeHeight < 240 || modeHeight > 1080) { // not set up yet: the boot's 640x480
        modeWidth = 640;
        modeHeight = 480;
    }
    TOAST_PLACEMENT place = PlaceToast(box, ChooseToastPlace(Current.Place, ToastLook.Place), modeWidth, modeHeight);
    if (hardware::video::ScreenInterlaced) { // the overlay's lines are a field's: half the frame's (spec/oxos_internal/36 §3.3)
        place.Y /= 2;
        place.Height /= 2;
    }
    for (ULONG i = 0; i < SAVED_COUNT; i++)
        Saved[i] = Register(SAVED_REGISTERS[i]);
    Register(PVIDEO_STOP) = 1;
    SetBuffers(PVIDEO_BASE, 0);
    SetBuffers(PVIDEO_LIMIT, PVIDEO_LIMIT_ALL);
    SetBuffers(PVIDEO_LUMINANCE, PVIDEO_COLOR_NEUTRAL);
    SetBuffers(PVIDEO_CHROMINANCE, PVIDEO_COLOR_NEUTRAL);
    ShownOffset = MmGetPhysicalAddress(Picture);
    ULONG width = box.Width / PICTURE_SHRINK, height = box.Height / PICTURE_SHRINK;
    ShownSizeIn = height << 16 | width;
    // The first pixel on the first, the last on the last, as titles' own overlays are scaled; at most 320 << 20: fits.
    ShownScaleX = ((width - 1) << PVIDEO_SCALE_SHIFT) / (place.Width - 1);
    ShownScaleY = ((height - 1) << PVIDEO_SCALE_SHIFT) / (place.Height - 1);
    SetBuffers(PVIDEO_OFFSET, ShownOffset);
    SetBuffers(PVIDEO_SIZE_IN, ShownSizeIn);
    SetBuffers(PVIDEO_POINT_IN, 0);
    SetBuffers(PVIDEO_DS_DX, ShownScaleX);
    SetBuffers(PVIDEO_DT_DY, ShownScaleY);
    SetBuffers(PVIDEO_POINT_OUT, place.Y << 16 | place.X);
    SetBuffers(PVIDEO_SIZE_OUT, place.Height << 16 | place.Width);
    SetBuffers(PVIDEO_FORMAT, PictureStride(box) * 2 | PVIDEO_FORMAT_YUY2);
    Register(PVIDEO_STOP) = 0;
    Register(PVIDEO_BUFFER) = 1;
    HeldSizeIn = Register(PVIDEO_SIZE_IN);
    HeldScaleX = Register(PVIDEO_DS_DX);
    HeldScaleY = Register(PVIDEO_DT_DY);
    Showing = true;
    XK_SERIAL_NO_MARK("toasts: %lu shown at %lu,%lu (%lux%lu in %lux%lu): %s\n", Current.ToastId, place.X, place.Y, place.Width, place.Height, modeWidth,
              modeHeight, Current.Text);
    return true;
}

// A title that sets up its GPU after its mode set resets the overlay's input size, input point and scale (nxdk's pb_init writes them for both buffers):
// a toast already on screen kept its place and size, drawn 1:1 from a picture a third narrower, repeated and garbled (720p dashboard, console 2026-11-24).
// While the overlay still shows the toast's picture, those registers are put back; a title that has put its own picture on the overlay is left alone.
static void KeepToastScale() {
    if (Register(PVIDEO_OFFSET) != ShownOffset)
        return;
    if (Register(PVIDEO_SIZE_IN) == HeldSizeIn && Register(PVIDEO_DS_DX) == HeldScaleX && Register(PVIDEO_DT_DY) == HeldScaleY &&
        Register(PVIDEO_POINT_IN) == 0)
        return;
    SetBuffers(PVIDEO_SIZE_IN, ShownSizeIn);
    SetBuffers(PVIDEO_POINT_IN, 0);
    SetBuffers(PVIDEO_DS_DX, ShownScaleX);
    SetBuffers(PVIDEO_DT_DY, ShownScaleY);
    Register(PVIDEO_BUFFER) = 1;
    XK_SERIAL_NO_MARK("toasts: %lu: its scale put back (the title reset the overlay)\n", Current.ToastId);
}

bool ShowNotice(const char *Text) {
    HideToast();
    Current = {};
    Current.Owner = TOAST_NO_OWNER;
    Current.Place = OXOS_TOAST_BOTTOM_CENTRE;
    strlcpy(Current.Text, Text, sizeof(Current.Text));
    return ShowToast();
}

void EndToast() {
    Current.Seconds = 0;
}

void HideToast() {
    if (Showing) {
        Register(PVIDEO_STOP) = 1;
        Register(PVIDEO_BUFFER) = 0;
        for (ULONG i = 0; i < SAVED_COUNT; i++)
            Register(SAVED_REGISTERS[i]) = Saved[i];
        Showing = false;
    }
    Taken = false;
    if (Picture && KeGetCurrentIrql() == PASSIVE_LEVEL) { // at a raised IRQL (a title rebooting) the reboot takes it back
        MmFreeContiguousMemory(Picture);
        Picture = nullptr;
    }
}


static const char *volatile RequestedNotice; // RequestNotice's text for the run loop to show, or null

void RequestNotice(const char *Text) {
    if (!ToastsOff)
        RequestedNotice = Text;
}

void RunToasts() {
    ULONG now = KeTickCount;
    if (const char *text = RequestedNotice) { // before anything queued, and it stays: the console is powering off
        RequestedNotice = nullptr;
        if (ShowNotice(text)) {
            Current.Seconds = TOAST_SECONDS_MAX;
            ShownAt = now;
        }
        return;
    }
    if (TitleSettled())
        QueueVideoModeToast();
    if (Showing) {
        KeepToastScale();
        if (now - ShownAt < Current.Seconds * 1000)
            return;
        XK_SERIAL_NO_MARK("toasts: %lu hidden\n", Current.ToastId);
        HideToast();
        NoteToastEvent(Current, OXOS_TOAST_HIDDEN);
        return;
    }
    if (!Taken) {
        if (!TitleSettled() || !TakeNextToast(Current))
            return;
        Taken = true;
        TakenAt = now;
    }
    // A title that shows video through the overlay keeps it: the toast waits, up to its own time (§7).
    if ((Register(PVIDEO_BUFFER) & PVIDEO_BUFFER_IN_USE) && !(Register(PVIDEO_STOP) & 1)) {
        if (now - TakenAt < Current.Seconds * 1000)
            return;
        Taken = false;
        XK_SERIAL_NO_MARK("toasts: %lu dropped: the title has the overlay\n", Current.ToastId);
        NoteToastEvent(Current, OXOS_TOAST_DROPPED);
        return;
    }
    if (!ShowToast()) {
        Taken = false;
        XK_SERIAL_NO_MARK("toasts: %lu dropped: no memory for its picture\n", Current.ToastId);
#if XK_DEBUG_SERIAL
        memory::LogKeptPages("a toast found no room");
#endif
        NoteToastEvent(Current, OXOS_TOAST_DROPPED);
        return;
    }
    ShownAt = now;
    NoteToastEvent(Current, OXOS_TOAST_SHOWN);
}

} // namespace xk::toasts
