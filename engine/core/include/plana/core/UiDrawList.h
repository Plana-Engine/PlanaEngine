#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

inline constexpr u32 UiNoTexture = 0xFFFFFFFFu;

// Red in the lowest byte; Color's channels are 0 to 1 on the screen's scale.
[[nodiscard]] u32 PackUiColor(const Vec4& Color) noexcept;

struct UiVertex {
    Vec2 Position{0.0f, 0.0f};
    Vec2 Uv{0.0f, 0.0f};
    u32 ColorRgba8 = 0xFFFFFFFFu;
};
static_assert(sizeof(UiVertex) == 20, "UiVertex must be 20 bytes");

enum class UiShapeKind : u32 {
    Triangles,
    Rect,
    SdfText,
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
    // The share of the rect that shows, as a clock hand sweeps it from Start.
    f32 RadialFraction = 1.0f;
    Radians RadialStart{};
};

struct UiDrawTransform {
    Vec2 Pivot{0.0f, 0.0f};
    Vec2 PivotPosition{0.0f, 0.0f};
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
    f32 TextGrowPixels = 0.0f;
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
    // How far the letters grow on every side; an outline is the grown letters drawn under the plain ones.
    f32 GrowPixels = 0.0f;
    u32 BindlessTextureIndex = UiNoTexture;
    UiDrawTransform Transform{};
    std::optional<UiScissor> Scissor;
    // The share of Quads drawn, from the first.
    f32 VisibleRatio = 1.0f;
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

    void Append(const UiDrawList& Other);
    void AddRect(const UiRectDrawOptions& Options);
    void AddVideoRect(const UiRectDrawOptions& Options, UiVideoPlanes Chroma);
    void AddNineSlice(const UiNineSliceDrawOptions& Options);
    void AddSdfText(const UiSdfTextDrawOptions& Options);
};

}  // namespace plana::core
