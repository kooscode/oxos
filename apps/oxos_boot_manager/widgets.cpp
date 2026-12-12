// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors

// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash/screen.cpp, MIT) so OXOS's apps look and work as XODK Dash does: its drawing
// helpers as they are, and its question box and its box for work under way with what they say as parameters (widgets.hpp).

#include "widgets.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <random>

namespace boot_manager::widgets {

namespace {

float canvasWidth = 640;  // the canvas: 640 or 854 (Start)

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


}  // namespace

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
                 Blend blend)
{
    DrawTriangles({{{rect.x, rect.y}, topLeft, {}}, {{rect.x + rect.w, rect.y}, topRight, {}}, {{rect.x + rect.w, rect.y + rect.h}, bottomRight, {}},
                   {{rect.x, rect.y + rect.h}, bottomLeft, {}}},
                  {0, 1, 2, 0, 2, 3}, blend);
}

void FillDown(const Rect &rect, Colour top, Colour bottom, Blend blend)
{
    FillCorners(rect, top, top, bottom, bottom, blend);
}

void FillAcross(const Rect &rect, Colour left, Colour right, Blend blend)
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
void FillOutline(const std::vector<Point> &points, Colour top, Colour bottom, Blend blend)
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

void FillRounded(const Rect &rect, float radius, Colour top, Colour bottom, Blend blend)
{
    FillOutline(MakeRoundedOutline(rect, radius), top, bottom, blend);
}

void StrokeRounded(const Rect &rect, float radius, float width, Colour colour, Blend blend)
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

void FillCircle(float centreX, float centreY, float radius, Colour colour, Blend blend)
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

// --- Buttons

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
float DrawHint(float x, const char *button, const std::string &label, float y)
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

// --- The background and the scanlines

void Start(float width)
{
    canvasWidth = width;
    for (Spark &spark : sparks)
        spark = Spark{RandomFraction() * canvasWidth, RandomFraction() * CANVAS_HEIGHT, 8 + RandomFraction() * 22, 1 + RandomFraction() * 1.6f,
                      RandomFraction() * 6.28f};
}

// A dark green gradient, a perspective grid sliding towards the viewer, and rising sparks.
void DrawBackground(float t, float dt)
{
    FillDown(Rect{0, 0, canvasWidth, CANVAS_HEIGHT}, MakeColour(0x010402), MakeColour(0x061A0B), Blend::NONE);
    constexpr float HORIZON = 250;
    float vanishX = canvasWidth / 2;
    for (int line = -14; line <= 14; line++)
        canvas::DrawLine(vanishX + static_cast<float>(line) * 6.0f, HORIZON, vanishX + static_cast<float>(line) * 70.0f, CANVAS_HEIGHT,
                         FadeColour(GREEN, 0.07f), Blend::ADD);
    float slide = std::fmod(t * 0.35f, 1.0f);
    for (int line = 0; line < 14; line++) {
        float depth = (static_cast<float>(line) + slide) / 14.0f;
        float y = HORIZON + (CANVAS_HEIGHT - HORIZON) * depth * depth;
        canvas::DrawLine(0, y, canvasWidth, y, FadeColour(GREEN, 0.10f * depth), Blend::ADD);
    }
    FillDown(Rect{0, HORIZON - 30, canvasWidth, 60}, MakeColour(0x8BE31F, 0), MakeColour(0x8BE31F, 0.05f), Blend::ADD);
    for (Spark &spark : sparks) {
        spark.y -= spark.speed * dt;
        if (spark.y < -4) {
            spark.y = CANVAS_HEIGHT + 4;
            spark.x = RandomFraction() * canvasWidth;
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
        for (int y = 0; y < static_cast<int>(CANVAS_HEIGHT); y += 3)
            lines.push_back(Rect{0, static_cast<float>(y), canvasWidth, 1});
    }
    canvas::FillRects(lines.data(), static_cast<int>(lines.size()), Colour{0, 0, 0, 0.18f}, Blend::BLEND);
    FillAcross(Rect{0, 0, 60, CANVAS_HEIGHT}, MakeColour(0, 0.55f), MakeColour(0, 0));
    FillAcross(Rect{canvasWidth - 60, 0, 60, CANVAS_HEIGHT}, MakeColour(0, 0), MakeColour(0, 0.55f));
}

// --- The boxes over a screen (XODK Dash's question box, and its box for work under way)

void DrawDialog(const Rect &area, float top, const Dialog &dialog, float t)
{
    float width = std::min(area.w - 40, 400.0f);
    // A warning takes up to two more lines.
    std::vector<std::string> warning = WrapText(UpperCase(dialog.warning), static_cast<size_t>((width - 24) / 8));
    if (warning.size() > 2)
        warning.resize(2);
    Rect box{area.x + (area.w - width) / 2, area.y + top, width, 112 + 11.0f * static_cast<float>(warning.size())};
    FillRounded(area, 10, MakeColour(0x000000, 0.55f), MakeColour(0x000000, 0.55f));
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(box, 10, FadeColour(AMBER, 0.22f * pulse), 14);
    FillRounded(box, 10, MakeColour(0x1A140B, 0.97f), MakeColour(0x0A0804, 0.97f));
    StrokeRounded(box, 10, 2, FadeColour(AMBER, 0.85f));
    // Large, smaller when it would not fit on one line (at 480p), shortened only past that. The count of characters that fit is rounded to the nearest:
    // at a scale chosen to fit the heading exactly, the division comes out a hair under its length, and cut off it lost its last three characters.
    std::string heading = UpperCase(dialog.heading);
    float scale = std::clamp((box.w - 24) / MeasureText(heading, 1), 1.0f, 2.0f);
    heading = ShortenText(heading, static_cast<size_t>((box.w - 24) / (8 * scale) + 0.5f));
    float y = box.y + 14;
    DrawShadowedText(box.x + (box.w - MeasureText(heading, scale)) / 2, y, scale, PALE_GREEN, heading);
    float lineY = y + 26;
    if (!dialog.detail.empty()) {
        std::vector<std::string> lines = WrapText(UpperCase(dialog.detail), static_cast<size_t>((box.w - 24) / 8));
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
    if (dialog.buttons == DialogButtons::OK) {
        DrawHint(box.x + (box.w - 18 - 6 - MeasureText("OK", 1)) / 2, "A", "OK", buttonsY);
        return;
    }
    float buttonsWidth = 18 + 6 + MeasureText("YES", 1) + 18 + 18 + 6 + MeasureText("NO", 1);
    float buttonX = DrawHint(box.x + (box.w - buttonsWidth) / 2, "A", "YES", buttonsY);
    DrawHint(buttonX, "B", "NO", buttonsY);
}

void DrawProgressBox(const Rect &area, float top, const std::string &title, const std::string &step, float progress, const char *note, Colour noteColour,
                     float t)
{
    float width = std::min(area.w - 40, 400.0f);
    Rect box{area.x + (area.w - width) / 2, area.y + top, width, 112};
    FillRounded(area, 10, MakeColour(0x000000, 0.55f), MakeColour(0x000000, 0.55f));
    float pulse = 0.7f + 0.3f * std::sin(t * 3.2f);
    DrawGlow(box, 10, FadeColour(GREEN, 0.22f * pulse), 14);
    FillRounded(box, 10, MakeColour(0x0B1A0E, 0.97f), MakeColour(0x040A05, 0.97f));
    StrokeRounded(box, 10, 2, FadeColour(GREEN, 0.85f));
    float scale = std::clamp((box.w - 24) / MeasureText(title, 1), 1.0f, 2.0f);
    DrawShadowedText(box.x + (box.w - MeasureText(title, scale)) / 2, box.y + 14, scale, PALE_GREEN, title);
    DrawText(box.x + (box.w - MeasureText(step, 1)) / 2, box.y + 42, 1, TEXT, ShortenText(step, static_cast<size_t>((box.w - 24) / 8)));
    Rect bar{box.x + 20, box.y + 60, box.w - 40, 10};
    FillRounded(bar, 4, MakeColour(0x14301A), MakeColour(0x0A1A0E));
    StrokeRounded(bar, 4, 1, FadeColour(GREEN, 0.5f));
    if (progress >= 0) {
        FillRounded(Rect{bar.x, bar.y, std::max(8.0f, bar.w * std::min(1.0f, progress)), bar.h}, 4, LIGHT_GREEN, DARK_GREEN);
    } else {
        float sweep = std::fmod(t * 0.8f, 1.0f) * (bar.w - 60);
        FillRounded(Rect{bar.x + sweep, bar.y, 60, bar.h}, 4, LIGHT_GREEN, DARK_GREEN);
    }
    DrawText(box.x + (box.w - MeasureText(note, 1)) / 2, box.y + 84, 1, noteColour, note);
}

}  // namespace boot_manager::widgets
