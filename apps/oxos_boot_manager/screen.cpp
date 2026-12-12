// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors

// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash/screen.cpp, MIT) so the OXOS Boot Manager looks and works as XODK Dash does: its
// drawing helpers (gradients, rounded panels, glows, lamps, button glyphs, the grid and sparks, scanlines, the console card's services, the selection bar,
// radio buttons, box buttons, the question and delete boxes, the tabs and the legend) as they are, with the Boot Manager's tabs. The logo is
// assets/oxos_boot_manager_logo.svg, drawn into PNG files at both screen sizes (Makefile: make logo). Everything is drawn with canvas.hpp.

#include "screen.hpp"
#include "boot_manager_version.h"

#include <xodk/console/storage.hpp>

#include <SDL3/SDL_time.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <array>
#include <optional>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <random>
#include <xodk.hpp>
#include "canvas.hpp"

namespace boot_manager::screen {

namespace {

// The logo drawn at 480p's and 720p's sizes (assets/oxos_boot_manager_logo.svg, make logo), built into the XBE.
constexpr unsigned char LOGO_480[] = {
#embed "assets/oxos_boot_manager_logo_480.png"
};
constexpr unsigned char LOGO_720[] = {
#embed "assets/oxos_boot_manager_logo_720.png"
};

using canvas::Blend;
using Colour = canvas::Colour;
using Rect = canvas::Rect;
using Point = canvas::Point;
using Clock = std::chrono::steady_clock;

// --- The canvas

constexpr float HEIGHT = 480;
constexpr float LOGO_WIDTH = 640;
constexpr float LOGO_HEIGHT = 104;
// The rules beside the banner, in the logo's units: from the logo's edge to just before each diamond.
constexpr float RULE_Y = 82.2f;
constexpr float RULE_OUTER = 25.45f;
constexpr float RULE_LEFT_END = 172.03f;
constexpr float RULE_RIGHT_START = 467.98f;
constexpr float CARD_X = 20;
// The tabs right under the logo (XODK Dash has two lines of addresses between them: the Boot Manager's card says it all).
constexpr float TABS_Y = 112;
constexpr float TABS_H = 20;
constexpr float PANEL_Y = TABS_Y + TABS_H + 8;
constexpr float PANEL_H = 440 - PANEL_Y;
// The console card stands beside the tabs and the box under them, from the tabs' top to the box's foot.
constexpr float CARD_Y = TABS_Y;
constexpr float CARD_H = PANEL_Y + PANEL_H - TABS_Y;
constexpr float HINTS_Y = HEIGHT - 32;
constexpr float ROW_H = 24;
constexpr float HEADING_H = 22;

struct State {
    bool open = false;
    canvas::Texture *logo = nullptr;
    float width = 640;          // the canvas: 640 or 854
    Clock::time_point start;    // when the screen opened
    float lastTime = 0;         // the last frame's time, seconds since the start
    Tab lastTab = Tab::BOOT;
    float tabSince = 0;         // when the tab shown last changed
    float tabX = -1;            // the selected tab's plate, sliding to the selected tab: its x
    float tabWidth = -1;        // and its width
    bool wasLaunching = false;
    float launchingSince = 0;   // when the launch's animation started
    float scroll[TAB_COUNT] = {}; // each list's scroll, sliding to keep the selection in view
};

State state;

// --- Colours (the OXOS palette, from its boot splash)

Colour MakeColour(uint32_t rgb, float alpha = 1.0f)
{
    return Colour{((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, alpha};
}

Colour FadeColour(Colour colour, float alpha)
{
    colour.a *= alpha;
    return colour;
}

const Colour GREEN = MakeColour(0x8BE31F);
const Colour LIGHT_GREEN = MakeColour(0xC9F58A);
const Colour PALE_GREEN = MakeColour(0xF4FFE6);
const Colour DARK_GREEN = MakeColour(0x3C7A0C);
const Colour DEEP_GREEN = MakeColour(0x0B1F04);
const Colour METAL = MakeColour(0x5E6B58);
const Colour TEXT = MakeColour(0xE6F2DE);
const Colour DIM_TEXT = MakeColour(0x8FA58A);
const Colour AMBER = MakeColour(0xFFC23D);
const Colour RED = MakeColour(0xFF6A5C);

float SmoothStep(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// --- Shapes

void DrawTriangles(const std::vector<canvas::Vertex> &vertices, const std::vector<int> &indexes, Blend blend)
{
    canvas::DrawGeometry(nullptr, vertices.data(), static_cast<int>(vertices.size()), indexes.data(), static_cast<int>(indexes.size()), blend);
}

// A rectangle with a colour at each corner (top left, top right, bottom right, bottom left).
void FillCorners(const Rect &rect, Colour topLeft, Colour topRight, Colour bottomRight, Colour bottomLeft,
                 Blend blend = Blend::BLEND)
{
    DrawTriangles({{{rect.x, rect.y}, topLeft, {}}, {{rect.x + rect.w, rect.y}, topRight, {}}, {{rect.x + rect.w, rect.y + rect.h}, bottomRight, {}},
                   {{rect.x, rect.y + rect.h}, bottomLeft, {}}},
                  {0, 1, 2, 0, 2, 3}, blend);
}

void FillDown(const Rect &rect, Colour top, Colour bottom, Blend blend = Blend::BLEND)
{
    FillCorners(rect, top, top, bottom, bottom, blend);
}

void FillAcross(const Rect &rect, Colour left, Colour right, Blend blend = Blend::BLEND)
{
    FillCorners(rect, left, right, right, left, blend);
}

// The outline of a rectangle with corners of radius, clockwise from the top left.
std::vector<Point> MakeRoundedOutline(const Rect &rect, float radius)
{
    constexpr int STEPS = 5;
    radius = std::min({radius, rect.w / 2, rect.h / 2});
    const Point centres[4] = {{rect.x + rect.w - radius, rect.y + radius},
                                   {rect.x + rect.w - radius, rect.y + rect.h - radius},
                                   {rect.x + radius, rect.y + rect.h - radius},
                                   {rect.x + radius, rect.y + radius}};
    std::vector<Point> points;
    for (int corner = 0; corner < 4; corner++) {
        for (int step = 0; step <= STEPS; step++) {
            float angle = (static_cast<float>(corner) - 1 + static_cast<float>(step) / STEPS) * std::numbers::pi_v<float> / 2;
            points.push_back({centres[corner].x + radius * std::cos(angle), centres[corner].y + radius * std::sin(angle)});
        }
    }
    return points;
}

// A convex outline filled, a colour at its top and one at its bottom.
void FillOutline(const std::vector<Point> &points, Colour top, Colour bottom, Blend blend = Blend::BLEND)
{
    float minimumY = points[0].y;
    float maximumY = points[0].y;
    for (const Point &point : points) {
        minimumY = std::min(minimumY, point.y);
        maximumY = std::max(maximumY, point.y);
    }
    std::vector<canvas::Vertex> vertices;
    std::vector<int> indexes;
    for (const Point &point : points) {
        float t = maximumY > minimumY ? (point.y - minimumY) / (maximumY - minimumY) : 0;
        Colour colour{top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t, top.b + (bottom.b - top.b) * t, top.a + (bottom.a - top.a) * t};
        vertices.push_back({point, colour, {}});
    }
    for (int index = 1; index + 1 < static_cast<int>(points.size()); index++) {
        indexes.push_back(0);
        indexes.push_back(index);
        indexes.push_back(index + 1);
    }
    DrawTriangles(vertices, indexes, blend);
}

// A band between two closed outlines of as many points.
void StrokeOutline(const std::vector<Point> &outer, const std::vector<Point> &inner, Colour colour, Blend blend)
{
    std::vector<canvas::Vertex> vertices;
    std::vector<int> indexes;
    int count = static_cast<int>(outer.size());
    for (int index = 0; index < count; index++) {
        vertices.push_back({outer[static_cast<size_t>(index)], colour, {}});
        vertices.push_back({inner[static_cast<size_t>(index)], colour, {}});
    }
    for (int index = 0; index < count; index++) {
        int here = 2 * index;
        int next = 2 * ((index + 1) % count);
        indexes.insert(indexes.end(), {here, here + 1, next, next, here + 1, next + 1});
    }
    DrawTriangles(vertices, indexes, blend);
}

void FillRounded(const Rect &rect, float radius, Colour top, Colour bottom, Blend blend = Blend::BLEND)
{
    FillOutline(MakeRoundedOutline(rect, radius), top, bottom, blend);
}

void StrokeRounded(const Rect &rect, float radius, float width, Colour colour, Blend blend = Blend::BLEND)
{
    Rect inner{rect.x + width, rect.y + width, rect.w - 2 * width, rect.h - 2 * width};
    StrokeOutline(MakeRoundedOutline(rect, radius), MakeRoundedOutline(inner, std::max(0.0f, radius - width)), colour, blend);
}

// A soft light around a rounded rectangle: rings fading outwards, added to what is there.
void DrawGlow(const Rect &rect, float radius, Colour colour, float spread)
{
    constexpr int RINGS = 6;
    for (int ring = 0; ring < RINGS; ring++) {
        float step = spread / RINGS;
        float out = spread * static_cast<float>(ring) / RINGS + step;
        Rect around{rect.x - out, rect.y - out, rect.w + 2 * out, rect.h + 2 * out};
        StrokeRounded(around, radius + out, step, FadeColour(colour, 1.0f - static_cast<float>(ring) / RINGS), Blend::ADD);
    }
}

void FillCircle(float centreX, float centreY, float radius, Colour colour, Blend blend = Blend::BLEND)
{
    std::vector<Point> points;
    for (int step = 0; step < 24; step++) {
        float angle = static_cast<float>(step) * std::numbers::pi_v<float> / 12;
        points.push_back({centreX + radius * std::cos(angle), centreY + radius * std::sin(angle)});
    }
    FillOutline(points, colour, colour, blend);
}

// A panel: dark green glass with a green edge.
void DrawPanel(const Rect &rect)
{
    FillRounded(rect, 10, MakeColour(0x0B1A0E, 0.82f), MakeColour(0x030805, 0.9f));
    StrokeRounded(rect, 10, 1, FadeColour(GREEN, 0.45f));
}

// --- Text in SDL's debug font: 8 x 8 characters, drawn scale times as large

float MeasureText(const std::string &text, float scale)
{
    return static_cast<float>(text.size()) * 8 * scale;
}

void DrawText(float x, float y, float scale, Colour colour, const std::string &text)
{
    // The render scale scales the clip rectangle too: it is set again in the scaled coordinates, and put back.
    canvas::ClipRect clip{};
    bool clipped = canvas::GetClip(&clip);
    canvas::SetScale(scale);
    if (clipped) {
        canvas::ClipRect scaled{static_cast<int>(static_cast<float>(clip.x) / scale), static_cast<int>(static_cast<float>(clip.y) / scale),
                                static_cast<int>(static_cast<float>(clip.w) / scale), static_cast<int>(static_cast<float>(clip.h) / scale)};
        canvas::SetClip(&scaled);
    }
    canvas::DrawDebugText(x / scale, y / scale, colour, text.c_str());
    canvas::SetScale(1);
    if (clipped)
        canvas::SetClip(&clip);
}

// Text in the debug font slanted as italics: each of the font's 8 rows drawn on its own, the upper ones further right.
void DrawSlantedText(float x, float y, Colour colour, const std::string &text)
{
    for (int row = 0; row < 8; row++) {
        canvas::ClipRect band{static_cast<int>(x) - 4, static_cast<int>(y) + row, static_cast<int>(MeasureText(text, 1)) + 12, 1};
        canvas::SetClip(&band);
        DrawText(x + static_cast<float>(7 - row) * 0.35f, y, 1, colour, text);
    }
    canvas::SetClip(nullptr);
}

// Text with a dark shadow under it, readable over anything.
void DrawShadowedText(float x, float y, float scale, Colour colour, const std::string &text)
{
    DrawText(x + scale, y + scale, scale, MakeColour(0x000000, 0.8f * colour.a), text);
    DrawText(x, y, scale, colour, text);
}

// Text with a green halo: the text drawn faintly around itself (one character pixel away, at most two canvas units for
// large text), then over it.
void DrawGlowingText(float x, float y, float scale, Colour colour, Colour halo, const std::string &text)
{
    float spread = std::min(scale, 2.0f);
    for (int dx = -1; dx <= 1; dx++) {
        for (int dy = -1; dy <= 1; dy++)
            DrawText(x + static_cast<float>(dx) * spread, y + static_cast<float>(dy) * spread, scale, halo, text);
    }
    DrawText(x, y, scale, colour, text);
}

// At most characters of text; longer text ends in "..".
std::string ShortenText(const std::string &text, size_t characters)
{
    if (text.size() <= characters)
        return text;
    return characters < 3 ? text.substr(0, characters) : text.substr(0, characters - 2) + "..";
}

// Text broken into lines of at most characters, at spaces or backslashes where it can be; a '\n' starts a new line.
std::vector<std::string> WrapText(const std::string &text, size_t characters)
{
    std::vector<std::string> lines;
    size_t newline = text.find('\n');
    if (newline != std::string::npos) {
        lines = WrapText(text.substr(0, newline), characters);
        std::vector<std::string> after = WrapText(text.substr(newline + 1), characters);
        lines.insert(lines.end(), after.begin(), after.end());
        return lines;
    }
    std::string rest = text;
    while (rest.size() > characters) {
        size_t cut = rest.find_last_of(" \\", characters - 1);
        cut = cut == std::string::npos || cut == 0 ? characters : cut + 1;
        std::string line = rest.substr(0, cut);
        while (!line.empty() && line.back() == ' ')
            line.pop_back();
        lines.push_back(line);
        rest = rest.substr(cut);
    }
    if (!rest.empty())
        lines.push_back(rest);
    return lines;
}

std::string UpperCase(std::string text)
{
    for (char &character : text) {
        if (character >= 'a' && character <= 'z')
            character = static_cast<char>(character - 'a' + 'A');
    }
    return text;
}

// A section heading: a rule fading out to both sides, the heading on a dark plate in its middle.
void DrawHeading(float x, float y, float width, const std::string &heading)
{
    float ruleY = y + HEADING_H / 2;
    FillAcross(Rect{x, ruleY, width / 2, 1}, FadeColour(GREEN, 0), FadeColour(GREEN, 0.6f));
    FillAcross(Rect{x + width / 2, ruleY, width / 2, 1}, FadeColour(GREEN, 0.6f), FadeColour(GREEN, 0));
    std::string text = " " + heading + " ";
    float textWidth = MeasureText(text, 1);
    FillRounded(Rect{x + (width - textWidth) / 2 - 4, ruleY - 6, textWidth + 8, 12}, 3, MakeColour(0x07110A), MakeColour(0x07110A));
    DrawText(x + (width - textWidth) / 2, ruleY - 3, 1, LIGHT_GREEN, text);
}

// --- Controls

// How a status lamp is lit.
enum class Lamp : uint8_t {
    OFF,    // dark
    ON,     // green, with a soft glow
    AMBER,  // waiting (for an address, for the network), slowly pulsing
    RED,    // an error, with its reason under it
};

// The text under a lamp, in the lamp's colour.
Colour LampTextColour(Lamp lamp)
{
    switch (lamp) {
    case Lamp::ON:
        return LIGHT_GREEN;
    case Lamp::AMBER:
        return AMBER;
    case Lamp::RED:
        return RED;
    case Lamp::OFF:
        break;
    }
    return DIM_TEXT;
}

// A round indicator lamp centred at x, y: a bulb with a highlight, and a glow around it when lit.
void DrawLamp(float x, float y, Lamp lamp, float t)
{
    constexpr float RADIUS = 6;
    if (lamp == Lamp::OFF) {
        FillCircle(x, y, RADIUS + 1, MakeColour(0x2A3326));
        FillCircle(x, y, RADIUS, MakeColour(0x0E140D));
        FillCircle(x - 1.5f, y - 2, 2.2f, MakeColour(0xFFFFFF, 0.10f));
        return;
    }
    Colour colour = lamp == Lamp::ON ? GREEN : lamp == Lamp::RED ? MakeColour(0xFF3B2F) : AMBER;
    Colour rim = lamp == Lamp::ON ? DARK_GREEN : lamp == Lamp::RED ? MakeColour(0x7A1410) : MakeColour(0xB07A10);
    Colour centre = lamp == Lamp::ON ? LIGHT_GREEN : lamp == Lamp::RED ? MakeColour(0xFF9A8F) : MakeColour(0xFFE08A);
    float strength = lamp == Lamp::AMBER ? 0.65f + 0.35f * std::sin(t * 3) : 1.0f;
    for (int ring = 4; ring >= 1; ring--)
        FillCircle(x, y, RADIUS + 3.0f * static_cast<float>(ring), FadeColour(colour, 0.07f * strength), Blend::ADD);
    FillCircle(x, y, RADIUS + 1, FadeColour(rim, strength));
    FillCircle(x, y, RADIUS, FadeColour(colour, strength));
    FillCircle(x, y - 1, RADIUS - 2, FadeColour(centre, 0.8f * strength));
    FillCircle(x - 1.5f, y - 2.5f, 2.0f, MakeColour(0xFFFFFF, 0.75f * strength));
}

void DrawButton(float x, float y, const char *label, Colour colour)
{
    FillCircle(x + 9, y + 9, 10, FadeColour(colour, 0.25f), Blend::ADD);
    FillCircle(x + 9, y + 9, 9, colour);
    FillCircle(x + 9, y + 7, 6, MakeColour(0xFFFFFF, 0.25f));
    DrawText(x + 9 - 4 * static_cast<float>(std::strlen(label)), y + 5, 1, MakeColour(0x000000), label);
}

// BACK, LT and the like: a small grey pill with the button's name. Returns its width.
float DrawPillButton(float x, float y, const char *label)
{
    float width = MeasureText(label, 1) + 8;
    FillRounded(Rect{x, y + 2, width, 15}, 7, MakeColour(0xD8D8D8), MakeColour(0x8A8A8A));
    DrawText(x + 4, y + 6, 1, MakeColour(0x101010), label);
    return width;
}

// One hint of the legend at x: a button and what it does; returns the x after it.
float DrawHint(float x, const char *button, const std::string &label, float y = HINTS_Y)
{
    float used = 0;
    if (std::strlen(button) == 1) {
        Colour colour = button[0] == 'A' ? MakeColour(0x47C83E) : button[0] == 'X' ? MakeColour(0x2F7BE0) : button[0] == 'Y' ? MakeColour(0xE8B923)
                                                                                                                    : MakeColour(0xE53935);
        DrawButton(x, y, button, colour);
        used = 18;
    } else {
        used = DrawPillButton(x, y, button);
    }
    DrawText(x + used + 6, y + 5, 1, TEXT, label);
    return x + used + 6 + MeasureText(label, 1) + 18;
}

// --- The logo, the background and the scanlines

void DrawLogo(float t)
{
    if (state.logo == nullptr)
        return;
    Rect where{(state.width - LOGO_WIDTH) / 2, 2, LOGO_WIDTH, LOGO_HEIGHT};
    float fadeIn = SmoothStep(t / 0.6f);
    canvas::DrawTexture(state.logo, where, Colour{1, 1, 1, fadeIn}, Blend::BLEND);
    FillAcross(Rect{where.x + RULE_OUTER, where.y + RULE_Y, RULE_LEFT_END - RULE_OUTER, 1.4f}, FadeColour(GREEN, 0), FadeColour(GREEN, fadeIn));
    FillAcross(Rect{where.x + RULE_RIGHT_START, where.y + RULE_Y, LOGO_WIDTH - RULE_OUTER - RULE_RIGHT_START, 1.4f}, FadeColour(GREEN, fadeIn),
               FadeColour(GREEN, 0));
    // The glow the SVG's filters would give: the logo added again, a little larger, breathing.
    float breath = 0.10f + 0.06f * std::sin(t * 2.2f);
    for (float grow : {3.0f, 6.0f}) {
        Rect glow{where.x - grow, where.y - grow / 3, where.w + 2 * grow, where.h + 2 * grow / 3};
        canvas::DrawTexture(state.logo, glow, Colour{1, 1, 1, fadeIn * breath}, Blend::ADD);
    }
}

constexpr int SPARK_COUNT = 48;

struct Spark {
    float x;
    float y;
    float speed;
    float size;
    float phase;
};

Spark sparks[SPARK_COUNT];  // where each spark is, moving up
std::minstd_rand sparkRandom;

// A random number from 0 up to 1.
float RandomFraction()
{
    return std::uniform_real_distribution<float>(0.0f, 1.0f)(sparkRandom);
}

void MakeSparks()
{
    for (Spark &spark : sparks)
        spark = Spark{RandomFraction() * state.width, RandomFraction() * HEIGHT, 8 + RandomFraction() * 22, 1 + RandomFraction() * 1.6f,
                      RandomFraction() * 6.28f};
}

// A dark green gradient, a perspective grid sliding towards the viewer, and rising sparks.
void DrawBackground(float t, float dt)
{
    FillDown(Rect{0, 0, state.width, HEIGHT}, MakeColour(0x010402), MakeColour(0x061A0B), Blend::NONE);
    constexpr float HORIZON = 250;
    float vanishX = state.width / 2;
    for (int line = -14; line <= 14; line++)
        canvas::DrawLine(vanishX + static_cast<float>(line) * 6.0f, HORIZON, vanishX + static_cast<float>(line) * 70.0f, HEIGHT, FadeColour(GREEN, 0.07f),
                         Blend::ADD);
    float slide = std::fmod(t * 0.35f, 1.0f);
    for (int line = 0; line < 14; line++) {
        float depth = (static_cast<float>(line) + slide) / 14.0f;
        float y = HORIZON + (HEIGHT - HORIZON) * depth * depth;
        canvas::DrawLine(0, y, state.width, y, FadeColour(GREEN, 0.10f * depth), Blend::ADD);
    }
    FillDown(Rect{0, HORIZON - 30, state.width, 60}, MakeColour(0x8BE31F, 0), MakeColour(0x8BE31F, 0.05f), Blend::ADD);
    for (Spark &spark : sparks) {
        spark.y -= spark.speed * dt;
        if (spark.y < -4) {
            spark.y = HEIGHT + 4;
            spark.x = RandomFraction() * state.width;
        }
        float twinkle = 0.35f + 0.35f * std::sin(t * 2.5f + spark.phase);
        FillCircle(spark.x, spark.y, spark.size, FadeColour(LIGHT_GREEN, twinkle * 0.5f), Blend::ADD);
    }
}

// Scanlines over everything, and the sides darker.
void DrawScanlines()
{
    static std::vector<Rect> lines;
    if (lines.empty()) {
        for (int y = 0; y < static_cast<int>(HEIGHT); y += 3)
            lines.push_back(Rect{0, static_cast<float>(y), state.width, 1});
    }
    canvas::FillRects(lines.data(), static_cast<int>(lines.size()), Colour{0, 0, 0, 0.18f}, Blend::BLEND);
    FillAcross(Rect{0, 0, 60, HEIGHT}, MakeColour(0, 0.55f), MakeColour(0, 0));
    FillAcross(Rect{state.width - 60, 0, 60, HEIGHT}, MakeColour(0, 0), MakeColour(0, 0.55f));
}
// --- The console card, beside every tab (XODK Dash's)

float CardWidth()
{
    return state.width > 700 ? 262 : 200;
}

// The box right of the card, under the tabs, that each tab fills.
Rect RightBox()
{
    float x = CARD_X + CardWidth() + 12;
    return Rect{x, PANEL_Y, state.width - CARD_X - x, PANEL_H};
}

// A line under a service's name, in its colour.
struct ServiceLine {
    std::string text;
    Colour colour;
};

// One service: its lamp and name, and its lines under them. Returns the y after it.
float DrawService(float x, float y, float width, const std::string &name, Lamp lamp, const std::vector<ServiceLine> &lines, float t)
{
    DrawLamp(x + 6, y + 8, lamp, t);
    DrawShadowedText(x + 20, y + 4, 1, lamp == Lamp::OFF ? DIM_TEXT : TEXT, name);
    size_t room = static_cast<size_t>((width - 22) / 8);
    float lineY = y + 18;
    for (const ServiceLine &line : lines) {
        DrawText(x + 20, lineY, 1, line.colour, ShortenText(line.text, room));
        lineY += 12;
    }
    return lineY + 6;
}

std::string FormatBytes(double bytes)
{
    char text[32];
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    while (bytes >= 1024 && unit < 4) {
        bytes /= 1024;
        unit++;
    }
    std::snprintf(text, sizeof(text), unit == 0 ? "%.0f %s" : "%.1f %s", bytes, units[unit]);
    return text;
}

// The file name of a path, "bios_v0.6.7_256k.bin".
std::string FileName(const std::string &path)
{
    size_t slash = path.find_last_of('\\');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The console card: the flashed kernel (lit when it is the one running), the active kernel and where it came from, the kernel at power up (amber when it
// is not the active one), why the last power up's image could not be used, and the drives' free space.
void DrawCard(const View &view, float t, float slide)
{
    float width = CardWidth();
    float x = CARD_X - (1 - slide) * (width + 40);
    DrawPanel(Rect{x, CARD_Y, width, CARD_H});
    float inner = x + 12;
    float innerWidth = width - 24;
    DrawHeading(inner, CARD_Y + 4, innerWidth, "KERNEL INFO");
    float y = CARD_Y + 28;
    const boot_data::Kernels &k = view.kernels;
    auto oxos = [](const std::string &version) {
        return version.empty() ? std::string("UNKNOWN") : "OXOS " + UpperCase(version);
    };
    // The kernel that started first: the one in flash, or the OXOS Loader's in its place (spec 55); active when it booted itself.
    bool fromLoader = k.bootedFrom == "loader";
    bool fromFlash = k.bootedFrom == "flash" || fromLoader;
    y = DrawService(inner, y, innerWidth, k.flashIsLoader ? "LOADER KERNEL" : "FLASHED KERNEL", fromFlash ? Lamp::ON : Lamp::OFF,
                    {ServiceLine{oxos(k.flashVersion), fromFlash ? TEXT : DIM_TEXT}}, t);
    std::string source = k.bootedFrom == "disk"      ? "DISK"
                         : k.bootedFrom == "netboot" ? "NETBOOT"
                         : k.bootedFrom == "flash"   ? "FLASH"
                         : fromLoader                ? "OXOS LOADER"
                                                     : "UNKNOWN";
    if (k.bootedOnce)
        source += " (ONCE)";
    y = DrawService(inner, y, innerWidth, "ACTIVE KERNEL", Lamp::ON, {ServiceLine{oxos(k.running), TEXT}, ServiceLine{"SOURCE: " + source, LIGHT_GREEN}}, t);
    // The kernel at power up is the active one when the active one came from that image, or both are the flashed kernel.
    bool same = k.diskEnabled ? k.bootedFrom == "disk" && UpperCase(k.bootedFile) == UpperCase(k.diskFile) : fromFlash;
    // Its version, as the active kernel's: the flashed kernel's, or the default image's (its file name when it is not among the images).
    std::string atPowerUp = oxos(k.flashVersion);
    if (k.diskEnabled) {
        atPowerUp = UpperCase(FileName(k.diskFile));
        for (const boot_data::Image &image : view.images) {
            if (UpperCase(image.path) == UpperCase(k.diskFile))
                atPowerUp = oxos(image.version);
        }
    }
    y = DrawService(inner, y, innerWidth, "POWER UP KERNEL", same ? Lamp::ON : Lamp::AMBER,
                    {ServiceLine{atPowerUp, same ? TEXT : AMBER},
                     ServiceLine{k.diskEnabled ? "SOURCE: DISK" : "SOURCE: FLASH", same ? LIGHT_GREEN : AMBER}}, t);
    if (!k.problem.empty()) {
        size_t colon = k.problem.rfind(": ");
        std::string reason = UpperCase(colon == std::string::npos ? k.problem : k.problem.substr(colon + 2));
        std::vector<ServiceLine> lines;
        for (const std::string &line : WrapText("IMAGE NOT USED: " + reason, static_cast<size_t>((innerWidth - 22) / 8)))
            lines.push_back(ServiceLine{line, RED});
        y = DrawService(inner, y, innerWidth, "LAST POWER UP", Lamp::RED, lines, t);
    }
    // The console: a label and its value on each line.
    DrawHeading(inner, y - 6, innerWidth, "CONSOLE INFO");
    y += 20;
    const boot_data::Console &c = view.console;
    auto info = [&](const char *label, const std::string &value) {
        DrawText(inner, y, 1, DIM_TEXT, label);
        DrawText(inner + 64, y, 1, TEXT, ShortenText(value, static_cast<size_t>((innerWidth - 64) / 8))); // after the longest label, ENCODER
        y += 12;
    };
    info("MEMORY", c.memoryMb ? std::to_string(c.memoryMb) + " MB" : std::string("UNKNOWN"));
    if (c.hasTemperatures)
        info("TEMP", "CPU " + std::to_string(c.cpuTemperature) + "C MB " + std::to_string(c.boardTemperature) + "C");
    info("ENCODER", c.video);
    info("AV", c.avCable);
    info("VIDEO", c.tvStandard);
    info("REGION", c.region);
    y += 6;
    for (const char *drive : {"C:\\", "E:\\", "F:\\", "G:\\"}) {
        if (y > CARD_Y + CARD_H - 16)
            break;
        if (!xodk::console::storage::IsDriveMounted(drive[0]))
            continue;
        std::optional<xodk::console::storage::DriveSpace> space = xodk::console::storage::GetDriveSpace(drive);
        if (!space)
            continue;
        std::string free = FormatBytes(static_cast<double>(space->freeBytes)) + " FREE";
        DrawText(inner, y, 1, TEXT, std::string(1, drive[0]));
        float barX = inner + 14;
        float barWidth = innerWidth - 14 - MeasureText(free, 1) - 8;
        double used = space->totalBytes > 0 ? 1.0 - static_cast<double>(space->freeBytes) / static_cast<double>(space->totalBytes) : 0;
        FillRounded(Rect{barX, y, barWidth, 7}, 3, MakeColour(0x14301A), MakeColour(0x0A1A0E));
        float filled = barWidth * static_cast<float>(used);
        if (filled >= 6)
            FillRounded(Rect{barX, y, filled, 7}, 3, used > 0.9 ? AMBER : LIGHT_GREEN, used > 0.9 ? MakeColour(0xB07A10) : DARK_GREEN);
        DrawText(inner + innerWidth - MeasureText(free, 1), y, 1, DIM_TEXT, free);
        y += 13;
    }
}

// --- Lists (XODK Dash's)

// The selection bar at y across width from x: a green band fading to the right, a bright edge and a bobbing chevron.
void DrawSelectionBar(float x, float y, float width, float height, float t)
{
    float pulse = 0.75f + 0.25f * std::sin(t * 4);
    FillAcross(Rect{x, y, width, height}, FadeColour(GREEN, 0.38f * pulse), FadeColour(GREEN, 0.04f), Blend::ADD);
    FillDown(Rect{x, y, 3, height}, PALE_GREEN, GREEN);
    float bob = 2 * std::sin(t * 6);
    FillOutline({{x - 9 + bob, y + 7}, {x - 3 + bob, y + height / 2}, {x - 9 + bob, y + height - 7}}, LIGHT_GREEN, LIGHT_GREEN);
}

// A radio button and its label at x, y; the highlighted one ringed. Returns the x after it.
float DrawRadio(float x, float y, const char *label, bool on, bool green, bool highlighted, bool usable, float t)
{
    constexpr float RADIUS = 6;
    float centreX = x + RADIUS;
    float centreY = y + 4;
    if (highlighted) {
        float pulse = 0.6f + 0.4f * std::sin(t * 4);
        FillCircle(centreX, centreY, RADIUS + 6, FadeColour(GREEN, 0.25f * pulse), Blend::ADD);
        FillCircle(centreX, centreY, RADIUS + 3, FadeColour(PALE_GREEN, pulse));
        FillCircle(centreX, centreY, RADIUS + 1.5f, MakeColour(0x0E140D));
    }
    Colour rim = usable ? (on && green ? GREEN : METAL) : MakeColour(0x2A3326);
    FillCircle(centreX, centreY, RADIUS, rim);
    FillCircle(centreX, centreY, RADIUS - 1.5f, MakeColour(0x0E140D));
    if (on)
        FillCircle(centreX, centreY, RADIUS - 3, usable && green ? LIGHT_GREEN : METAL);
    Colour labelColour = !usable ? FadeColour(DIM_TEXT, 0.5f) : on && green ? PALE_GREEN : on ? TEXT : DIM_TEXT;
    DrawText(x + 2 * RADIUS + 5, y, 1, labelColour, label);
    return x + 2 * RADIUS + 5 + MeasureText(label, 1) + 14;
}

// A button in the trainers' START GAME style: lit and pulsing while highlighted, else a green frame.
void DrawBoxButton(const Rect &button, const char *label, bool lit, float t)
{
    float scale = MeasureText(label, 2) <= button.w - 16 ? 2 : 1;
    float labelX = button.x + (button.w - MeasureText(label, scale)) / 2;
    float labelY = button.y + (button.h - 8 * scale) / 2;
    if (lit) {
        float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
        DrawGlow(button, 8, FadeColour(GREEN, 0.28f * pulse), 12);
        FillRounded(button, 8, LIGHT_GREEN, DARK_GREEN);
        FillRounded(Rect{button.x + 2, button.y + 2, button.w - 4, button.h / 2 - 2}, 7, MakeColour(0xFFFFFF, 0.28f), MakeColour(0xFFFFFF, 0.06f));
        DrawText(labelX, labelY, scale, MakeColour(0x061204), label);
    } else {
        FillRounded(button, 8, MakeColour(0x14301A), MakeColour(0x0A1A0E));
        StrokeRounded(button, 8, 2, FadeColour(GREEN, 0.7f));
        DrawGlowingText(labelX, labelY, scale, LIGHT_GREEN, FadeColour(GREEN, 0.15f), label);
    }
}

// APPLY and RESET side by side; highlighted is the lit column, -1 for none.
void DrawApplyReset(float x, float y, float width, int highlighted, float t)
{
    float half = (width - 10) / 2;
    DrawBoxButton(Rect{x, y, half, ROW_H + 4}, "APPLY", highlighted == FIRST_COLUMN, t);
    DrawBoxButton(Rect{x + half + 10, y, half, ROW_H + 4}, "RESET", highlighted == SECOND_COLUMN, t);
}

// The scroll that keeps row selected of count rows of height in view, sliding there.
float ScrollTo(Tab tab, int selected, int count, float height, float visible)
{
    float content = height * static_cast<float>(count);
    float wanted = std::clamp(height * static_cast<float>(selected) - visible / 2 + height, 0.0f, std::max(0.0f, content - visible));
    float &scroll = state.scroll[static_cast<int>(tab)];
    scroll += (wanted - scroll) * 0.25f;
    return scroll;
}

// --- The BOOT tab: the kernel in flash and the OXOS images on the disk, as XODK Dash lists its extensions

// A row of a list: its name and a line under it, in the small font (XODK Dash's rows are larger; the user wants these small).
constexpr float ITEM_H = 28;

constexpr float SECTION_H = 18; // a source's heading row

// The y of each row from the list's top, and the list's height.
std::vector<float> KernelRowTops(const View &view, float *height)
{
    std::vector<float> tops;
    float y = 0;
    for (const KernelRow &row : view.kernelRows) {
        tops.push_back(y);
        y += row.heading ? SECTION_H : ITEM_H;
    }
    *height = y;
    return tops;
}

void DrawKernelsTab(const View &view, float t, float slide)
{
    Rect box = RightBox();
    float x = box.x + (1 - slide) * 30;
    DrawPanel(Rect{x, box.y, box.w, box.h});
    float inner = x + 14;
    float innerWidth = box.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    float top = PANEL_Y + 8;
    float visible = PANEL_Y + PANEL_H - 8 - top;
    float content = 0;
    std::vector<float> tops = KernelRowTops(view, &content);
    int selected = std::clamp(view.kernelSelected, 0, std::max(0, CountKernelRows(view) - 1));
    float selectedTop = tops.empty() ? 0 : tops[static_cast<size_t>(selected)];
    float wanted = std::clamp(selectedTop - visible / 2 + ITEM_H, 0.0f, std::max(0.0f, content - visible));
    float &scroll = state.scroll[static_cast<int>(Tab::BOOT)];
    scroll += (wanted - scroll) * 0.25f;
    canvas::ClipRect clip{static_cast<int>(box.x), static_cast<int>(top), static_cast<int>(box.w), static_cast<int>(visible)};
    canvas::SetClip(&clip);
    for (int index = 0; index < CountKernelRows(view); index++) {
        const KernelRow &row = view.kernelRows[static_cast<size_t>(index)];
        float y = top + tops[static_cast<size_t>(index)] - scroll;
        if (y < top - ITEM_H || y > top + visible)
            continue;
        if (row.heading) {
            // A source, as XODK Dash heads each title folder: its name, a rule, its count at the right.
            std::string count = std::to_string(row.count) + (row.count == 1 ? " KERNEL" : " KERNELS");
            DrawText(inner, y + 6, 1, LIGHT_GREEN, row.label);
            float labelWidth = MeasureText(row.label, 1);
            float ruleEnd = innerWidth - MeasureText(count, 1) - 8;
            FillAcross(Rect{inner + labelWidth + 8, y + 10, std::max(0.0f, ruleEnd - labelWidth - 8), 1}, FadeColour(GREEN, 0.5f), FadeColour(GREEN, 0));
            DrawText(inner + innerWidth - MeasureText(count, 1), y + 6, 1, DIM_TEXT, count);
            continue;
        }
        const boot_data::Image *image = RowImage(view, index);
        bool isDefault = IsDefault(view, index);
        float rowX = inner + 10;
        float rowWidth = innerWidth - 10;
        if (index == selected)
            DrawSelectionBar(rowX, y, rowWidth, ITEM_H - 2, t);
        DrawLamp(rowX + 16, y + ITEM_H / 2 - 1, isDefault ? Lamp::ON : Lamp::OFF, t);
        std::string version = image ? image->version : view.kernels.flashVersion;
        std::string name = "OXOS " + (version.empty() ? std::string("?") : UpperCase(version));
        DrawShadowedText(rowX + 28, y + 4, 1, TEXT, ShortenText(name, static_cast<size_t>(std::max(1.0f, (rowWidth - 150) / 8))));
        // The badges at the right: the default (green), the active one.
        float right = rowX + rowWidth - 4;
        auto badge = [&](const char *text, Colour colour) {
            float w = MeasureText(text, 1) + 10;
            FillRounded(Rect{right - w, y + 7, w, 13}, 6, colour, FadeColour(colour, 0.6f));
            DrawText(right - w + 5, y + 10, 1, MakeColour(0x061204), text);
            right -= w + 6;
        };
        if (isDefault)
            badge("DEFAULT", GREEN);
        if (IsBooted(view, index))
            badge("ACTIVE", LIGHT_GREEN);
        std::string detail = image ? image->name : std::string(view.kernels.flashIsLoader ? "kernel in the OXOS Loader" : "kernel saved in flash");
        DrawText(rowX + 28, y + 15, 1, DIM_TEXT, ShortenText(detail, room - 6));
    }
    canvas::SetClip(nullptr);
}

// --- The LIVE UPDATE tab: OXOS's releases on GitHub, newest first, as the BOOT tab lists the kernels

// The release's number without a build's flavour ("0.6.7+kfds": "0.6.7").
std::string ReleaseOf(const std::string &version)
{
    return version.substr(0, version.find('+'));
}

void DrawLiveUpdateTab(const View &view, float t, float slide)
{
    Rect box = RightBox();
    float x = box.x + (1 - slide) * 30;
    DrawPanel(Rect{x, box.y, box.w, box.h});
    float inner = x + 14;
    float innerWidth = box.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    const live_update::Status &update = view.update;
    DrawHeading(inner, PANEL_Y + 4, innerWidth, "OXOS RELEASES ON GITHUB  " + std::to_string(update.releases.size()));
    float top = PANEL_Y + 6 + HEADING_H + 4;
    // Checking GitHub, or why it failed (Y checks again).
    auto centred = [&](float y, Colour colour, const std::string &text) {
        DrawText(inner + (innerWidth - MeasureText(text, 1)) / 2, y, 1, colour, ShortenText(text, room));
    };
    if (update.list == live_update::ListStage::IDLE || update.list == live_update::ListStage::LISTING) {
        int dots = static_cast<int>(t * 3) % 4;
        centred(top + 40, DIM_TEXT, "CHECKING GITHUB RELEASES" + std::string(static_cast<size_t>(dots), '.') + std::string(static_cast<size_t>(3 - dots), ' '));
        return;
    }
    if (update.list == live_update::ListStage::FAILED) {
        std::vector<std::string> lines = WrapText(UpperCase(update.listError), room);
        float y = top + 40;
        for (const std::string &line : lines) {
            centred(y, AMBER, line);
            y += 11;
        }
        centred(y + 10, DIM_TEXT, "CHECK THE NETWORK CABLE, THEN Y TO TRY AGAIN");
        return;
    }
    if (update.releases.empty()) {
        centred(top + 40, DIM_TEXT, "NO RELEASES FOUND");
        return;
    }
    float bottom = PANEL_Y + PANEL_H - 8;
    float visible = bottom - top;
    int count = static_cast<int>(update.releases.size());
    int selected = std::clamp(view.updateSelected, 0, count - 1);
    float scroll = ScrollTo(Tab::LIVE_UPDATE, selected, count, ITEM_H, visible);
    // The newest full release (not a pre-release).
    int newest = -1;
    for (int index = 0; index < count && newest < 0; index++) {
        if (!update.releases[static_cast<size_t>(index)].prerelease)
            newest = index;
    }
    canvas::ClipRect clip{static_cast<int>(box.x), static_cast<int>(top), static_cast<int>(box.w), static_cast<int>(visible)};
    canvas::SetClip(&clip);
    for (int index = 0; index < count; index++) {
        const live_update::Release &release = update.releases[static_cast<size_t>(index)];
        float y = top + ITEM_H * static_cast<float>(index) - scroll;
        if (y < top - ITEM_H || y > top + visible)
            continue;
        bool installable = IsInstallable(release);
        if (index == selected)
            DrawSelectionBar(inner, y, innerWidth, ITEM_H - 2, t);
        DrawLamp(inner + 16, y + ITEM_H / 2 - 1, IsRunning(view, release) ? Lamp::ON : Lamp::OFF, t);
        std::string name = "OXOS " + UpperCase(release.version);
        DrawShadowedText(inner + 28, y + 4, 1, installable ? TEXT : DIM_TEXT, ShortenText(name, static_cast<size_t>(std::max(1.0f, (innerWidth - 200) / 8))));
        float right = inner + innerWidth - 4;
        auto badge = [&](const char *text, Colour colour) {
            float w = MeasureText(text, 1) + 10;
            FillRounded(Rect{right - w, y + 7, w, 13}, 6, colour, FadeColour(colour, 0.6f));
            DrawText(right - w + 5, y + 10, 1, MakeColour(0x061204), text);
            right -= w + 6;
        };
        if (index == newest)
            badge("NEWEST", GREEN);
        if (release.prerelease)
            badge("PRE-RELEASE", AMBER);
        if (IsRunning(view, release))
            badge("ACTIVE", LIGHT_GREEN);
        else if (IsOnDisk(view, release))
            badge("ON DISK", LIGHT_GREEN);
        // Older than Kernel From Disk: only a reflash installs it.
        std::string detail = release.date + "  " + FormatBytes(static_cast<double>(release.zipBytes)) + (installable ? "" : "  flash only");
        DrawText(inner + 28, y + 15, 1, installable ? LIGHT_GREEN : FadeColour(DIM_TEXT, 0.6f), ShortenText(detail, room - 6));
    }
    canvas::SetClip(nullptr);
}

// The install under way, over the tab: what it does now and how far, with a bar (sweeping while the share is unknown).
void DrawInstallBox(const View &view, float t)
{
    Rect panel = RightBox();
    float width = std::min(panel.w - 40, 400.0f);
    Rect box{panel.x + (panel.w - width) / 2, panel.y + 56, width, 112};
    FillRounded(Rect{panel.x, panel.y, panel.w, panel.h}, 10, MakeColour(0x000000, 0.55f), MakeColour(0x000000, 0.55f));
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(box, 10, FadeColour(GREEN, 0.22f * pulse), 14);
    FillRounded(box, 10, MakeColour(0x0B1A0E, 0.97f), MakeColour(0x040A05, 0.97f));
    StrokeRounded(box, 10, 2, FadeColour(GREEN, 0.85f));
    const live_update::Status &update = view.update;
    std::string title = "INSTALLING OXOS " + UpperCase(update.installVersion);
    float scale = std::clamp((box.w - 24) / MeasureText(title, 1), 1.0f, 2.0f);
    DrawShadowedText(box.x + (box.w - MeasureText(title, scale)) / 2, box.y + 14, scale, PALE_GREEN, title);
    std::string step;
    switch (update.install) {
    case live_update::InstallStage::DOWNLOADING:
        step = "DOWNLOADING";
        break;
    case live_update::InstallStage::CHECKING:
        step = "CHECKING THE DOWNLOAD";
        break;
    case live_update::InstallStage::BACKING_UP:
        step = "BACKING UP C:\\OXOS";
        break;
    default:
        step = "INSTALLING";
        break;
    }
    if (update.progress >= 0)
        step += "  " + std::to_string(static_cast<int>(update.progress * 100)) + "%";
    DrawText(box.x + (box.w - MeasureText(step, 1)) / 2, box.y + 42, 1, TEXT, ShortenText(step, static_cast<size_t>((box.w - 24) / 8)));
    Rect bar{box.x + 20, box.y + 60, box.w - 40, 10};
    FillRounded(bar, 4, MakeColour(0x14301A), MakeColour(0x0A1A0E));
    StrokeRounded(bar, 4, 1, FadeColour(GREEN, 0.5f));
    if (update.progress >= 0) {
        FillRounded(Rect{bar.x, bar.y, std::max(8.0f, bar.w * std::min(1.0f, update.progress)), bar.h}, 4, LIGHT_GREEN, DARK_GREEN);
    } else {
        float sweep = std::fmod(t * 0.8f, 1.0f) * (bar.w - 60);
        FillRounded(Rect{bar.x + sweep, bar.y, 60, bar.h}, 4, LIGHT_GREEN, DARK_GREEN);
    }
    const char *note = update.install == live_update::InstallStage::DOWNLOADING ? "B CANCELS: NOTHING IS CHANGED YET" : "DON'T TURN THE CONSOLE OFF";
    Colour noteColour = update.install == live_update::InstallStage::DOWNLOADING ? DIM_TEXT : AMBER;
    DrawText(box.x + (box.w - MeasureText(note, 1)) / 2, box.y + 84, 1, noteColour, note);
}

// --- The SETTINGS and EXTENSIONS tabs: switches with ON and OFF, APPLY and RESET while a change is pending (XODK Dash's EXTENSIONS tab)

void DrawSwitchTab(Tab tab, const SwitchList &list, const char *heading, const char *empty, float t, float slide)
{
    Rect box = RightBox();
    float x = box.x + (1 - slide) * 30;
    DrawPanel(Rect{x, box.y, box.w, box.h});
    float inner = x + 14;
    float innerWidth = box.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    DrawHeading(inner, PANEL_Y + 4, innerWidth, std::string(heading) + "  " + std::to_string(list.rows.size()));
    float top = PANEL_Y + 6 + HEADING_H + 4;
    if (list.rows.empty()) {
        DrawText(inner + (innerWidth - MeasureText(empty, 1)) / 2, top + 40, 1, DIM_TEXT, empty);
        return;
    }
    bool pending = HasChanges(list);
    float bottom = PANEL_Y + PANEL_H - 8 - (pending ? ROW_H + 14 : 0);
    float visible = bottom - top;
    int count = static_cast<int>(list.rows.size());
    int selected = std::clamp(list.selected, 0, pending ? count : count - 1);
    float scroll = ScrollTo(tab, std::min(selected, count - 1), count, ITEM_H, visible);
    float radiosWidth = 2 * (12 + 5 + 14) + MeasureText("ON", 1) + MeasureText("OFF", 1);
    float radiosX = inner + innerWidth - radiosWidth + 10;
    canvas::ClipRect clip{static_cast<int>(box.x), static_cast<int>(top), static_cast<int>(box.w), static_cast<int>(visible)};
    canvas::SetClip(&clip);
    for (int row = 0; row < count; row++) {
        const boot_data::Switch &item = list.rows[static_cast<size_t>(row)];
        float y = top + ITEM_H * static_cast<float>(row) - scroll;
        if (y < top - ITEM_H || y > top + visible)
            continue;
        bool rowSelected = row == selected;
        if (rowSelected)
            DrawSelectionBar(inner, y, innerWidth, ITEM_H - 2, t);
        // A switch whose row it needs is off: greyed out and shown OFF (the file keeps its value for when that row is on again).
        bool usable = IsUsable(list, row);
        bool lit = item.on && usable;
        bool on = list.wanted[static_cast<size_t>(row)] && usable;
        DrawLamp(inner + 16, y + ITEM_H / 2 - 1, lit ? Lamp::ON : Lamp::OFF, t);
        float nameRoom = radiosX - (inner + 28) - 8;
        float nameY = item.detail.empty() ? y + ITEM_H / 2 - 5 : y + 4;
        size_t nameChars = static_cast<size_t>(std::max(1.0f, nameRoom / 8));
        DrawShadowedText(inner + 28, nameY, 1, usable ? (lit ? TEXT : DIM_TEXT) : FadeColour(DIM_TEXT, 0.5f), ShortenText(item.label, nameChars));
        int highlighted = rowSelected ? list.column : -1;
        if (!usable)
            highlighted = -1;
        float radioX = DrawRadio(radiosX, y + 9, "ON", on, true, highlighted == FIRST_COLUMN, usable, t);
        DrawRadio(radioX, y + 9, "OFF", !on, false, highlighted == SECOND_COLUMN, usable, t);
        DrawText(inner + 28, y + 15, 1, usable ? (lit ? LIGHT_GREEN : DIM_TEXT) : FadeColour(DIM_TEXT, 0.5f), ShortenText(item.detail, nameChars));
    }
    canvas::SetClip(nullptr);
    if (pending)
        DrawApplyReset(inner + 8, bottom + 6, innerWidth - 8, selected == count ? list.column : -1, t);
}

// --- The UDMA tab: the hard disk's UDMA modes, as the BOOT tab lists the kernels (the lamp and ENABLED on the mode a power up switches to, ACTIVE on
// the one running, DEFAULT on the stock UDMA 2), each with its test's rates once it passed, else UNAVAILABLE until tested or UNSUPPORTED; below them the check
// box for UDMA 6 and START TEST (spec/oxos_internal/57 §10)

// A test's rates as the row shows them, whole MB/s: "W:86MB/s R:88MB/s".
std::string FormatRates(const oxos::disk_udma::MODE_RESULT &result)
{
    return "W:" + std::to_string((result.WriteTenths + 5) / 10) + "MB/s R:" + std::to_string((result.ReadTenths + 5) / 10) + "MB/s";
}

// The line under a mode: a supported one's test rates (none for the stock UDMA 2 untested); an untested one's UNAVAILABLE - PLEASE RUN TEST; one whose
// test did not pass UNSUPPORTED, with why or the rates it measured.
std::string UdmaDetail(const udma::Status &udma, uint32_t mode)
{
    using oxos::disk_udma::MODE_STATUS;
    const oxos::disk_udma::MODE_RESULT &result = udma.results[mode];
    bool measured = result.ReadTenths || result.WriteTenths;
    if (oxos::disk_udma::IsChoosable(mode, udma.results))
        return measured ? FormatRates(result) : "";
    if (result.Status == MODE_STATUS::FROZE)
        return "UNSUPPORTED: FROZE";
    if (result.Status == MODE_STATUS::NOT_OFFERED)
        return "UNSUPPORTED BY THE DISK";
    if (result.Status == MODE_STATUS::NOT_TESTED)
        return "UNAVAILABLE - PLEASE RUN TEST";
    if (measured)
        return "UNSUPPORTED " + FormatRates(result);
    return "UNSUPPORTED: TEST FAILED"; // the disk refused the mode, or a check read failed or differed before the file test
}

// The line under a mode that can't be chosen: grey while untested, yellow when UNSUPPORTED (slower than a lower mode, or not offered by the disk), red
// when its test failed or the console froze in it.
Colour UdmaUnsupportedColour(const udma::Status &udma, uint32_t mode)
{
    using oxos::disk_udma::MODE_STATUS;
    MODE_STATUS status = udma.results[mode].Status;
    if (status == MODE_STATUS::FAILED || status == MODE_STATUS::FROZE)
        return FadeColour(RED, 0.85f);
    if (status == MODE_STATUS::SLOWER || status == MODE_STATUS::NOT_OFFERED)
        return FadeColour(AMBER, 0.85f);
    return FadeColour(DIM_TEXT, 0.6f);
}

// A check box and its label at x, y, ticked or not; greyed out when not usable.
void DrawCheckBox(float x, float y, const std::string &label, bool ticked, bool usable, Colour labelColour, float t)
{
    Rect square{x, y - 2, 12, 12};
    FillRounded(square, 3, MakeColour(0x0E140D), MakeColour(0x0E140D));
    StrokeRounded(square, 3, 1.5f, usable ? (ticked ? GREEN : METAL) : MakeColour(0x2A3326));
    if (ticked)
        FillRounded(Rect{x + 3, y + 1, 6, 6}, 2, usable ? LIGHT_GREEN : METAL, usable ? GREEN : METAL);
    DrawText(x + 20, y, 1, usable ? labelColour : FadeColour(DIM_TEXT, 0.5f), label);
}

void DrawUdmaTab(const View &view, float t, float slide)
{
    const udma::Status &udma = view.udma;
    Rect box = RightBox();
    float x = box.x + (1 - slide) * 30;
    DrawPanel(Rect{x, box.y, box.w, box.h});
    float inner = x + 14;
    float innerWidth = box.w - 30;
    size_t room = static_cast<size_t>(innerWidth / 8);
    float top = PANEL_Y + 8;
    // The disk, as the BOOT tab heads each source: its name, a rule, its model at the right.
    std::string model = udma.model.empty() ? std::string("THE DISK DIDN'T ANSWER") : UpperCase(udma.model);
    DrawText(inner, top + 6, 1, LIGHT_GREEN, "HARD DISK");
    float labelWidth = MeasureText("HARD DISK", 1);
    model = ShortenText(model, room > 14 ? room - 14 : 1);
    float ruleEnd = innerWidth - MeasureText(model, 1) - 8;
    FillAcross(Rect{inner + labelWidth + 8, top + 10, std::max(0.0f, ruleEnd - labelWidth - 8), 1}, FadeColour(GREEN, 0.5f), FadeColour(GREEN, 0));
    DrawText(inner + innerWidth - MeasureText(model, 1), top + 6, 1, DIM_TEXT, model);
    if (!udma.diskKnown)
        return;
    float rowX = inner + 10;
    float rowWidth = innerWidth - 10;
    float y = top + 18;
    for (int row = 0; row < udma::MODE_ROWS; row++, y += ITEM_H) {
        uint32_t mode = udma::FIRST_MODE + static_cast<uint32_t>(row);
        bool supported = oxos::disk_udma::IsChoosable(mode, udma.results);
        bool powerUp = udma.setting == mode;
        if (row == view.udmaSelected)
            DrawSelectionBar(rowX, y, rowWidth, ITEM_H - 2, t);
        DrawLamp(rowX + 16, y + ITEM_H / 2 - 1, powerUp ? Lamp::ON : Lamp::OFF, t);
        // An unsupported mode (untested, failed, froze, slower, not offered) is greyed out: the cursor passes it by.
        DrawShadowedText(rowX + 28, y + 4, 1, supported ? TEXT : FadeColour(DIM_TEXT, 0.6f), "UDMA " + std::to_string(mode));
        // The badges at the right, level with the name: ENABLED (master_udma, the mode a power up switches to: green while it is the one running, grey
        // when another is, as in safe mode, which stays at UDMA 2), ACTIVE (the mode running now), DEFAULT (always UDMA 2, the stock mode). The lamp lit is
        // the enabled mode.
        float right = rowX + rowWidth - 4;
        auto badge = [&](const char *text, Colour colour) {
            float w = MeasureText(text, 1) + 10;
            FillRounded(Rect{right - w, y + 2, w, 12}, 6, colour, FadeColour(colour, 0.6f));
            DrawText(right - w + 5, y + 4, 1, MakeColour(0x061204), text);
            right -= w + 6;
        };
        if (powerUp)
            badge("ENABLED", udma.runningMode == mode ? GREEN : METAL);
        if (udma.runningMode == mode)
            badge("ACTIVE", LIGHT_GREEN);
        if (mode == oxos::disk_udma::STOCK_MODE)
            badge("DEFAULT", METAL);
        size_t detailRoom = static_cast<size_t>(std::max(1.0f, (rowWidth - 28 - 4) / 8));
        DrawText(rowX + 28, y + 15, 1, supported ? DIM_TEXT : UdmaUnsupportedColour(udma, mode), ShortenText(UdmaDetail(udma, mode), detailRoom));
    }
    // The check box, always there and unticked at the start: START TEST also tests UDMA 6, last, even when the disk does not list it or refused it before
    // (an IDE adapter may list less than it takes).
    y += 6;
    if (view.udmaSelected == UDMA_SIX_ROW)
        DrawSelectionBar(rowX, y - 5, rowWidth, 18, t);
    DrawCheckBox(rowX + 10, y, "ALSO TEST UDMA 6 (MAY HANG THE CONSOLE)", view.udmaTestSix, true, AMBER, t);
    y += 18;
    DrawBoxButton(Rect{rowX, y, rowWidth, ROW_H + 4}, "START TEST", view.udmaSelected == UDMA_START_ROW, t);
}

// The box over the UDMA tab while a test runs: the mode, what it is doing and how far.
void DrawUdmaTestBox(const View &view, float t)
{
    Rect panel = RightBox();
    float width = std::min(panel.w - 40, 400.0f);
    Rect box{panel.x + (panel.w - width) / 2, panel.y + 56, width, 112};
    FillRounded(Rect{panel.x, panel.y, panel.w, panel.h}, 10, MakeColour(0x000000, 0.55f), MakeColour(0x000000, 0.55f));
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(box, 10, FadeColour(GREEN, 0.22f * pulse), 14);
    FillRounded(box, 10, MakeColour(0x0B1A0E, 0.97f), MakeColour(0x040A05, 0.97f));
    StrokeRounded(box, 10, 2, FadeColour(GREEN, 0.85f));
    std::string title = "TESTING UDMA " + std::to_string(view.udma.testMode);
    DrawShadowedText(box.x + (box.w - MeasureText(title, 2)) / 2, box.y + 14, 2, PALE_GREEN, title);
    std::string step = view.udma.step;
    DrawText(box.x + (box.w - MeasureText(step, 1)) / 2, box.y + 42, 1, TEXT, ShortenText(step, static_cast<size_t>((box.w - 24) / 8)));
    Rect bar{box.x + 20, box.y + 60, box.w - 40, 10};
    FillRounded(bar, 4, MakeColour(0x14301A), MakeColour(0x0A1A0E));
    StrokeRounded(bar, 4, 1, FadeColour(GREEN, 0.5f));
    if (view.udma.progress >= 0) {
        FillRounded(Rect{bar.x, bar.y, std::max(8.0f, bar.w * std::min(1.0f, view.udma.progress)), bar.h}, 4, LIGHT_GREEN, DARK_GREEN);
    } else {
        float sweep = std::fmod(t * 0.8f, 1.0f) * (bar.w - 60);
        FillRounded(Rect{bar.x + sweep, bar.y, 60, bar.h}, 4, LIGHT_GREEN, DARK_GREEN);
    }
    const char *note = "DON'T TURN THE CONSOLE OFF";
    DrawText(box.x + (box.w - MeasureText(note, 1)) / 2, box.y + 84, 1, AMBER, note);
}

// --- The question and delete boxes (XODK Dash's)

// A warning sign: a rounded triangle in colour with a dark "!", width wide, its top at x, y.
void DrawWarningSign(float x, float y, float width, Colour colour)
{
    float height = width * 0.88f;
    float centre = x + width / 2;
    FillOutline({{centre, y}, {x + width, y + height}, {x, y + height}}, colour, FadeColour(colour, 0.8f));
    FillOutline({{centre, y + 3}, {x + width - 3, y + height - 2}, {x + 3, y + height - 2}}, colour, colour);
    DrawText(centre - 4 * 1.5f, y + height * 0.35f, 1.5f, MakeColour(0x1A0505), "!");
}

// The question before an image is deleted: a framed red box over the list with a warning sign, its name and that it cannot be undone.
void DrawDeleteConfirmation(const View &view, float t)
{
    const boot_data::Image *image = RowImage(view, view.kernelSelected);
    if (image == nullptr)
        return;
    Rect list = RightBox();
    float width = std::min(list.w - 40, 400.0f);
    Rect box{list.x + (list.w - width) / 2, list.y + 56, width, 112};
    FillRounded(Rect{list.x, list.y, list.w, list.h}, 10, MakeColour(0x000000, 0.55f), MakeColour(0x000000, 0.55f));
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(box, 10, FadeColour(RED, 0.22f * pulse), 14);
    FillRounded(box, 10, MakeColour(0x1A0E0B, 0.97f), MakeColour(0x0A0504, 0.97f));
    StrokeRounded(box, 10, 2, FadeColour(RED, 0.85f));
    constexpr float SIGN_WIDTH = 22;
    std::string question = "DELETE THIS KERNEL?";
    float y = box.y + 14;
    float questionX = box.x + (box.w - MeasureText(question, 2) - SIGN_WIDTH - 10) / 2;
    DrawWarningSign(questionX, y - 2, SIGN_WIDTH, RED);
    DrawShadowedText(questionX + SIGN_WIDTH + 10, y, 2, RED, question);
    y += 26;
    std::string detail = ShortenText("OXOS " + UpperCase(image->version) + "  " + image->name,
                                     static_cast<size_t>((box.w - 24) / 8));
    DrawText(box.x + (box.w - MeasureText(detail, 1)) / 2, y, 1, DIM_TEXT, detail);
    y += 14;
    std::string warning = "THIS CANNOT BE UNDONE.";
    DrawText(box.x + (box.w - MeasureText(warning, 1)) / 2, y, 1, RED, warning);
    float buttonsY = box.y + box.h - 30;
    float buttonsWidth = 18 + 6 + MeasureText("YES", 1) + 18 + 18 + 6 + MeasureText("NO", 1);
    float buttonX = DrawHint(box.x + (box.w - buttonsWidth) / 2, "A", "YES", buttonsY);
    DrawHint(buttonX, "B", "NO", buttonsY);
}

// A question over the tab: the question on one line, what follows from it under it in small text (an amber warning under that), A YES and B NO; or a
// notice with A OK.
void DrawQuestion(const View &view, float t)
{
    Rect panel = RightBox();
    float width = std::min(panel.w - 40, 400.0f);
    // A warning takes up to two more lines.
    std::vector<std::string> warning = WrapText(UpperCase(view.questionWarning), static_cast<size_t>((width - 24) / 8));
    if (warning.size() > 2)
        warning.resize(2);
    Rect box{panel.x + (panel.w - width) / 2, panel.y + 56, width, 112 + 11.0f * static_cast<float>(warning.size())};
    FillRounded(Rect{panel.x, panel.y, panel.w, panel.h}, 10, MakeColour(0x000000, 0.55f), MakeColour(0x000000, 0.55f));
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(box, 10, FadeColour(AMBER, 0.22f * pulse), 14);
    FillRounded(box, 10, MakeColour(0x1A140B, 0.97f), MakeColour(0x0A0804, 0.97f));
    StrokeRounded(box, 10, 2, FadeColour(AMBER, 0.85f));
    // Large, smaller when it would not fit on one line (at 480p), shortened only past that.
    std::string question = UpperCase(view.question);
    float scale = std::clamp((box.w - 24) / MeasureText(question, 1), 1.0f, 2.0f);
    question = ShortenText(question, static_cast<size_t>((box.w - 24) / (8 * scale)));
    float y = box.y + 14;
    DrawShadowedText(box.x + (box.w - MeasureText(question, scale)) / 2, y, scale, PALE_GREEN, question);
    float lineY = y + 26;
    if (!view.questionDetail.empty()) {
        std::vector<std::string> lines = WrapText(UpperCase(view.questionDetail), static_cast<size_t>((box.w - 24) / 8));
        for (size_t index = 0; index < lines.size() && index < 2; index++) {
            DrawText(box.x + (box.w - MeasureText(lines[index], 1)) / 2, lineY, 1, DIM_TEXT, lines[index]);
            lineY += 11;
        }
    }
    for (const std::string &line : warning) {
        DrawText(box.x + (box.w - MeasureText(line, 1)) / 2, lineY + 2, 1, AMBER, line);
        lineY += 11;
    }
    float buttonsY = box.y + box.h - 30;
    if (view.questionIsNotice) {
        DrawHint(box.x + (box.w - 18 - 6 - MeasureText("OK", 1)) / 2, "A", "OK", buttonsY);
        return;
    }
    float buttonsWidth = 18 + 6 + MeasureText("YES", 1) + 18 + 18 + 6 + MeasureText("NO", 1);
    float buttonX = DrawHint(box.x + (box.w - buttonsWidth) / 2, "A", "YES", buttonsY);
    DrawHint(buttonX, "B", "NO", buttonsY);
}

// --- The subtitle, the tabs and the legend (XODK Dash's)

const char *TabName(Tab tab)
{
    switch (tab) {
    case Tab::BOOT:
        return "BOOT";
    case Tab::LIVE_UPDATE:
        return "LIVE UPDATE";
    case Tab::SETTINGS:
        return "SETTINGS";
    case Tab::UDMA:
        return "UDMA";
    case Tab::EXTENSIONS:
        return "EXTENSIONS";
    case Tab::FTP:
        return "FTP";
    case Tab::EXIT:
        return "EXIT";
    }
    return "";
}

// The tabs: dark plates edged in green, the selected one lit, sliding to where it is; the triggers that switch them at both ends.
void DrawTabs(const View &view, float t)
{
    Rect box = RightBox();
    // At 480p the six tabs need the whole width: the triggers are only in the legend there.
    bool narrow = state.width <= 700;
    float left = narrow ? box.x : box.x + MeasureText("LT", 1) + 14;
    float right = narrow ? box.x + box.w : box.x + box.w - MeasureText("RT", 1) - 14;
    if (!narrow) {
        DrawPillButton(box.x, TABS_Y + 1, "LT");
        DrawPillButton(right + 6, TABS_Y + 1, "RT");
    }
    const float GAP = narrow ? 3 : 4;
    float names = 0;
    for (int index = 0; index < TAB_COUNT; index++)
        names += MeasureText(TabName(static_cast<Tab>(index)), 1);
    float extra = (right - left - GAP * (TAB_COUNT - 1) - names) / TAB_COUNT;
    std::array<Rect, TAB_COUNT> plates{};
    float x = left;
    for (int index = 0; index < TAB_COUNT; index++) {
        float width = MeasureText(TabName(static_cast<Tab>(index)), 1) + extra;
        plates[static_cast<size_t>(index)] = Rect{x, TABS_Y, width, TABS_H};
        x += width + GAP;
    }
    const Rect &selected = plates[static_cast<size_t>(view.tab)];
    state.tabX = state.tabX < 0 ? selected.x : state.tabX + (selected.x - state.tabX) * 0.3f;
    state.tabWidth = state.tabWidth < 0 ? selected.w : state.tabWidth + (selected.w - state.tabWidth) * 0.3f;
    for (const Rect &plate : plates) {
        FillRounded(plate, 6, MakeColour(0x14301A, 0.9f), MakeColour(0x0A1A0E, 0.9f));
        StrokeRounded(plate, 6, 1, FadeColour(GREEN, 0.45f));
    }
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    Rect lit{state.tabX, TABS_Y, state.tabWidth, TABS_H};
    DrawGlow(lit, 6, FadeColour(GREEN, 0.25f * pulse), 10);
    FillRounded(lit, 6, LIGHT_GREEN, DARK_GREEN);
    FillRounded(Rect{lit.x + 2, lit.y + 2, lit.w - 4, lit.h / 2 - 2}, 5, MakeColour(0xFFFFFF, 0.28f), MakeColour(0xFFFFFF, 0.06f));
    for (int index = 0; index < TAB_COUNT; index++) {
        const char *name = TabName(static_cast<Tab>(index));
        const Rect &plate = plates[static_cast<size_t>(index)];
        // On a whole unit: a name centred at a half one is drawn across two pixel columns and looks bolder than the others.
        float nameX = std::round(plate.x + (plate.w - MeasureText(name, 1)) / 2);
        DrawText(nameX, TABS_Y + 6, 1, index == static_cast<int>(view.tab) ? MakeColour(0x061204) : LIGHT_GREEN, name);
    }
}

// The legend: the triggers switch tabs, what A (and X, Y) do on the tab, BACK reboots; the Boot Manager's version at the right.
void DrawLegend(const View &view)
{
    float x = 30;
    if (!view.question.empty() && view.questionIsNotice) {
        DrawHint(x, "A", "OK");
        return;
    }
    if (!view.question.empty() || view.confirmingDelete) {
        x = DrawHint(x, "A", "YES");
        DrawHint(x, "B", "NO");
        return;
    }
    x = DrawHint(x, "LT RT", "TABS");
    if (view.tab == Tab::BOOT) {
        const boot_data::Image *image = RowImage(view, view.kernelSelected);
        if (!IsDefault(view, view.kernelSelected))
            x = DrawHint(x, "A", "SET AS DEFAULT");
        x = DrawHint(x, "X", "BOOT ONCE");
        if (image && !IsDefault(view, view.kernelSelected))
            x = DrawHint(x, "Y", "DELETE");
    } else if (view.tab == Tab::LIVE_UPDATE) {
        if (view.installing) {
            if (view.update.install == live_update::InstallStage::DOWNLOADING)
                x = DrawHint(x, "B", "CANCEL");
            return;
        }
        const std::vector<live_update::Release> &releases = view.update.releases;
        int selected = view.updateSelected;
        bool listed = view.update.list == live_update::ListStage::LISTED;
        if (listed && selected >= 0 && selected < static_cast<int>(releases.size()) && IsInstallable(releases[static_cast<size_t>(selected)])) {
            const live_update::Release &release = releases[static_cast<size_t>(selected)];
            x = DrawHint(x, "A", IsRunning(view, release) || IsOnDisk(view, release) ? "REINSTALL" : "INSTALL");
        }
        if (view.update.list == live_update::ListStage::LISTED || view.update.list == live_update::ListStage::FAILED)
            x = DrawHint(x, "Y", "REFRESH");
    } else if (view.tab == Tab::FTP) {
        x = DrawHint(x, "A", "LAUNCH");
    } else if (view.tab == Tab::UDMA) {
        if (view.udma.test == udma::TestStage::RUNNING)
            return;
        uint32_t mode = udma::FIRST_MODE + static_cast<uint32_t>(view.udmaSelected);
        if (view.udmaSelected == UDMA_START_ROW)
            x = DrawHint(x, "A", "START TEST");
        else if (view.udmaSelected == UDMA_SIX_ROW)
            x = DrawHint(x, "A", view.udmaTestSix ? "UNTICK" : "TICK");
        else if (view.udma.setting != mode)
            x = DrawHint(x, "A", "ENABLE");
    } else {
        x = DrawHint(x, "A", "SELECT");
    }
    x = DrawHint(x, "BACK", "REBOOT");
    // The Boot Manager's version at the right, under the tabs' box, where the hints leave room for it (not always at 480p).
    std::string version = std::string("BOOT MANAGER ") + UpperCase(OXOS_BOOT_MANAGER_VERSION);
    Rect box = RightBox();
    float versionX = box.x + box.w - MeasureText(version, 1);
    if (versionX > x)
        DrawText(versionX, HINTS_Y + 5, 1, FadeColour(GREEN, 0.6f), version);
}

// --- The EXIT tab: three large buttons in the trainers' START GAME style, the selected one lit with a sweeping shine (XODK Dash's)

const char *ExitActionName(ExitAction action)
{
    switch (action) {
    case ExitAction::REBOOT:
        return "REBOOT";
    case ExitAction::POWER_OFF:
        return "POWER OFF";
    }
    return "";
}

void DrawExitTab(const View &view, float t)
{
    Rect panel = RightBox();
    DrawPanel(panel);
    float buttonWidth = std::min(400.0f, panel.w - 60);
    float x = panel.x + (panel.w - buttonWidth) / 2;
    float buttonHeight = 46;
    float y = PANEL_Y + 26;
    for (int index = 0; index < EXIT_ACTION_COUNT; index++) {
        auto action = static_cast<ExitAction>(index);
        bool selected = index == view.exitSelected;
        Rect button{x, y, buttonWidth, buttonHeight};
        const char *label = ExitActionName(action);
        float labelX = x + (buttonWidth - MeasureText(label, 3)) / 2 + 14;
        float labelY = y + (buttonHeight - 24) / 2;
        if (selected) {
            float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
            DrawGlow(button, 8, FadeColour(GREEN, 0.28f * pulse), 16);
            FillRounded(button, 8, LIGHT_GREEN, DARK_GREEN);
            FillRounded(Rect{x + 2, y + 2, buttonWidth - 4, buttonHeight / 2 - 2}, 7, MakeColour(0xFFFFFF, 0.28f), MakeColour(0xFFFFFF, 0.06f));
            float sweep = std::fmod(t * 0.6f, 1.6f) * buttonWidth;
            canvas::ClipRect clip{static_cast<int>(x), static_cast<int>(y), static_cast<int>(buttonWidth), static_cast<int>(buttonHeight)};
            canvas::SetClip(&clip);
            FillAcross(Rect{x + sweep - 60, y, 60, buttonHeight}, MakeColour(0xFFFFFF, 0), MakeColour(0xFFFFFF, 0.35f), Blend::ADD);
            FillAcross(Rect{x + sweep, y, 60, buttonHeight}, MakeColour(0xFFFFFF, 0.35f), MakeColour(0xFFFFFF, 0), Blend::ADD);
            canvas::SetClip(nullptr);
            FillOutline({{labelX - 30, labelY + 2}, {labelX - 12, labelY + 12}, {labelX - 30, labelY + 22}}, DEEP_GREEN, DEEP_GREEN);
            DrawText(labelX, labelY + 1, 3, MakeColour(0x061204), label);
        } else {
            FillRounded(button, 8, MakeColour(0x14301A), MakeColour(0x0A1A0E));
            StrokeRounded(button, 8, 2, FadeColour(GREEN, 0.7f));
            DrawGlowingText(labelX, labelY + 1, 3, LIGHT_GREEN, FadeColour(GREEN, 0.15f), label);
        }
        y += buttonHeight + 18;
    }
}

// The FTP tab: what the FTP server is, and one button that starts XODK Dash, which has it.
void DrawFtpTab(float t)
{
    Rect panel = RightBox();
    DrawPanel(panel);
    float inner = panel.x + 14;
    float innerWidth = panel.w - 28;
    DrawHeading(inner, PANEL_Y + 4, innerWidth, "FTP");
    const char *lines[] = {"The FTP server is built into XODK Dash.", "Start it to copy kernels, games and files", "to and from this console from your PC."};
    float y = PANEL_Y + 44;
    for (const char *line : lines) {
        DrawText(panel.x + (panel.w - MeasureText(line, 1)) / 2, y, 1, TEXT, line);
        y += 14;
    }
    float buttonWidth = std::min(400.0f, panel.w - 60);
    Rect button{panel.x + (panel.w - buttonWidth) / 2, y + 26, buttonWidth, 46};
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(button, 8, FadeColour(GREEN, 0.28f * pulse), 16);
    FillRounded(button, 8, LIGHT_GREEN, DARK_GREEN);
    FillRounded(Rect{button.x + 2, button.y + 2, button.w - 4, button.h / 2 - 2}, 7, MakeColour(0xFFFFFF, 0.28f), MakeColour(0xFFFFFF, 0.06f));
    const char *label = "LAUNCH XODK DASH";
    float scale = MeasureText(label, 3) <= button.w - 60 ? 3 : 2;
    float labelX = button.x + (button.w - MeasureText(label, scale)) / 2 + 10;
    float labelY = button.y + (button.h - 8 * scale) / 2;
    FillOutline({{labelX - 26, labelY + 1}, {labelX - 10, labelY + 4 * scale}, {labelX - 26, labelY + 8 * scale - 1}}, DEEP_GREEN, DEEP_GREEN);
    DrawText(labelX, labelY, scale, MakeColour(0x061204), label);
}

// A launch or restart: the screen flashes, says what starts, and fades to black.
void DrawStarting(const View &view, float t)
{
    float since = t - state.launchingSince;
    Colour flashTop = FadeColour(PALE_GREEN, std::max(0.0f, 0.6f - since * 3));
    Colour flashBottom = FadeColour(GREEN, std::max(0.0f, 0.4f - since * 2));
    FillDown(Rect{0, 0, state.width, HEIGHT}, flashTop, flashBottom, Blend::ADD);
    float dark = SmoothStep(since / 0.7f);
    FillDown(Rect{0, 0, state.width, HEIGHT}, MakeColour(0, dark), MakeColour(0, dark));
    std::string text = UpperCase(view.message);
    float scale = MeasureText(text, 2) > state.width - 40 ? 1 : 2;
    DrawShadowedText((state.width - MeasureText(text, scale)) / 2, HEIGHT / 2 - 8, scale, FadeColour(LIGHT_GREEN, SmoothStep(since / 0.2f)), text);
}

// The logo drawn at the screen's resolution, so it stays sharp at 720p.
void MakeLogo(int outputHeight)
{
    bool large = outputHeight > static_cast<int>(HEIGHT);
    xodk::graphics::image::Image image;
    xodk::graphics::image::LoadResult loaded = large ? xodk::graphics::image::LoadFromMemory(LOGO_720, sizeof(LOGO_720), &image)
                                                     : xodk::graphics::image::LoadFromMemory(LOGO_480, sizeof(LOGO_480), &image);
    if (loaded != xodk::graphics::image::LoadResult::SUCCESS)
        return;
    state.logo = canvas::CreateTexture(static_cast<int>(image.width), static_cast<int>(image.height), image.pixels.data(), canvas::Filter::LINEAR);
}

// Seconds since the screen opened, counted in milliseconds.
float SecondsOpen()
{
    auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - state.start).count();
    return static_cast<float>(milliseconds) / 1000.0f;
}

} // namespace

// --- The view

bool IsUsable(const SwitchList &list, int row)
{
    if (row < 0 || row >= static_cast<int>(list.rows.size()))
        return false;
    int needs = list.rows[static_cast<size_t>(row)].needs;
    return needs < 0 || needs >= static_cast<int>(list.wanted.size()) || list.wanted[static_cast<size_t>(needs)];
}

bool HasChanges(const SwitchList &list)
{
    for (size_t index = 0; index < list.rows.size() && index < list.wanted.size(); index++) {
        if (list.wanted[index] != list.rows[index].on)
            return true;
    }
    return false;
}

void BuildKernelRows(View &view)
{
    view.kernelRows.clear();
    view.kernelRows.push_back(KernelRow{true, "CONSOLE FLASH", 1, -1});
    view.kernelRows.push_back(KernelRow{false, "", 0, -1});
    std::string folder = "\x01"; // no folder yet
    for (size_t index = 0; index < view.images.size(); index++) {
        const boot_data::Image &image = view.images[index];
        if (image.folder != folder) {
            folder = image.folder;
            std::string label = folder.empty() ? std::string("HDD KERNELS")
                                : UpperCase(folder) == "SERIAL_DEBUG_BIOS" ? std::string("HDD KERNELS (SERIAL)") : "HDD KERNELS (" + UpperCase(folder) + ")";
            view.kernelRows.push_back(KernelRow{true, label, 0, -1});
        }
        // The heading counts its kernels.
        for (size_t back = view.kernelRows.size(); back-- > 0;) {
            if (view.kernelRows[back].heading) {
                view.kernelRows[back].count++;
                break;
            }
        }
        view.kernelRows.push_back(KernelRow{false, "", 0, static_cast<int>(index)});
    }
}

const boot_data::Image *RowImage(const View &view, int row)
{
    if (row < 0 || row >= CountKernelRows(view))
        return nullptr;
    const KernelRow &kernel = view.kernelRows[static_cast<size_t>(row)];
    return kernel.heading || kernel.image < 0 ? nullptr : &view.images[static_cast<size_t>(kernel.image)];
}

int CountKernelRows(const View &view)
{
    return static_cast<int>(view.kernelRows.size());
}

int NextKernelRow(const View &view, int row, int direction)
{
    for (int next = row + direction; next >= 0 && next < CountKernelRows(view); next += direction) {
        if (!view.kernelRows[static_cast<size_t>(next)].heading)
            return next;
    }
    return row;
}

bool IsDefault(const View &view, int row)
{
    if (row < 0 || row >= CountKernelRows(view) || view.kernelRows[static_cast<size_t>(row)].heading)
        return false;
    const boot_data::Image *image = RowImage(view, row);
    return image ? view.kernels.diskEnabled && UpperCase(image->path) == UpperCase(view.kernels.diskFile) : !view.kernels.diskEnabled;
}

bool IsInstallable(const live_update::Release &release)
{
    return !boot_data::IsOlder(boot_data::ParseVersion(release.version), boot_data::ParseVersion(live_update::FIRST_DISK_RELEASE));
}

bool IsOnDisk(const View &view, const live_update::Release &release)
{
    for (const boot_data::Image &image : view.images) {
        if (ReleaseOf(image.version) == release.version)
            return true;
    }
    return false;
}

bool IsRunning(const View &view, const live_update::Release &release)
{
    return ReleaseOf(view.kernels.running) == release.version;
}

bool IsBooted(const View &view, int row)
{
    if (row < 0 || row >= CountKernelRows(view) || view.kernelRows[static_cast<size_t>(row)].heading)
        return false;
    const boot_data::Image *image = RowImage(view, row);
    if (view.kernels.bootedFrom == "disk")
        return image && UpperCase(image->path) == UpperCase(view.kernels.bootedFile);
    return !image && (view.kernels.bootedFrom == "flash" || view.kernels.bootedFrom == "loader");
}

// --- Opening and closing

bool Open()
{
    if (!canvas::Open())
        return false;
    state.open = true;
    state.width = canvas::GetOutputWidth() > 640 ? 854 : 640;
    canvas::SetLogicalSize(static_cast<int>(state.width), static_cast<int>(HEIGHT));
    MakeLogo(canvas::GetOutputHeight());
    MakeSparks();
    state.start = Clock::now();
    return true;
}

void Close()
{
    canvas::DestroyTexture(state.logo);
    state.logo = nullptr;
    canvas::Close();
    state.open = false;
}

bool IsOpen()
{
    return state.open;
}

// --- Drawing

void Draw(const View &view)
{
    if (!IsOpen())
        return;
    float t = SecondsOpen();
    float dt = std::min(0.1f, t - state.lastTime);
    state.lastTime = t;
    if (view.tab != state.lastTab) {
        state.lastTab = view.tab;
        state.tabSince = t;
    }
    if (view.launching && !state.wasLaunching)
        state.launchingSince = t;
    state.wasLaunching = view.launching;
    DrawBackground(t, dt);
    DrawLogo(t);
    DrawTabs(view, t);
    DrawCard(view, t, SmoothStep((t - 0.15f) / 0.45f));
    float slide = SmoothStep((t - state.tabSince) / 0.3f);
    if (view.tab == Tab::BOOT) {
        DrawKernelsTab(view, t, slide);
        if (view.confirmingDelete)
            DrawDeleteConfirmation(view, t);
    } else if (view.tab == Tab::LIVE_UPDATE) {
        DrawLiveUpdateTab(view, t, slide);
        if (view.installing)
            DrawInstallBox(view, t);
    } else if (view.tab == Tab::SETTINGS) {
        DrawSwitchTab(Tab::SETTINGS, view.settings, "SETTINGS", "COULDN'T READ OXOS_SETTINGS.INI", t, slide);
    } else if (view.tab == Tab::UDMA) {
        DrawUdmaTab(view, t, slide);
        if (view.udma.test == udma::TestStage::RUNNING)
            DrawUdmaTestBox(view, t);
    } else if (view.tab == Tab::EXTENSIONS) {
        DrawSwitchTab(Tab::EXTENSIONS, view.extensions, "EXTENSIONS", "NO EXTENSIONS IN OXOS_EXTENSIONS.INI", t, slide);
    } else if (view.tab == Tab::FTP) {
        DrawFtpTab(t);
    } else {
        DrawExitTab(view, t);
    }
    if (!view.question.empty())
        DrawQuestion(view, t);
    DrawLegend(view);
    DrawScanlines();
    if (view.launching)
        DrawStarting(view, t);
    canvas::Present();
}

} // namespace boot_manager::screen
