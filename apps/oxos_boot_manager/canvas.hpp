// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2026 XODK contributors
// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash, MIT) so the OXOS Boot Manager looks and works as XODK Dash does.

// The Boot Manager's drawing: a small 2D layer on the GPU (<xodk/graphics/gpu.hpp>) that draws what the dash drew with SDL's
// renderer, as XODK's NV2A renderer for SDL (src/engines/sdl3/render/sdl_render_nv2a.cpp) draws it, so the screen looks
// the same without SDL's renderer and the GL in the dash: coloured and textured triangles, rectangles, lines as SDL
// draws them under a logical size (a quad per end and the segment between), textures with a colour and alpha
// modulation, SDL's 8 x 8 debug font (its glyphs sampled as SDL's pixel-art scale mode samples them), a clip rectangle,
// a render scale, the logical canvas stretched over the screen, and one frame per vertical blank.
//
// Coordinates are the canvas's, times the render scale (SetScale), as SDL's are; the canvas is stretched over the
// screen as SDL_LOGICAL_PRESENTATION_STRETCH stretches it.

#pragma once

#include <cstdint>

namespace boot_manager::canvas {

struct Point {
    float x;
    float y;
};

struct Rect {
    float x;
    float y;
    float w;
    float h;
};

// A clip rectangle, in the coordinates of the render scale it was set at.
struct ClipRect {
    int x;
    int y;
    int w;
    int h;
};

// Each channel 0 to 1.
struct Colour {
    float r;
    float g;
    float b;
    float a;
};

struct Vertex {
    Point position;
    Colour colour;
    Point textureCoordinate;  // 0 to 1 across the texture
};

enum class Blend : uint8_t {
    NONE,   // replaces what is there
    BLEND,  // over what is there, by alpha
    ADD,    // added to what is there, by alpha
};

// How a texture is sampled where it is drawn larger than it is.
enum class Filter : uint8_t {
    LINEAR,
    PIXEL_ART,  // sharp texel edges, softened within a screen pixel (SDL_SCALEMODE_PIXELART)
};

struct Texture;

// Sets the video mode (1280 x 720 when the console offers it, else 640 x 480) and starts the GPU. False when neither
// mode can be set or the GPU does not start (the reason is on the debug output).
[[nodiscard]] bool Open();

// Waits for the GPU, frees the canvas's memory and stops the GPU, so another title finds it stopped.
void Close();

[[nodiscard]] int GetOutputWidth();
[[nodiscard]] int GetOutputHeight();

// The canvas's size, stretched over the whole screen.
void SetLogicalSize(int width, int height);

// The render scale: what is drawn after it is that many times as large. The clip rectangle set before stays where it
// was set in the coordinates of its own scale (as SDL's does), and is taken at the new scale.
void SetScale(float scale);

// The clip rectangle (nullptr: none), in the coordinates of the current render scale.
void SetClip(const ClipRect *clip);

// The clip rectangle; false when there is none.
[[nodiscard]] bool GetClip(ClipRect *clip);

// Triangles: indexCount indexes into vertices (three a triangle). texture may be nullptr.
void DrawGeometry(const Texture *texture, const Vertex *vertices, int vertexCount, const int *indexes, int indexCount, Blend blend);

void FillRects(const Rect *rects, int count, Colour colour, Blend blend);

void DrawLine(float x1, float y1, float x2, float y2, Colour colour, Blend blend);

// A texture from width x height pixels of 0xAARRGGBB, or nullptr without memory for it.
[[nodiscard]] Texture *CreateTexture(int width, int height, const uint32_t *pixels, Filter filter);
void DestroyTexture(Texture *texture);

// Draws the whole texture into destination, its colour times colour.
void DrawTexture(const Texture *texture, const Rect &destination, Colour colour, Blend blend);

// SDL's debug font: 8 x 8 characters from x, y, in colour, blended.
void DrawDebugText(float x, float y, Colour colour, const char *text);

// Shows what was drawn at the next vertical blank, and starts the next frame.
void Present();

}  // namespace boot_manager::canvas
