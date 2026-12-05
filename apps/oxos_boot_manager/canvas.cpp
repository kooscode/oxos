// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2025 Ryan Wendland
// SPDX-FileCopyrightText: 2026 XODK contributors
// Copied from XODK Dash (github.com/kooscode/xodk, sdk/tools/xodk_dash, MIT) so the OXOS Boot Manager looks and works as XODK Dash does.

// The Boot Manager's drawing on the GPU (canvas.hpp). It draws each call at once the way XODK's NV2A renderer for SDL
// (src/engines/sdl3/render/sdl_render_nv2a.cpp, whose state, combiner set-up, vertex arena, pixel-art sampling and
// present this follows) draws SDL's queued commands, and turns the Boot Manager's calls into vertices the way SDL's renderer
// (third_party/SDL/src/render/SDL_render.c) does before it queues them: positions times the render and logical
// scales, colours rounded to bytes, rectangles as quads, lines as a quad at each end and the segment between, text as
// one quad a character from an atlas of SDL's debug font. So the screen looks as it did when the dash drew with SDL.

#include "canvas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>
#include <vector>
#include <xodk.hpp>

namespace boot_manager::canvas {

namespace {

using namespace xodk::graphics;

#include "debug_font.inc"

// The vertex arena grows in blocks of this size, and keeps at most this many spare blocks for reuse.
constexpr size_t VERTEX_BLOCK_BYTES = 128 * 1024;
constexpr size_t MAXIMUM_SPARE_VERTEX_BLOCKS = 8;
// A block of methods is ended (and the GPU started on it) past this many words.
constexpr ptrdiff_t BLOCK_KICK_WORDS = 80;
// The most vertical blanks Present waits for a free back buffer, and for the new one to be on screen.
constexpr int MAXIMUM_FLIP_WAIT = 3;
// How long the CPU waits for the GPU to finish with memory before it writes it anyway.
constexpr uint32_t FENCE_WAIT_MILLISECONDS = 2000;
// The vertex cache invalidation methods.
constexpr uint32_t INVALIDATE_VERTEX_CACHE_FILE = 0x00001710;
constexpr uint32_t INVALIDATE_VERTEX_FILE = 0x00001714;
// The most vertices one draw takes (indices stay below gpu::VERTEX_INDEX_LIMIT, as the real NV2A requires).
constexpr int DRAW_PART_VERTICES = 65532;
// Two colour buffers and no depth buffer: the dash draws no depth, and a frame a vertical blank needs no third buffer.
constexpr int FRAMEBUFFERS = 2;
// The texels the GPU is given: 128-byte aligned, rows a multiple of 64 bytes, as the real NV2A requires (xemu does not check).
constexpr size_t TEXTURE_ALIGNMENT = 128;
constexpr int PITCH_ALIGNMENT = 64;

// The debug font's atlas as SDL lays it out: 14 glyphs a row, each with a pixel of space around it.
constexpr int GLYPH_SIZE = 8;
constexpr int GLYPHS_PER_ROW = 14;

// Pixel art (SDL_SCALEMODE_PIXELART): stage 0 reads a correction table, stage 1 samples the texture at its coordinate
// plus the correction (sdl_render_nv2a.cpp explains it).
constexpr int PIXEL_ART_TABLE_SIZE = 64;
constexpr size_t PIXEL_ART_TABLES = 8;
constexpr float PIXEL_ART_CORRECTION_BIAS = 0.5f;
constexpr float PIXEL_ART_STEPS_PER_OCTAVE = 8.0f;

constexpr gpu::StateOwner STATE_OWNER{"XODK Dash canvas"};

struct GpuBlock {
    uint8_t *memory = nullptr;
    uint32_t physicalAddress = 0;
    size_t bytes = 0;
    uint32_t fence = 0;
};

struct ColorVertex {
    float position[2];
    uint32_t color;
};

struct TexturedVertex {
    float position[2];
    uint32_t color;
    float textureCoordinates[2];
};

enum class VertexLayout : uint8_t {
    UNKNOWN,
    COLOR,
    TEXTURED,
    TEXTURED_TWO_STAGES,
};

enum class Shading : uint8_t {
    COLOR,
    TEXTURED,
    PIXEL_ART,
};

struct PixelArtTable {
    GpuBlock texels;
    int keyX = 0;
    int keyY = 0;
    uint32_t lastUse = 0;
};

}  // namespace

// A linear A8R8G8B8 texture; texture coordinates are in texels.
struct Texture {
    int width = 0;
    int height = 0;
    int pitch = 0;
    Filter filter = Filter::LINEAR;
    GpuBlock texels;
};

namespace {

struct State {
    bool open = false;
    int outputWidth = 0;
    int outputHeight = 0;
    float logicalScaleX = 1.0f;
    float logicalScaleY = 1.0f;
    float renderScale = 1.0f;
    // The clip rectangle as set, and in pixels.
    bool clipEnabled = false;
    ClipRect clip{};
    ClipRect pixelClip{};
    bool scissorEmpty = false;
    // What the engine was last sent.
    std::optional<Shading> shading;
    std::optional<Blend> blend;
    VertexLayout vertexLayout = VertexLayout::UNKNOWN;
    uint32_t vertexBase = 0;
    std::array<const Texture *, 2> activeTextures{};
    const PixelArtTable *activePixelArtTable = nullptr;
    std::array<PixelArtTable, PIXEL_ART_TABLES> pixelArtTables{};
    uint32_t pixelArtUses = 0;
    // The vertex arena: the block being filled, blocks filled this frame, and spare blocks for later frames.
    GpuBlock vertexBlock;
    size_t vertexBlockUsed = 0;
    std::vector<GpuBlock> retiredVertexBlocks;
    std::vector<GpuBlock> spareVertexBlocks;
    // The textures drawn with this frame, which take its fence.
    std::vector<GpuBlock *> frameBlocks;
    Texture *fontAtlas = nullptr;
};

State state;
// The block of methods being written: it stays open from draw to draw (ended every BLOCK_KICK_WORDS, so the GPU starts
// on it) until the frame is presented.
gpu::PushBuffer push(nullptr);
uint32_t *blockStart = nullptr;
bool pushOpen = false;

// --- GPU memory

GpuBlock AllocateBlock(size_t bytes, size_t alignment)
{
    GpuBlock block;
    block.memory = static_cast<uint8_t *>(gpu::AllocateMemory(bytes, alignment));
    if (block.memory == nullptr)
        return block;
    block.physicalAddress = gpu::PhysicalAddressOf(block.memory);
    block.bytes = bytes;
    return block;
}

void FreeBlock(GpuBlock *block)
{
    if (block->memory == nullptr)
        return;
    if (block->fence != 0)
        gpu::FreeMemoryAfter(block->memory, block->fence);
    else
        gpu::FreeMemory(block->memory);
    *block = GpuBlock{};
}

void UseInFrame(GpuBlock *block)
{
    if (std::find(state.frameBlocks.begin(), state.frameBlocks.end(), block) == state.frameBlocks.end())
        state.frameBlocks.push_back(block);
}

// A block for at least bytes of vertices: a spare one the GPU is done with, or a new one.
bool TakeVertexBlock(size_t bytes)
{
    if (bytes <= VERTEX_BLOCK_BYTES) {
        auto passed = std::find_if(state.spareVertexBlocks.begin(), state.spareVertexBlocks.end(), [](const GpuBlock &block) {
            return gpu::HasPassed(block.fence);
        });
        if (passed != state.spareVertexBlocks.end()) {
            state.vertexBlock = *passed;
            state.spareVertexBlocks.erase(passed);
            return true;
        }
    }
    GpuBlock block = AllocateBlock(std::max(bytes, VERTEX_BLOCK_BYTES), 64);
    if (block.memory == nullptr && !state.spareVertexBlocks.empty() && bytes <= VERTEX_BLOCK_BYTES) {
        block = state.spareVertexBlocks.front();
        state.spareVertexBlocks.erase(state.spareVertexBlocks.begin());
        if (block.fence != 0)
            static_cast<void>(gpu::WaitForFence(block.fence, FENCE_WAIT_MILLISECONDS));
    }
    if (block.memory == nullptr)
        return false;
    state.vertexBlock = block;
    return true;
}

// Room for count records of recordBytes, aligned to recordBytes from the block's start; *address is the first record's
// physical address.
void *AllocateVertices(size_t count, size_t recordBytes, uint32_t *address)
{
    size_t bytes = count * recordBytes;
    size_t remainder = state.vertexBlockUsed % recordBytes;
    size_t aligned = state.vertexBlockUsed + (remainder != 0 ? recordBytes - remainder : 0);
    if (state.vertexBlock.memory == nullptr || aligned + bytes > state.vertexBlock.bytes) {
        if (state.vertexBlock.memory != nullptr)
            state.retiredVertexBlocks.push_back(state.vertexBlock);
        state.vertexBlock = GpuBlock{};
        state.vertexBlockUsed = 0;
        if (!TakeVertexBlock(bytes))
            return nullptr;
        aligned = 0;
    }
    *address = state.vertexBlock.physicalAddress + static_cast<uint32_t>(aligned);
    state.vertexBlockUsed = aligned + bytes;
    return state.vertexBlock.memory + aligned;
}

// One fence after the frame's methods covers its vertex blocks and the textures it drew with.
void FenceFrame()
{
    uint32_t fence = gpu::InsertFence();
    for (GpuBlock *used : state.frameBlocks)
        used->fence = fence;
    state.frameBlocks.clear();
    state.vertexBlock.fence = fence;
    for (GpuBlock &block : state.retiredVertexBlocks) {
        block.fence = fence;
        if (block.bytes == VERTEX_BLOCK_BYTES && state.spareVertexBlocks.size() < MAXIMUM_SPARE_VERTEX_BLOCKS)
            state.spareVertexBlocks.push_back(block);
        else
            FreeBlock(&block);
    }
    state.retiredVertexBlocks.clear();
}

void FreeVertexArena()
{
    FreeBlock(&state.vertexBlock);
    for (GpuBlock &block : state.retiredVertexBlocks)
        FreeBlock(&block);
    for (GpuBlock &block : state.spareVertexBlocks)
        FreeBlock(&block);
    state.retiredVertexBlocks.clear();
    state.spareVertexBlocks.clear();
}

// --- The push buffer

void BeginMethods()
{
    push = gpu::BeginPush();
    blockStart = push.Cursor();
}

void EndMethods()
{
    gpu::EndPush(push);
}

// Ends the block and starts another once it holds BLOCK_KICK_WORDS, so the GPU starts on it.
void KickIfLong()
{
    if (push.Cursor() - blockStart <= BLOCK_KICK_WORDS)
        return;
    EndMethods();
    BeginMethods();
}

// Ends the open block, before anything else writes methods (a fence, a frame's end).
void ClosePush()
{
    if (!pushOpen)
        return;
    EndMethods();
    pushOpen = false;
}

// --- Scissor

// The scissor rectangle; the window clip's maximum is inclusive.
void PushScissor(int x, int y, int width, int height)
{
    push.Method(NV097_SET_WINDOW_CLIP_TYPE, 0)
        .Method(NV097_SET_WINDOW_CLIP_HORIZONTAL, (static_cast<uint32_t>(x + width - 1) << 16) | static_cast<uint32_t>(x))
        .Method(NV097_SET_WINDOW_CLIP_VERTICAL, (static_cast<uint32_t>(y + height - 1) << 16) | static_cast<uint32_t>(y));
}

// The screen cut by the clip rectangle. The hardware has no empty scissor, so draws are skipped while it is empty.
void PushCurrentScissor()
{
    ClipRect rectangle{0, 0, state.outputWidth, state.outputHeight};
    if (state.clipEnabled) {
        int left = std::max(0, state.pixelClip.x);
        int top = std::max(0, state.pixelClip.y);
        int right = std::min(state.outputWidth, state.pixelClip.x + state.pixelClip.w);
        int bottom = std::min(state.outputHeight, state.pixelClip.y + state.pixelClip.h);
        rectangle = ClipRect{left, top, std::max(0, right - left), std::max(0, bottom - top)};
        if (state.pixelClip.w <= 0 || state.pixelClip.h <= 0)
            rectangle = ClipRect{0, 0, 0, 0};
    }
    state.scissorEmpty = rectangle.w <= 0 || rectangle.h <= 0;
    if (!state.scissorEmpty)
        PushScissor(rectangle.x, rectangle.y, rectangle.w, rectangle.h);
}

// The clip rectangle in pixels, as SDL's UpdatePixelClipRect takes it.
void UpdatePixelClip()
{
    float scaleX = state.renderScale * state.logicalScaleX;
    float scaleY = state.renderScale * state.logicalScaleY;
    state.pixelClip.x = static_cast<int>(std::floor(static_cast<float>(state.clip.x) * scaleX));
    state.pixelClip.y = static_cast<int>(std::floor(static_cast<float>(state.clip.y) * scaleY));
    state.pixelClip.w = static_cast<int>(std::ceil(static_cast<float>(state.clip.w) * scaleX));
    state.pixelClip.h = static_cast<int>(std::ceil(static_cast<float>(state.clip.h) * scaleY));
}

// --- Blending, combiners and colours

void SetBlend(Blend blend)
{
    if (state.blend == blend)
        return;
    state.blend = blend;
    push.SetBlendEnabled(blend != Blend::NONE)
        .SetColorMask(gpu::COLOR_MASK_RED | gpu::COLOR_MASK_GREEN | gpu::COLOR_MASK_BLUE | gpu::COLOR_MASK_ALPHA);
    if (blend == Blend::BLEND) {
        push.SetBlendSourceFactor(gpu::BlendFactor::SOURCE_ALPHA)
            .SetBlendDestinationFactor(gpu::BlendFactor::ONE_MINUS_SOURCE_ALPHA)
            .SetBlendEquation(gpu::BlendEquation::ADD);
    } else if (blend == Blend::ADD) {
        push.SetBlendSourceFactor(gpu::BlendFactor::SOURCE_ALPHA).SetBlendDestinationFactor(gpu::BlendFactor::ONE).SetBlendEquation(gpu::BlendEquation::ADD);
    }
}

// One register combiner stage (set by SetShading) writing spare 0, and the final combiner passing it out, unshifted.
void InitializeCombiners()
{
    push.Method(NV097_SET_SHADER_OTHER_STAGE_INPUT, 0)
        .Method(NV097_SET_COMBINER_ALPHA_OCW,
                gpu::Field(NV097_SET_COMBINER_ALPHA_OCW_AB_DST, 0x4) | gpu::Field(NV097_SET_COMBINER_ALPHA_OCW_OP, NV097_SET_COMBINER_ALPHA_OCW_OP_NOSHIFT))
        .Method(NV097_SET_COMBINER_CONTROL,
                gpu::Field(NV097_SET_COMBINER_CONTROL_FACTOR0, NV097_SET_COMBINER_CONTROL_FACTOR0_SAME_FACTOR_ALL)
                    | gpu::Field(NV097_SET_COMBINER_CONTROL_FACTOR1, NV097_SET_COMBINER_CONTROL_FACTOR1_SAME_FACTOR_ALL)
                    | gpu::Field(NV097_SET_COMBINER_CONTROL_ITERATION_COUNT, 1))
        .Method(NV097_SET_COMBINER_SPECULAR_FOG_CW0, gpu::Field(NV097_SET_COMBINER_SPECULAR_FOG_CW0_D_SOURCE, 0x4))
        .Method(NV097_SET_COMBINER_SPECULAR_FOG_CW1,
                gpu::Field(NV097_SET_COMBINER_SPECULAR_FOG_CW1_G_SOURCE, 0x4) | gpu::Field(NV097_SET_COMBINER_SPECULAR_FOG_CW1_G_ALPHA, 1))
        .Method(NV097_SET_COMBINER_COLOR_OCW,
                gpu::Field(NV097_SET_COMBINER_COLOR_OCW_AB_DST, 0x4) | gpu::Field(NV097_SET_COMBINER_COLOR_OCW_OP, NV097_SET_COMBINER_COLOR_OCW_OP_NOSHIFT));
}

// The texture shader stages and the combiner stage: the diffuse colour alone, times texture 0, or times texture 1
// sampled through stage 0's pixel-art correction.
void SetShading(Shading shading)
{
    if (state.shading == shading)
        return;
    if (state.shading != Shading::COLOR && state.shading != Shading::TEXTURED) {
        push.SetTextureControl0(1, false, 0, 0).SetTextureMatrixEnabled(0, false).SetTextureMatrixEnabled(1, false);
        state.activeTextures.fill(nullptr);
        state.activePixelArtTable = nullptr;
    }
    if (shading == Shading::PIXEL_ART)
        state.activeTextures[0] = nullptr;
    state.shading = shading;
    bool textured = shading != Shading::COLOR;
    uint32_t sourceA = shading == Shading::PIXEL_ART ? 0x9 : (textured ? 0x8 : 0x4);
    uint32_t sourceB = textured ? 0x4 : 0x0;
    uint32_t mapB = textured ? 0x6 : 0x1;
    uint32_t stageProgram = 0;
    if (textured)
        stageProgram = gpu::Field(NV097_SET_SHADER_STAGE_PROGRAM_STAGE0, NV097_SET_SHADER_STAGE_PROGRAM_STAGE0_2D_PROJECTIVE);
    if (shading == Shading::PIXEL_ART)
        stageProgram |= gpu::Field(NV097_SET_SHADER_STAGE_PROGRAM_STAGE1, NV097_SET_SHADER_STAGE_PROGRAM_STAGE1_BUMPENVMAP);
    push.Method(NV097_SET_SHADER_STAGE_PROGRAM, stageProgram)
        .Method(NV097_SET_COMBINER_COLOR_ICW,
                gpu::Field(NV097_SET_COMBINER_COLOR_ICW_A_SOURCE, sourceA) | gpu::Field(NV097_SET_COMBINER_COLOR_ICW_A_MAP, 0x6)
                    | gpu::Field(NV097_SET_COMBINER_COLOR_ICW_B_SOURCE, sourceB) | gpu::Field(NV097_SET_COMBINER_COLOR_ICW_B_MAP, mapB))
        .Method(NV097_SET_COMBINER_ALPHA_ICW,
                gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_A_SOURCE, sourceA) | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_A_ALPHA, 1)
                    | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_A_MAP, 0x6) | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_B_SOURCE, sourceB)
                    | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_B_ALPHA, 1) | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_B_MAP, mapB)
                    | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_C_ALPHA, 1) | gpu::Field(NV097_SET_COMBINER_ALPHA_ICW_D_ALPHA, 1));
}

uint32_t ColorChannel(float value)
{
    return static_cast<uint32_t>(static_cast<int>(std::clamp(value, 0.0f, 255.0f) + 0.5f));
}

// A colour as the RGBA bytes the vertex arrays take (red in the lowest byte).
uint32_t PackColor(const Colour &colour)
{
    return ColorChannel(colour.r * 255.0f) | (ColorChannel(colour.g * 255.0f) << 8) | (ColorChannel(colour.b * 255.0f) << 16)
           | (ColorChannel(colour.a * 255.0f) << 24);
}

// --- The state

// The fixed-function state the canvas draws with: identity matrices, texture generation off, no depth, stencil, alpha
// test, fog, lighting or culling, only texture stage 0, filled polygons, and the vertex arrays cleared.
void SetInitialState()
{
    constexpr float IDENTITY[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    BeginMethods();
    InitializeCombiners();
    state.shading.reset();
    SetShading(Shading::COLOR);
    push.SetBlendEnabled(false)
        .SetDepthTestEnabled(false)
        .SetDepthMask(false)
        .SetDepthFunction(gpu::CompareFunction::LESS_OR_EQUAL)
        .SetStencilTestEnabled(false)
        .SetAlphaTestEnabled(false)
        .SetFogEnabled(false)
        .SetSkinMode(gpu::SkinMode::OFF)
        .SetNormalizationEnabled(false)
        .SetLightingEnabled(false)
        .SetSpecularEnabled(false)
        .SetCullFaceEnabled(false)
        .SetFrontPolygonMode(gpu::PolygonMode::FILL)
        .SetBackPolygonMode(gpu::PolygonMode::FILL)
        .SetColorMask(NV097_SET_COLOR_MASK_BLUE_WRITE_ENABLE | NV097_SET_COLOR_MASK_GREEN_WRITE_ENABLE | NV097_SET_COLOR_MASK_RED_WRITE_ENABLE
                      | NV097_SET_COLOR_MASK_ALPHA_WRITE_ENABLE)
        .Method(NV097_SET_LOGIC_OP_ENABLE, 0)
        .Method(NV097_SET_POINT_PARAMS_ENABLE, 0)
        .Method(NV097_SET_POINT_SMOOTH_ENABLE, 0)
        .Method(NV097_SET_LINE_SMOOTH_ENABLE, 0)
        .Method(NV097_SET_POLY_SMOOTH_ENABLE, 0)
        .Method(NV097_SET_POLY_OFFSET_FILL_ENABLE, 0)
        .SetClearRectangleVertical(0, gpu::GetFramebufferHeight())
        .SetClearRectangleHorizontal(0, gpu::GetFramebufferWidth());
    EndMethods();
    for (uint32_t stage = 0; stage < gpu::TEXTURE_STAGES; stage++) {
        BeginMethods();
        for (gpu::TextureCoordinate coordinate : {gpu::TextureCoordinate::S, gpu::TextureCoordinate::T, gpu::TextureCoordinate::R, gpu::TextureCoordinate::Q})
            push.SetTextureGeneration(stage, coordinate, gpu::TextureGeneration::DISABLE);
        push.SetTextureMatrixEnabled(stage, false).SetTextureMatrix(stage, IDENTITY);
        if (stage != 0)
            push.SetTextureControl0(stage, false, 0, 0);
        EndMethods();
    }
    for (uint32_t weight = 0; weight < gpu::MODEL_VIEW_MATRICES; weight++) {
        BeginMethods();
        push.SetModelViewMatrix(weight, IDENTITY).SetInverseModelViewMatrix(weight, IDENTITY);
        EndMethods();
    }
    constexpr uint32_t VERTEX_ATTRIBUTES = 16;
    BeginMethods();
    for (uint32_t attribute = 0; attribute < VERTEX_ATTRIBUTES; attribute++) {
        push.SetVertexArrayFormat(static_cast<gpu::VertexAttribute>(attribute), gpu::VertexFormat::FLOAT, 0, 0)
            .SetVertexArrayOffset(static_cast<gpu::VertexAttribute>(attribute), 0);
    }
    push.SetTransformMode(gpu::TransformMode::FIXED, gpu::TransformRange::PRIVATE)
        .SetProjectionMatrix(IDENTITY)
        .SetCompositeMatrix(IDENTITY)
        .SetViewportOffset(0.0f, 0.0f, 0.0f, 0.0f)
        .SetViewportScale(1.0f, 1.0f, 1.0f, 1.0f);
    EndMethods();
}

// Everything sent again: the fixed-function state, the back buffer as the target, the whole screen as the viewport and
// the scissor of the clip rectangle.
void SendAllState()
{
    SetInitialState();
    state.activeTextures.fill(nullptr);
    state.activePixelArtTable = nullptr;
    state.vertexLayout = VertexLayout::UNKNOWN;
    state.vertexBase = 0;
    state.blend.reset();
    BeginMethods();
    push.Method(NV097_WAIT_FOR_IDLE, 0);
    EndMethods();
    if (!gpu::SetRenderTarget(gpu::GetBackBufferTarget()))
        xodk::debug::output::Print("XODK Dash: the GPU cannot draw into the back buffer\n");
    BeginMethods();
    push.SetViewportOffset(0.0f, 0.0f, 0.0f, 0.0f);
    PushCurrentScissor();
    EndMethods();
}

// Opens the block of methods for a draw, sending all state first when another client used the engine since.
void BeginDraw()
{
    if (pushOpen)
        return;
    if (gpu::ClaimState(STATE_OWNER))
        SendAllState();
    BeginMethods();
    pushOpen = true;
}

// --- Vertices and draws

// Points the vertex arrays at count records of layout from address, and returns the first record's index.
int BindVertices(VertexLayout layout, uint32_t address, int count, uint32_t stride)
{
    using gpu::VertexAttribute;
    using gpu::VertexFormat;
    bool textured = layout == VertexLayout::TEXTURED || layout == VertexLayout::TEXTURED_TWO_STAGES;
    bool twoStages = layout == VertexLayout::TEXTURED_TWO_STAGES;
    if (state.vertexLayout != layout) {
        push.SetVertexArrayFormat(VertexAttribute::POSITION, VertexFormat::FLOAT, 2, stride)
            .SetVertexArrayFormat(VertexAttribute::DIFFUSE, VertexFormat::UNSIGNED_BYTE_OGL, 4, stride)
            .SetVertexArrayFormat(VertexAttribute::TEXTURE0, VertexFormat::FLOAT, textured ? 2 : 0, textured ? stride : 0)
            .SetVertexArrayFormat(VertexAttribute::TEXTURE1, VertexFormat::FLOAT, twoStages ? 2 : 0, twoStages ? stride : 0);
        state.vertexLayout = layout;
        state.vertexBase = 0;
    }
    uint32_t base = state.vertexBase;
    bool reachable = base != 0 && address >= base && (address - base) % stride == 0 && (address - base) / stride + static_cast<uint32_t>(count) <= 65535u;
    if (!reachable) {
        base = address;
        push.SetVertexArrayOffset(VertexAttribute::POSITION, base).SetVertexArrayOffset(VertexAttribute::DIFFUSE, base + offsetof(ColorVertex, color));
        if (textured)
            push.SetVertexArrayOffset(VertexAttribute::TEXTURE0, base + offsetof(TexturedVertex, textureCoordinates));
        if (twoStages)
            push.SetVertexArrayOffset(VertexAttribute::TEXTURE1, base + offsetof(TexturedVertex, textureCoordinates));
        state.vertexBase = base;
    }
    // Both vertex caches are dropped before every draw: entries left from before a base move were reused for new
    // geometry on hardware.
    push.Method(INVALIDATE_VERTEX_CACHE_FILE, 0).Method(INVALIDATE_VERTEX_FILE, 0);
    return static_cast<int>((address - base) / stride);
}

// Draws count vertices from start: up to 32 DRAW_ARRAYS batches per method (255 vertices for triangles, 256 otherwise).
void DrawVertexArrays(gpu::Primitive primitive, int start, int count)
{
    const int batchVertices = primitive == gpu::Primitive::TRIANGLES ? 255 : 256;
    push.Begin(primitive);
    while (count > 0) {
        if (push.Cursor() - blockStart > BLOCK_KICK_WORDS) {
            EndMethods();
            BeginMethods();
        }
        int batches = std::min((count + batchVertices - 1) / batchVertices, 32);
        push.Header(gpu::SameMethod(NV097_DRAW_ARRAYS), static_cast<uint32_t>(batches));
        for (int batch = 0; batch < batches; batch++) {
            int vertices = std::min(count, batchVertices);
            push.Word(gpu::Field(NV097_DRAW_ARRAYS_COUNT, vertices - 1) | gpu::Field(NV097_DRAW_ARRAYS_START_INDEX, start));
            start += vertices;
            count -= vertices;
        }
    }
    push.End();
}

// Binds texture to stage with filter, clamped at its edges.
void BindTexture(uint32_t stage, const Texture *texture, gpu::TextureFilter filter)
{
    if (state.activeTextures[stage] == texture)
        return;
    push.SetTextureOffset(stage, texture->texels.physicalAddress)
        .SetTextureFormat(stage, 2, false, gpu::BorderSource::COLOR, 2, gpu::TextureFormat::A8R8G8B8, 1, 0, 0, 0)
        .SetTextureControl0(stage, true, 0, 0)
        .SetTexturePitch(stage, static_cast<uint32_t>(texture->pitch))
        .SetTextureImageRectangle(stage, static_cast<uint32_t>(texture->width), static_cast<uint32_t>(texture->height))
        .SetTextureFilter(stage, 0, gpu::ConvolutionKernel::GAUSSIAN_3, filter, filter, false, false, false, false)
        .SetTextureAddress(stage, gpu::TextureAddress::CLAMP_TO_EDGE, false, gpu::TextureAddress::CLAMP_TO_EDGE, false,
                           gpu::TextureAddress::CLAMP_TO_EDGE, false, false);
    state.activeTextures[stage] = texture;
}

float PixelArtCorrection(float phase, float box)
{
    float ramp = std::clamp((phase - (1.0f - box)) / box, 0.0f, 1.0f);
    float smoothRamp = ramp * ramp * (3.0f - 2.0f * ramp);
    return 0.5f + smoothRamp - phase - 0.5f * box;
}

float PixelArtBox(int key)
{
    return std::exp2(static_cast<float>(key) / PIXEL_ART_STEPS_PER_OCTAVE);
}

// The pixel-art table's key for a pixel size: its log2 in steps, at most 0 (a pixel of a texel or more).
int PixelArtKey(float box)
{
    constexpr int SMALLEST = -6 * static_cast<int>(PIXEL_ART_STEPS_PER_OCTAVE);
    if (box >= 1.0f)
        return 0;
    return std::max(SMALLEST, static_cast<int>(std::lround(std::log2(std::max(box, 1e-5f)) * PIXEL_ART_STEPS_PER_OCTAVE)));
}

// The table for pixel sizes keyX and keyY: one made before, or the least recently used one made again.
PixelArtTable *PixelArtTableFor(int keyX, int keyY)
{
    state.pixelArtUses++;
    PixelArtTable *oldest = &state.pixelArtTables[0];
    for (PixelArtTable &table : state.pixelArtTables) {
        if (table.texels.memory != nullptr && table.keyX == keyX && table.keyY == keyY) {
            table.lastUse = state.pixelArtUses;
            return &table;
        }
        if (table.lastUse < oldest->lastUse)
            oldest = &table;
    }
    GpuBlock texels = AllocateBlock(PIXEL_ART_TABLE_SIZE * PIXEL_ART_TABLE_SIZE * sizeof(uint32_t), TEXTURE_ALIGNMENT);
    if (texels.memory == nullptr)
        return nullptr;
    std::array<uint32_t, PIXEL_ART_TABLE_SIZE> correctionX{};
    std::array<uint32_t, PIXEL_ART_TABLE_SIZE> correctionY{};
    for (size_t index = 0; index < PIXEL_ART_TABLE_SIZE; index++) {
        float phase = (static_cast<float>(index) + 0.5f) / PIXEL_ART_TABLE_SIZE;
        auto encode = [phase](float box) {
            float correction = PixelArtCorrection(phase, box) + PIXEL_ART_CORRECTION_BIAS;
            return static_cast<uint32_t>(std::lround(std::clamp(correction, 0.0f, 1.0f) * 127.0f));
        };
        correctionX[index] = encode(PixelArtBox(keyX));
        correctionY[index] = encode(PixelArtBox(keyY));
    }
    std::vector<uint32_t> linear(PIXEL_ART_TABLE_SIZE * PIXEL_ART_TABLE_SIZE);
    for (size_t y = 0; y < PIXEL_ART_TABLE_SIZE; y++) {
        for (size_t x = 0; x < PIXEL_ART_TABLE_SIZE; x++)
            linear[y * PIXEL_ART_TABLE_SIZE + x] = (correctionY[y] << 8) | correctionX[x];
    }
    gpu::SwizzleRectangle(reinterpret_cast<const uint8_t *>(linear.data()), PIXEL_ART_TABLE_SIZE, PIXEL_ART_TABLE_SIZE, texels.memory,
                          PIXEL_ART_TABLE_SIZE * sizeof(uint32_t), sizeof(uint32_t));
    FreeBlock(&oldest->texels);
    if (state.activePixelArtTable == oldest)
        state.activePixelArtTable = nullptr;
    oldest->texels = texels;
    oldest->keyX = keyX;
    oldest->keyY = keyY;
    oldest->lastUse = state.pixelArtUses;
    return oldest;
}

// The size of a screen pixel in texels along each axis, from the draw's first triangle.
void PixelSizeInTexels(const TexturedVertex *corners, float *boxX, float *boxY)
{
    *boxX = 1.0f;
    *boxY = 1.0f;
    float x1 = corners[1].position[0] - corners[0].position[0];
    float y1 = corners[1].position[1] - corners[0].position[1];
    float x2 = corners[2].position[0] - corners[0].position[0];
    float y2 = corners[2].position[1] - corners[0].position[1];
    float determinant = x1 * y2 - x2 * y1;
    if (std::fabs(determinant) < 1e-6f)
        return;
    auto pixelWidth = [corners, x1, y1, x2, y2, determinant](size_t axis) {
        float first = corners[1].textureCoordinates[axis] - corners[0].textureCoordinates[axis];
        float second = corners[2].textureCoordinates[axis] - corners[0].textureCoordinates[axis];
        float alongX = (first * y2 - second * y1) / determinant;
        float alongY = (x1 * second - x2 * first) / determinant;
        return std::fabs(alongX) + std::fabs(alongY);
    };
    *boxX = pixelWidth(0);
    *boxY = pixelWidth(1);
}

// Stage 0 set to the pixel-art table for the draw's pixel size and stage 1 to texture; false when the draw does not
// magnify (plain linear filtering is then what SDL draws) or no table could be made.
bool BindPixelArt(const Texture *texture, const TexturedVertex *corners)
{
    float boxX;
    float boxY;
    PixelSizeInTexels(corners, &boxX, &boxY);
    int keyX = PixelArtKey(boxX);
    int keyY = PixelArtKey(boxY);
    if (keyX == 0 && keyY == 0)
        return false;
    PixelArtTable *table = PixelArtTableFor(keyX, keyY);
    if (table == nullptr)
        return false;
    SetShading(Shading::PIXEL_ART);
    UseInFrame(&table->texels);
    if (state.activePixelArtTable != table) {
        constexpr uint32_t LOG2_SIZE = 6;
        static_assert(1 << LOG2_SIZE == PIXEL_ART_TABLE_SIZE);
        push.SetTextureOffset(0, table->texels.physicalAddress)
            .SetTextureFormat(0, 2, false, gpu::BorderSource::COLOR, 2, gpu::TextureFormat::A8R8G8B8_SWIZZLED, 1, LOG2_SIZE, LOG2_SIZE, 0)
            .SetTextureControl0(0, true, 0, 0)
            .SetTextureFilter(0, 0, gpu::ConvolutionKernel::GAUSSIAN_3, gpu::TextureFilter::LINEAR, gpu::TextureFilter::LINEAR, false, true, true, false)
            .SetTextureAddress(0, gpu::TextureAddress::WRAP, false, gpu::TextureAddress::WRAP, false, gpu::TextureAddress::WRAP, false, false);
        state.activePixelArtTable = table;
    }
    // Linear textures take texel coordinates: one table period per texel, and the correction in texels.
    const float tableMatrix[16] = {1.0f, 0.0f, 0.0f, -0.5f * PixelArtBox(keyX), 0.0f, 1.0f, 0.0f, -0.5f * PixelArtBox(keyY),
                                   0.0f, 0.0f, 1.0f, 0.0f,                       0.0f, 0.0f, 0.0f, 1.0f};
    const float textureMatrix[16] = {1.0f, 0.0f, 0.0f, -PIXEL_ART_CORRECTION_BIAS, 0.0f, 1.0f, 0.0f, -PIXEL_ART_CORRECTION_BIAS,
                                     0.0f, 0.0f, 1.0f, 0.0f,                       0.0f, 0.0f, 0.0f, 1.0f};
    const float bump[4] = {1.0f, 0.0f, 1.0f, 0.0f};
    push.SetTextureMatrixEnabled(0, true)
        .SetTextureMatrix(0, tableMatrix)
        .SetTextureMatrixEnabled(1, true)
        .SetTextureMatrix(1, textureMatrix)
        .SetBumpMatrix(1, bump);
    BindTexture(1, texture, gpu::TextureFilter::LINEAR);
    return true;
}

// Whether indexes hold quads from position on: 0, 1, 2, 0, 2, 3 for every four vertices.
bool IsQuadAt(const int *indexes, int position, int vertex)
{
    static constexpr int QUAD[6] = {0, 1, 2, 0, 2, 3};
    for (int corner = 0; corner < 6; corner++) {
        if (indexes[position + corner] != vertex + QUAD[corner])
            return false;
    }
    return true;
}

// Writes the geometry into the arena as SDL's renderer queues it (positions times scaleX and scaleY, colours as bytes,
// texture coordinates in texels; quad batches as hardware quads), then draws it. colourStride 0: one colour for all.
void QueueAndDraw(const Texture *texture, const float *positions, int positionStride, const Colour *colours, int colourStride,
                  const float *textureCoordinates, int coordinateStride, int vertexCount, const int *indexes, int indexCount, float scaleX,
                  float scaleY, Blend blend)
{
    if (vertexCount < 3 || state.scissorEmpty)
        return;
    bool quads = indexes != nullptr && (vertexCount & 3) == 0 && indexCount == (vertexCount / 4) * 6;
    for (int vertex = 0, index = 0; quads && vertex < vertexCount; vertex += 4, index += 6) {
        if (!IsQuadAt(indexes, index, vertex))
            quads = false;
    }
    bool indexed = indexes != nullptr && !quads;
    int count = quads ? vertexCount : (indexes != nullptr ? indexCount : vertexCount);
    size_t recordBytes = texture != nullptr ? sizeof(TexturedVertex) : sizeof(ColorVertex);
    uint32_t address = 0;
    auto *records = static_cast<uint8_t *>(AllocateVertices(static_cast<size_t>(count), recordBytes, &address));
    if (records == nullptr)
        return;
    const Colour *lastColour = colours;
    uint32_t packed = PackColor(*colours);
    for (int index = 0; index < count; index++) {
        int vertex = indexed ? indexes[index] : index;
        auto *position = reinterpret_cast<const float *>(reinterpret_cast<const char *>(positions) + vertex * positionStride);
        if (colourStride != 0) {
            auto *colour = reinterpret_cast<const Colour *>(reinterpret_cast<const char *>(colours) + vertex * colourStride);
            if (std::memcmp(colour, lastColour, sizeof(Colour)) != 0) {
                lastColour = colour;
                packed = PackColor(*colour);
            }
        }
        if (texture == nullptr) {
            auto *out = reinterpret_cast<ColorVertex *>(records) + index;
            out->position[0] = position[0] * scaleX;
            out->position[1] = position[1] * scaleY;
            out->color = packed;
            continue;
        }
        auto *coordinates = reinterpret_cast<const float *>(reinterpret_cast<const char *>(textureCoordinates) + vertex * coordinateStride);
        auto *out = reinterpret_cast<TexturedVertex *>(records) + index;
        out->position[0] = position[0] * scaleX;
        out->position[1] = position[1] * scaleY;
        out->color = packed;
        out->textureCoordinates[0] = coordinates[0] * static_cast<float>(texture->width);
        out->textureCoordinates[1] = coordinates[1] * static_cast<float>(texture->height);
    }

    BeginDraw();
    gpu::Primitive primitive = quads ? gpu::Primitive::QUADS : gpu::Primitive::TRIANGLES;
    VertexLayout layout = VertexLayout::COLOR;
    if (texture == nullptr) {
        SetShading(Shading::COLOR);
    } else {
        UseInFrame(const_cast<GpuBlock *>(&texture->texels));
        if (texture->filter == Filter::PIXEL_ART && BindPixelArt(texture, reinterpret_cast<const TexturedVertex *>(records))) {
            layout = VertexLayout::TEXTURED_TWO_STAGES;
        } else {
            SetShading(Shading::TEXTURED);
            BindTexture(0, texture, gpu::TextureFilter::LINEAR);
            layout = VertexLayout::TEXTURED;
        }
    }
    SetBlend(blend);
    uint32_t stride = layout == VertexLayout::COLOR ? sizeof(ColorVertex) : sizeof(TexturedVertex);
    for (int done = 0; done < count; done += DRAW_PART_VERTICES) {
        int part = std::min(count - done, DRAW_PART_VERTICES);
        int start = BindVertices(layout, address + static_cast<uint32_t>(done) * stride, part, stride);
        DrawVertexArrays(primitive, start, part);
    }
    KickIfLong();
}

// --- Textures

Texture *MakeTexture(int width, int height, const uint32_t *pixels, Filter filter)
{
    auto *texture = new Texture{};
    texture->width = width;
    texture->height = height;
    texture->filter = filter;
    texture->pitch = (width * 4 + PITCH_ALIGNMENT - 1) & ~(PITCH_ALIGNMENT - 1);
    texture->texels = AllocateBlock(static_cast<size_t>(texture->pitch) * static_cast<size_t>(height), TEXTURE_ALIGNMENT);
    if (texture->texels.memory == nullptr) {
        delete texture;
        return nullptr;
    }
    for (int row = 0; row < height; row++)
        std::memcpy(texture->texels.memory + row * texture->pitch, pixels + row * width, static_cast<size_t>(width) * 4);
    return texture;
}

// SDL's debug font atlas: each glyph white where it is set, with a pixel of space around it.
Texture *MakeFontAtlas()
{
    constexpr int ROWS = DEBUG_FONT_GLYPHS / GLYPHS_PER_ROW + 1;
    constexpr int WIDTH = (GLYPH_SIZE + 2) * GLYPHS_PER_ROW;
    constexpr int HEIGHT = ROWS * (GLYPH_SIZE + 2);
    std::vector<uint32_t> pixels(WIDTH * HEIGHT, 0);
    for (int glyph = 0; glyph < DEBUG_FONT_GLYPHS; glyph++) {
        int left = (glyph % GLYPHS_PER_ROW) * (GLYPH_SIZE + 2) + 1;
        int top = (glyph / GLYPHS_PER_ROW) * (GLYPH_SIZE + 2) + 1;
        for (int y = 0; y < GLYPH_SIZE; y++) {
            for (int x = 0; x < GLYPH_SIZE; x++) {
                if ((DEBUG_FONT[glyph * 8 + y] & (1 << x)) != 0)
                    pixels[static_cast<size_t>((top + y) * WIDTH + left + x)] = 0xFFFFFFFF;
            }
        }
    }
    return MakeTexture(WIDTH, HEIGHT, pixels.data(), Filter::PIXEL_ART);
}

// The next character of UTF-8 text (as SDL_StepUTF8 reads it; a malformed sequence is U+FFFD), and moves text past it.
uint32_t StepUTF8(const char **text)
{
    auto *bytes = reinterpret_cast<const unsigned char *>(*text);
    uint32_t first = bytes[0];
    if (first < 0x80) {
        *text += first != 0 ? 1 : 0;
        return first;
    }
    int length = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : first >= 0xC0 ? 2 : 0;
    if (length == 0) {
        *text += 1;
        return 0xFFFD;
    }
    uint32_t character = first & (0x7F >> length);
    for (int index = 1; index < length; index++) {
        if ((bytes[index] & 0xC0) != 0x80) {
            *text += index;
            return 0xFFFD;
        }
        character = (character << 6) | (bytes[index] & 0x3F);
    }
    *text += length;
    return character;
}

// Draws the region source of texture into destination, as SDL_RenderTexture does.
void DrawTextureRegion(const Texture *texture, const Rect &source, const Rect &destination, Colour colour, Blend blend)
{
    float width = static_cast<float>(texture->width);
    float height = static_cast<float>(texture->height);
    float minimumU = source.x / width;
    float minimumV = source.y / height;
    float maximumU = (source.x + source.w) / width;
    float maximumV = (source.y + source.h) / height;
    float minimumX = destination.x;
    float minimumY = destination.y;
    float maximumX = destination.x + destination.w;
    float maximumY = destination.y + destination.h;
    const float positions[8] = {minimumX, minimumY, maximumX, minimumY, maximumX, maximumY, minimumX, maximumY};
    const float coordinates[8] = {minimumU, minimumV, maximumU, minimumV, maximumU, maximumV, minimumU, maximumV};
    static constexpr int INDEXES[6] = {0, 1, 2, 0, 2, 3};
    QueueAndDraw(texture, positions, 2 * sizeof(float), &colour, 0, coordinates, 2 * sizeof(float), 4, INDEXES, 6, state.renderScale * state.logicalScaleX,
                 state.renderScale * state.logicalScaleY, blend);
}

}  // namespace

// --- Opening and closing

bool Open()
{
    if (state.open)
        return true;
    int width = 640;
    int height = 480;
    video::ModeListPosition position;
    video::VideoMode mode;
    while (video::NextMode(position, 32, video::DEFAULT_REFRESH_HZ, &mode)) {
        if (mode.width == 1280 && mode.height == 720) {
            width = 1280;
            height = 720;
        }
    }
    if (!video::SetMode(width, height, 32, video::DEFAULT_REFRESH_HZ)) {
        width = 640;
        height = 480;
        if (!video::SetMode(width, height, 32, video::DEFAULT_REFRESH_HZ)) {
            xodk::debug::output::Print("XODK Dash: no video mode\n");
            return false;
        }
    }
    gpu::SetColorFormat(NV097_SET_SURFACE_FORMAT_COLOR_LE_A8R8G8B8);
    static_cast<void>(gpu::SetFramebufferCount(FRAMEBUFFERS));
    static_cast<void>(gpu::SetDepthBufferEnabled(false));
    gpu::InitializeResult started = gpu::Acquire();
    if (started != gpu::InitializeResult::SUCCESS) {
        xodk::debug::output::Print("XODK Dash: the GPU did not start: %s\n", gpu::DescribeInitializeResult(started));
        return false;
    }
    video::SetOutputEnabled(true);
    gpu::ShowFrontBuffer();
    state = State{};
    state.open = true;
    state.outputWidth = static_cast<int>(gpu::GetFramebufferWidth());
    state.outputHeight = static_cast<int>(gpu::GetFramebufferHeight());
    static_cast<void>(gpu::ClaimState(STATE_OWNER));
    SendAllState();
    state.fontAtlas = MakeFontAtlas();
    return true;
}

void Close()
{
    if (!state.open)
        return;
    ClosePush();
    static_cast<void>(gpu::WaitForFence(gpu::InsertFence(), FENCE_WAIT_MILLISECONDS));
    DestroyTexture(state.fontAtlas);
    FreeVertexArena();
    for (PixelArtTable &table : state.pixelArtTables)
        FreeBlock(&table.texels);
    gpu::InvalidateState();
    gpu::Release();
    state = State{};
}

int GetOutputWidth()
{
    return state.outputWidth;
}

int GetOutputHeight()
{
    return state.outputHeight;
}

void SetLogicalSize(int width, int height)
{
    state.logicalScaleX = static_cast<float>(state.outputWidth) / static_cast<float>(width);
    state.logicalScaleY = static_cast<float>(state.outputHeight) / static_cast<float>(height);
    UpdatePixelClip();
}

void SetScale(float scale)
{
    state.renderScale = scale;
    UpdatePixelClip();
    if (!state.clipEnabled)
        return;
    BeginDraw();
    PushCurrentScissor();
}

void SetClip(const ClipRect *clip)
{
    state.clipEnabled = clip != nullptr;
    if (clip != nullptr)
        state.clip = *clip;
    UpdatePixelClip();
    BeginDraw();
    PushCurrentScissor();
}

bool GetClip(ClipRect *clip)
{
    if (!state.clipEnabled)
        return false;
    *clip = state.clip;
    return true;
}

// --- Drawing

void DrawGeometry(const Texture *texture, const Vertex *vertices, int vertexCount, const int *indexes, int indexCount, Blend blend)
{
    QueueAndDraw(texture, &vertices->position.x, sizeof(Vertex), &vertices->colour, sizeof(Vertex), &vertices->textureCoordinate.x, sizeof(Vertex),
                 vertexCount, indexes, indexCount, state.renderScale * state.logicalScaleX, state.renderScale * state.logicalScaleY, blend);
}

void FillRects(const Rect *rects, int count, Colour colour, Blend blend)
{
    float scaleX = state.renderScale * state.logicalScaleX;
    float scaleY = state.renderScale * state.logicalScaleY;
    std::vector<float> positions;
    std::vector<int> indexes;
    positions.reserve(static_cast<size_t>(count) * 8);
    indexes.reserve(static_cast<size_t>(count) * 6);
    for (int index = 0; index < count; index++) {
        // As SDL_RenderFillRects: the rectangle scaled first, then its corners.
        float x = rects[index].x * scaleX;
        float y = rects[index].y * scaleY;
        float w = rects[index].w * scaleX;
        float h = rects[index].h * scaleY;
        positions.insert(positions.end(), {x, y, x + w, y, x + w, y + h, x, y + h});
        int first = index * 4;
        indexes.insert(indexes.end(), {first, first + 1, first + 2, first, first + 2, first + 3});
    }
    QueueAndDraw(nullptr, positions.data(), 2 * sizeof(float), &colour, 0, nullptr, 0, count * 4, indexes.data(), count * 6, 1.0f, 1.0f, blend);
}

void DrawLine(float x1, float y1, float x2, float y2, Colour colour, Blend blend)
{
    // As SDL_RenderLines with a logical size: a pixel-sized quad at each end, scaled, and the segment between them.
    float scaleX = state.renderScale * state.logicalScaleX;
    float scaleY = state.renderScale * state.logicalScaleY;
    Point p{x1 * scaleX, y1 * scaleY};
    Point q{x2 * scaleX, y2 * scaleY};
    const float positions[16] = {p.x, p.y, p.x + scaleX, p.y, p.x + scaleX, p.y + scaleY, p.x, p.y + scaleY,
                                 q.x, q.y, q.x + scaleX, q.y, q.x + scaleX, q.y + scaleY, q.x, q.y + scaleY};
    // SDL's order: the first point's quad, the second's, then the segment.
    std::vector<int> indexes = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7};
    auto triangle = [&indexes](int first, int second, int third) {
        indexes.insert(indexes.end(), {first, second, third});
    };
    if (p.y == q.y) {
        if (p.x < q.x) {
            triangle(1, 4, 7);
            triangle(1, 7, 2);
        } else {
            triangle(5, 0, 3);
            triangle(5, 3, 6);
        }
    } else if (p.x == q.x) {
        if (p.y < q.y) {
            triangle(2, 5, 4);
            triangle(2, 4, 3);
        } else {
            triangle(6, 1, 0);
            triangle(6, 0, 7);
        }
    } else if (p.y < q.y) {
        if (p.x < q.x) {
            triangle(1, 5, 4);
            triangle(1, 4, 2);
            triangle(2, 4, 7);
            triangle(2, 7, 3);
        } else {
            triangle(4, 0, 5);
            triangle(5, 0, 3);
            triangle(5, 3, 6);
            triangle(6, 3, 2);
        }
    } else if (p.x < q.x) {
        triangle(0, 4, 7);
        triangle(0, 7, 1);
        triangle(1, 7, 6);
        triangle(1, 6, 2);
    } else {
        triangle(6, 5, 1);
        triangle(6, 1, 0);
        triangle(7, 6, 0);
        triangle(7, 0, 3);
    }
    QueueAndDraw(nullptr, positions, 2 * sizeof(float), &colour, 0, nullptr, 0, 8, indexes.data(), static_cast<int>(indexes.size()), 1.0f, 1.0f,
                 blend);
}

Texture *CreateTexture(int width, int height, const uint32_t *pixels, Filter filter)
{
    return MakeTexture(width, height, pixels, filter);
}

void DestroyTexture(Texture *texture)
{
    if (texture == nullptr)
        return;
    FreeBlock(&texture->texels);
    delete texture;
}

void DrawTexture(const Texture *texture, const Rect &destination, Colour colour, Blend blend)
{
    DrawTextureRegion(texture, Rect{0, 0, static_cast<float>(texture->width), static_cast<float>(texture->height)}, destination, colour, blend);
}

void DrawDebugText(float x, float y, Colour colour, const char *text)
{
    if (state.fontAtlas == nullptr)
        return;
    // SDL_RenderDebugText: the draw colour as bytes (truncated), the atlas modulated by them.
    auto byte = [](float value) {
        return static_cast<float>(static_cast<uint8_t>(value * 255.0f)) / 255.0f;
    };
    Colour modulation{byte(colour.r), byte(colour.g), byte(colour.b), byte(colour.a)};
    float cursor = x;
    for (uint32_t character = StepUTF8(&text); character != 0; character = StepUTF8(&text)) {
        uint32_t glyph = character;
        bool blank = glyph <= 32 || (glyph >= 127 && glyph <= 160);
        if (!blank) {
            if (glyph >= DEBUG_FONT_GLYPHS)
                glyph = DEBUG_FONT_GLYPHS - 1;
            else if (glyph < 127)
                glyph -= 33;
            else
                glyph -= 67;
            float sourceX = static_cast<float>((glyph % GLYPHS_PER_ROW) * (GLYPH_SIZE + 2) + 1);
            float sourceY = static_cast<float>((glyph / GLYPHS_PER_ROW) * (GLYPH_SIZE + 2) + 1);
            DrawTextureRegion(state.fontAtlas, Rect{sourceX, sourceY, GLYPH_SIZE, GLYPH_SIZE}, Rect{cursor, y, GLYPH_SIZE, GLYPH_SIZE}, modulation,
                              Blend::BLEND);
        }
        cursor += GLYPH_SIZE;
    }
}

// --- Presenting

void Present()
{
    if (!state.open)
        return;
    ClosePush();
    FenceFrame();
    auto sameBuffer = [](const uint32_t *first, const uint32_t *second) {
        return (reinterpret_cast<uintptr_t>(first) & 0x03FFFFFF) == (reinterpret_cast<uintptr_t>(second) & 0x03FFFFFF);
    };
    auto waitWhile = [](auto condition) {
        for (int wait = 0; wait < MAXIMUM_FLIP_WAIT && condition(); wait++)
            gpu::WaitForVerticalBlank();
    };
    uint32_t *presented = gpu::GetBackBuffer();
    waitWhile([] {
        return !gpu::FinishFrame();
    });
    waitWhile([sameBuffer] {
        return gpu::GetFramebufferCount() > 1 && sameBuffer(gpu::GetFrontBuffer(), gpu::GetBackBuffer());
    });
    waitWhile([sameBuffer, presented] {
        return !sameBuffer(gpu::GetFrontBuffer(), presented);
    });
    // FinishFrame targeted the next back buffer: the viewport and scissor are sent again.
    BeginDraw();
    push.SetViewportOffset(0.0f, 0.0f, 0.0f, 0.0f);
    PushCurrentScissor();
}

}  // namespace boot_manager::canvas
