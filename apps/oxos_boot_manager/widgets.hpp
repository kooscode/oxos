// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors

// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash/screen.cpp, MIT) so OXOS's apps look and work as XODK Dash does: what every
// screen in the dash's look is drawn with (the colours, gradients, rounded shapes, glows, text, button glyphs, the background and the scanlines), and the
// two boxes that stand over a screen: a question or notice, and work under way. The OXOS Boot Manager's screen (screen.cpp) and the disk check app
// (apps/oxos_disk_check) are drawn with them. Everything is drawn with canvas.hpp.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "canvas.hpp"

namespace boot_manager::widgets {

using canvas::Blend;
using Colour = canvas::Colour;
using Rect = canvas::Rect;
using Point = canvas::Point;

// The canvas is 480 high and 640 or 854 wide (Start).
constexpr float CANVAS_HEIGHT = 480;
// Where a screen's legend of button hints stands.
constexpr float HINTS_Y = CANVAS_HEIGHT - 32;

// Takes the canvas's width and spreads the background's sparks over it. Once, after canvas::Open.
void Start(float width);

// --- Colours (the OXOS palette, from its boot splash)

inline Colour MakeColour(uint32_t rgb, float alpha = 1.0f)
{
    return Colour{((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha};
}

inline Colour FadeColour(Colour colour, float alpha)
{
    colour.a *= alpha;
    return colour;
}

inline const Colour GREEN = MakeColour(0x8BE31F);
inline const Colour LIGHT_GREEN = MakeColour(0xC9F58A);
inline const Colour PALE_GREEN = MakeColour(0xF4FFE6);
inline const Colour DARK_GREEN = MakeColour(0x3C7A0C);
inline const Colour DEEP_GREEN = MakeColour(0x0B1F04);
inline const Colour METAL = MakeColour(0x5E6B58);
inline const Colour TEXT = MakeColour(0xE6F2DE);
inline const Colour DIM_TEXT = MakeColour(0x8FA58A);
inline const Colour AMBER = MakeColour(0xFFC23D);
inline const Colour RED = MakeColour(0xFF6A5C);

float SmoothStep(float t);

// --- Shapes

void DrawTriangles(const std::vector<canvas::Vertex> &vertices, const std::vector<int> &indexes, Blend blend);
// A rectangle with a colour at each corner (top left, top right, bottom right, bottom left).
void FillCorners(const Rect &rect, Colour topLeft, Colour topRight, Colour bottomRight, Colour bottomLeft, Blend blend = Blend::BLEND);
void FillDown(const Rect &rect, Colour top, Colour bottom, Blend blend = Blend::BLEND);
void FillAcross(const Rect &rect, Colour left, Colour right, Blend blend = Blend::BLEND);
// The outline of a rectangle with corners of radius, clockwise from the top left.
[[nodiscard]] std::vector<Point> MakeRoundedOutline(const Rect &rect, float radius);
// A convex outline filled, a colour at its top and one at its bottom.
void FillOutline(const std::vector<Point> &points, Colour top, Colour bottom, Blend blend = Blend::BLEND);
// A band between two closed outlines of as many points.
void StrokeOutline(const std::vector<Point> &outer, const std::vector<Point> &inner, Colour colour, Blend blend);
void FillRounded(const Rect &rect, float radius, Colour top, Colour bottom, Blend blend = Blend::BLEND);
void StrokeRounded(const Rect &rect, float radius, float width, Colour colour, Blend blend = Blend::BLEND);
// A soft light around a rounded rectangle: rings fading outwards, added to what is there.
void DrawGlow(const Rect &rect, float radius, Colour colour, float spread);
void FillCircle(float centreX, float centreY, float radius, Colour colour, Blend blend = Blend::BLEND);
// A panel: dark green glass with a green edge.
void DrawPanel(const Rect &rect);

// --- Text in SDL's debug font: 8 x 8 characters, drawn scale times as large

[[nodiscard]] float MeasureText(const std::string &text, float scale);
void DrawText(float x, float y, float scale, Colour colour, const std::string &text);
// Slanted as italics.
void DrawSlantedText(float x, float y, Colour colour, const std::string &text);
// With a dark shadow under it, readable over anything.
void DrawShadowedText(float x, float y, float scale, Colour colour, const std::string &text);
// With a halo around it.
void DrawGlowingText(float x, float y, float scale, Colour colour, Colour halo, const std::string &text);
// At most characters of text; longer text ends in "..".
[[nodiscard]] std::string ShortenText(const std::string &text, size_t characters);
// Text broken into lines of at most characters, at spaces or backslashes where it can be; a '\n' starts a new line.
[[nodiscard]] std::vector<std::string> WrapText(const std::string &text, size_t characters);
[[nodiscard]] std::string UpperCase(std::string text);

// --- Buttons

// A round controller button in its colour, its letter on it.
void DrawButton(float x, float y, const char *label, Colour colour);
// BACK, LT and the like: a small grey pill with the button's name. Returns its width.
float DrawPillButton(float x, float y, const char *label);
// One hint of a legend at x: a button and what it does; returns the x after it.
float DrawHint(float x, const char *button, const std::string &label, float y = HINTS_Y);

// --- The background and the scanlines

// A dark green gradient, a perspective grid sliding towards the viewer, and rising sparks: under everything. t is the time since the screen opened, dt
// the time since the last frame, in seconds.
void DrawBackground(float t, float dt);
// Scanlines over everything, and the sides darker.
void DrawScanlines();

// --- The boxes over a screen

// What a dialog's buttons are.
enum class DialogButtons : uint8_t {
    YES_NO,  // A YES, B NO
    OK,      // A OK: a notice
};

// A question or a notice.
struct Dialog {
    std::string heading;    // one line, large
    std::string detail;     // under it in small text, at most two lines
    std::string warning;    // under that in amber, at most two lines
    DialogButtons buttons;
};

// The dialog over area, which is darkened: a framed amber box top under the area's top, in the middle of its width. The text is drawn in capitals.
void DrawDialog(const Rect &area, float top, const Dialog &dialog, float t);
// Work under way, in a framed green box placed as a dialog is: its title, what it does now, a bar (progress from 0 to 1; sweeping while it is negative:
// not known) and a note in noteColour.
void DrawProgressBox(const Rect &area, float top, const std::string &title, const std::string &step, float progress, const char *note, Colour noteColour,
                     float t);

}  // namespace boot_manager::widgets
