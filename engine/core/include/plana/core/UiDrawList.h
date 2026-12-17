#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

// The one 2D draw list of a frame: everything drawn on top of the 3D image. plana::editor (Dear ImGui) and the game
// UI (plana::ui) build it, and the renderer's final overlay pass (Overlay2D.slang) draws it. It is plain data (display
// pixels, packed colors, bindless texture indices) and lives in core so the UI modules never link plana::render.

inline constexpr u32 UiNoTexture = 0xFFFFFFFFu;

struct UiVertex {
    Vec2 Position{0.0f, 0.0f};
    Vec2 Uv{0.0f, 0.0f};
    u32 ColorRgba8 = 0xFFFFFFFFu;
};
static_assert(sizeof(UiVertex) == 20, "UiVertex must be 20 bytes");

enum class UiShapeKind : u32 {
    // Vertex color times the texture: Dear ImGui's output.
    Triangles,
    Rect,
    SdfText,
    // A Rect filled with a video picture: BindlessTextureIndex is the luma (Y) plane, UiVideoPlanes the chroma.
    VideoRect,
};

struct UiVideoPlanes {
    u32 ChromaBlueTextureIndex = UiNoTexture;
    u32 ChromaRedTextureIndex = UiNoTexture;
};

struct UiRect {
    Vec2 Min{0.0f, 0.0f};
    Vec2 Size{0.0f, 0.0f};
    Vec4 CornerRadii{0.0f};
    f32 BorderWidth = 0.0f;
    u32 BorderColorRgba8 = 0;
    Vec2 GradientDirection{0.0f, 0.0f};
    u32 GradientEndColorRgba8 = 0;
    Radians Rotation{};
};

struct UiDrawTransform {
    Vec2 From{0.0f, 0.0f};
    Vec2 To{0.0f, 0.0f};
    Vec2 Scale{1.0f, 1.0f};
    Radians Rotation{};

    [[nodiscard]] Vec2 Apply(Vec2 Point) const noexcept;
};

struct UiScissor {
    i32 X = 0;
    i32 Y = 0;
    u32 Width = 0;
    u32 Height = 0;
};

struct UiDrawCommand {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 VertexOffset = 0;
    UiScissor Scissor{};
    u32 BindlessTextureIndex = UiNoTexture;
    UiShapeKind Kind = UiShapeKind::Triangles;
    UiRect Rect{};
    UiVideoPlanes Video{};
};

struct UiQuad {
    Vec2 Min{0.0f, 0.0f};
    Vec2 Size{0.0f, 0.0f};
    Vec2 UvMin{0.0f, 0.0f};
    Vec2 UvMax{0.0f, 0.0f};
};

struct UiSdfTextDrawOptions {
    std::span<const UiQuad> Quads;
    Vec2 Offset{0.0f, 0.0f};
    u32 ColorRgba8 = 0xFFFFFFFFu;
    u32 BindlessTextureIndex = UiNoTexture;
    UiDrawTransform Transform{};
    std::optional<UiScissor> Scissor;
};

struct UiRectDrawOptions {
    UiRect Rect{};
    u32 FillColorRgba8 = 0xFFFFFFFFu;
    u32 BindlessTextureIndex = UiNoTexture;
    Vec2 UvMin{0.0f, 0.0f};
    Vec2 UvMax{1.0f, 1.0f};
    std::optional<UiScissor> Scissor;
};

struct UiNineSliceDrawOptions {
    Vec2 Min{0.0f, 0.0f};
    Vec2 Size{0.0f, 0.0f};
    Vec4 SliceImagePixels{0.0f};
    Vec2 ImageSizePixels{1.0f, 1.0f};
    f32 Scale = 1.0f;
    u32 ColorRgba8 = 0xFFFFFFFFu;
    u32 BindlessTextureIndex = UiNoTexture;
    UiDrawTransform Transform{};
    std::optional<UiScissor> Scissor;
};

struct UiDrawList {
    u32 DisplayWidth = 0;
    u32 DisplayHeight = 0;
    std::vector<UiVertex> Vertices;
    std::vector<u32> Indices;
    std::vector<UiDrawCommand> Commands;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Vertices.empty() || Indices.empty() || Commands.empty();
    }

    void Clear() noexcept {
        Vertices.clear();
        Indices.clear();
        Commands.clear();
    }

    // Other's commands after this list's, so they draw on top. Both lists must have the same display size.
    void Append(const UiDrawList& Other);
    void AddRect(const UiRectDrawOptions& Options);
    // Options.BindlessTextureIndex is the picture's luma plane.
    void AddVideoRect(const UiRectDrawOptions& Options, UiVideoPlanes Chroma);
    void AddNineSlice(const UiNineSliceDrawOptions& Options);
    void AddSdfText(const UiSdfTextDrawOptions& Options);
};

}  // namespace plana::core
