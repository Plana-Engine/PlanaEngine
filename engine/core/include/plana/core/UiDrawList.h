#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

// The one 2D draw list of a frame: everything drawn on top of the 3D image. plana::devtools (Dear ImGui) and the game
// UI (plana::ui) build it, and the renderer's final overlay pass (Overlay2D.slang) draws it. It is plain data (display
// pixels, packed colors, bindless texture indices) and lives in core so the UI modules never link plana::render.

// BindlessTextureIndex of a command without a texture (the renderer samples its white texture instead).
inline constexpr u32 UiNoTexture = 0xFFFFFFFFu;

struct UiVertex {
    // Display pixels, origin top-left, +Y down.
    Vec2 Position{0.0f, 0.0f};
    Vec2 Uv{0.0f, 0.0f};
    u32 ColorRgba8 = 0xFFFFFFFFu;
};
static_assert(sizeof(UiVertex) == 20, "UiVertex must be 20 bytes");

// How the overlay shader fills the triangles of one command. A new look (blur, glow, a game shader) is a new kind with
// its own branch in Overlay2D.slang, never a change to what an existing kind draws.
enum class UiShapeKind : u32 {
    // Vertex color times the texture: Dear ImGui's output.
    Triangles,
    // One quad covering UiRect: a rectangle with rounded corners, an inner border and a solid or linear gradient fill,
    // anti-aliased along its signed distance. The fill is the vertex color (or the gradient) times the texture, so a
    // textured Rect is an image.
    Rect,
    // Glyph quads over a one-channel signed distance field (the glyph atlas): the vertex color where the field is
    // above one half, anti-aliased by the field's screen-space slope, so glyphs stay sharp at any size.
    SdfText,
};

// What a Rect command draws, in display pixels.
struct UiRect {
    Vec2 Min{0.0f, 0.0f};
    Vec2 Size{0.0f, 0.0f};
    // Corner radii in pixels: top-left, top-right, bottom-right, bottom-left. The shader clamps each to half the
    // shorter side.
    Vec4 CornerRadii{0.0f};
    // Border drawn inside the rectangle; zero width draws none.
    f32 BorderWidth = 0.0f;
    u32 BorderColorRgba8 = 0;
    // Linear gradient from the fill color on the side GradientDirection points away from to GradientEndColorRgba8 on
    // the side it points to (+X right, +Y down). A zero direction fills with the fill color alone.
    Vec2 GradientDirection{0.0f, 0.0f};
    u32 GradientEndColorRgba8 = 0;
    // Turn about the rectangle's center, clockwise on screen (+Y down).
    Radians Rotation{};
};

// Moves the vertices of a shape drawn where layout put it to where a UI transform shows it:
// Apply(P) = To + Rotate(Scale * (P - From)), From the point it turns and scales about, To where that point ends up.
// The default leaves every point where it is.
struct UiDrawTransform {
    Vec2 From{0.0f, 0.0f};
    Vec2 To{0.0f, 0.0f};
    Vec2 Scale{1.0f, 1.0f};
    // Clockwise on screen (+Y down).
    Radians Rotation{};

    [[nodiscard]] Vec2 Apply(Vec2 Point) const noexcept;
};

// Scissor rectangle in display pixels.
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
    // Read only when Kind is Rect.
    UiRect Rect{};
};

// A textured quad in display pixels.
struct UiQuad {
    Vec2 Min{0.0f, 0.0f};
    Vec2 Size{0.0f, 0.0f};
    Vec2 UvMin{0.0f, 0.0f};
    Vec2 UvMax{0.0f, 0.0f};
};

// Input of UiDrawList::AddSdfText.
struct UiSdfTextDrawOptions {
    // Glyph quads, moved by Offset.
    std::span<const UiQuad> Quads;
    Vec2 Offset{0.0f, 0.0f};
    u32 ColorRgba8 = 0xFFFFFFFFu;
    // The glyph atlas.
    u32 BindlessTextureIndex = UiNoTexture;
    // Applied to every glyph corner after Offset.
    UiDrawTransform Transform{};
    // Clips the glyphs; none clips to the display.
    std::optional<UiScissor> Scissor;
};

// Input of UiDrawList::AddRect.
struct UiRectDrawOptions {
    UiRect Rect{};
    u32 FillColorRgba8 = 0xFFFFFFFFu;
    u32 BindlessTextureIndex = UiNoTexture;
    // Texture coordinates at Rect.Min and at the opposite corner.
    Vec2 UvMin{0.0f, 0.0f};
    Vec2 UvMax{1.0f, 1.0f};
    // Clips the rectangle; none clips to the display.
    std::optional<UiScissor> Scissor;
};

// Input of UiDrawList::AddNineSlice: an image stretched over Rect with its four corners kept at their size, its edges
// stretched along one axis and its middle along both (9-slice).
struct UiNineSliceDrawOptions {
    // Display pixels.
    Vec2 Min{0.0f, 0.0f};
    Vec2 Size{0.0f, 0.0f};
    // How far the corners reach into the image, in image pixels: left, top, right, bottom.
    Vec4 SliceImagePixels{0.0f};
    Vec2 ImageSizePixels{1.0f, 1.0f};
    // Display pixels per image pixel for the corners and edges (the UI scale); corners shrink to fit a smaller Rect.
    f32 Scale = 1.0f;
    u32 ColorRgba8 = 0xFFFFFFFFu;
    u32 BindlessTextureIndex = UiNoTexture;
    // Applied to every vertex.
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

    // Appends one Rect command: a quad of four vertices and six indices covering Options.Rect, turned by its Rotation.
    void AddRect(const UiRectDrawOptions& Options);
    // Appends one Triangles command of nine quads (nothing for an empty Size).
    void AddNineSlice(const UiNineSliceDrawOptions& Options);
    // Appends one SdfText command drawing every quad of Options (nothing when there are none).
    void AddSdfText(const UiSdfTextDrawOptions& Options);
};

}  // namespace plana::core
