#include "plana/core/UiDrawList.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace plana::core {

namespace {

class VertexPlacer {
public:
    explicit VertexPlacer(const UiDrawTransform& InTransform)
        : Transform(InTransform)
        , Cos(std::cos(InTransform.Rotation.Value))
        , Sin(std::sin(InTransform.Rotation.Value))
        , Identity(
              InTransform.Rotation.Value == 0.0f && InTransform.Scale == Vec2{1.0f, 1.0f} &&
              InTransform.Pivot == InTransform.PivotPosition
          ) {}

    [[nodiscard]] Vec2 Apply(Vec2 Point) const noexcept {
        if (Identity) {
            return Point;
        }
        const Vec2 Scaled = Transform.Scale * (Point - Transform.Pivot);
        return Transform.PivotPosition + Vec2{(Scaled.x * Cos) - (Scaled.y * Sin), (Scaled.x * Sin) + (Scaled.y * Cos)};
    }

private:
    UiDrawTransform Transform;
    f32 Cos;
    f32 Sin;
    bool Identity;
};

}  // namespace

u32 PackUiColor(const Vec4& Color) noexcept {
    const auto Channel = [](f32 Value, u32 Shift) {
        return static_cast<u32>(std::lround(std::clamp(Value, 0.0f, 1.0f) * 255.0f)) << Shift;
    };
    return Channel(Color.r, 0u) | Channel(Color.g, 8u) | Channel(Color.b, 16u) | Channel(Color.a, 24u);
}

Vec2 UiDrawTransform::Apply(Vec2 Point) const noexcept {
    return VertexPlacer(*this).Apply(Point);
}

void UiDrawList::Append(const UiDrawList& Other) {
    const auto FirstIndex = static_cast<u32>(Indices.size());
    const auto FirstVertex = static_cast<i32>(Vertices.size());
    Vertices.insert(Vertices.end(), Other.Vertices.begin(), Other.Vertices.end());
    Indices.insert(Indices.end(), Other.Indices.begin(), Other.Indices.end());
    for (UiDrawCommand Command : Other.Commands) {
        Command.FirstIndex += FirstIndex;
        Command.VertexOffset += FirstVertex;
        Commands.push_back(Command);
    }
}

void UiDrawList::AddRect(const UiRectDrawOptions& Options) {
    const Vec2 Min = Options.Rect.Min;
    const Vec2 Max = Options.Rect.Min + Options.Rect.Size;
    const u32 Color = Options.FillColorRgba8;
    const VertexPlacer Turn(
        UiDrawTransform{
            .Pivot = Min + (Options.Rect.Size * 0.5f),
            .PivotPosition = Min + (Options.Rect.Size * 0.5f),
            .Rotation = Options.Rect.Rotation,
        }
    );

    const auto FirstVertex = static_cast<i32>(Vertices.size());
    const auto FirstIndex = static_cast<u32>(Indices.size());
    Vertices.push_back(UiVertex{.Position = Turn.Apply(Min), .Uv = Options.UvMin, .ColorRgba8 = Color});
    Vertices.push_back(
        UiVertex{
            .Position = Turn.Apply(Vec2{Max.x, Min.y}),
            .Uv = Vec2{Options.UvMax.x, Options.UvMin.y},
            .ColorRgba8 = Color,
        }
    );
    Vertices.push_back(UiVertex{.Position = Turn.Apply(Max), .Uv = Options.UvMax, .ColorRgba8 = Color});
    Vertices.push_back(
        UiVertex{
            .Position = Turn.Apply(Vec2{Min.x, Max.y}),
            .Uv = Vec2{Options.UvMin.x, Options.UvMax.y},
            .ColorRgba8 = Color,
        }
    );
    Indices.insert(Indices.end(), {0u, 1u, 2u, 0u, 2u, 3u});

    Commands.push_back(
        UiDrawCommand{
            .FirstIndex = FirstIndex,
            .IndexCount = 6u,
            .VertexOffset = FirstVertex,
            .Scissor = Options.Scissor.value_or(UiScissor{.Width = DisplayWidth, .Height = DisplayHeight}),
            .BindlessTextureIndex = Options.BindlessTextureIndex,
            .Kind = UiShapeKind::Rect,
            .Rect = Options.Rect,
        }
    );
}

void UiDrawList::AddVideoRect(const UiRectDrawOptions& Options, UiVideoPlanes Chroma) {
    AddRect(Options);
    Commands.back().Kind = UiShapeKind::VideoRect;
    Commands.back().Video = Chroma;
}

void UiDrawList::AddNineSlice(const UiNineSliceDrawOptions& Options) {
    if (Options.Size.x <= 0.0f || Options.Size.y <= 0.0f || Options.ImageSizePixels.x <= 0.0f ||
        Options.ImageSizePixels.y <= 0.0f) {
        return;
    }
    Vec4 Corners = Options.SliceImagePixels * Options.Scale;
    const f32 FitX = Corners.x + Corners.z > Options.Size.x ? Options.Size.x / (Corners.x + Corners.z) : 1.0f;
    const f32 FitY = Corners.y + Corners.w > Options.Size.y ? Options.Size.y / (Corners.y + Corners.w) : 1.0f;
    Corners.x *= FitX;
    Corners.z *= FitX;
    Corners.y *= FitY;
    Corners.w *= FitY;
    const std::array<f32, 4> Xs = {
        Options.Min.x,
        Options.Min.x + Corners.x,
        Options.Min.x + Options.Size.x - Corners.z,
        Options.Min.x + Options.Size.x,
    };
    const std::array<f32, 4> Ys = {
        Options.Min.y,
        Options.Min.y + Corners.y,
        Options.Min.y + Options.Size.y - Corners.w,
        Options.Min.y + Options.Size.y,
    };
    const VertexPlacer Place(Options.Transform);
    const Vec4 Slice = Options.SliceImagePixels;
    const std::array<f32, 4> Us = {
        0.0f,
        std::clamp(Slice.x / Options.ImageSizePixels.x, 0.0f, 1.0f),
        std::clamp(1.0f - (Slice.z / Options.ImageSizePixels.x), 0.0f, 1.0f),
        1.0f,
    };
    const std::array<f32, 4> Vs = {
        0.0f,
        std::clamp(Slice.y / Options.ImageSizePixels.y, 0.0f, 1.0f),
        std::clamp(1.0f - (Slice.w / Options.ImageSizePixels.y), 0.0f, 1.0f),
        1.0f,
    };

    const auto FirstVertex = static_cast<i32>(Vertices.size());
    const auto FirstIndex = static_cast<u32>(Indices.size());
    for (usize Row = 0; Row < 4; ++Row) {
        for (usize Column = 0; Column < 4; ++Column) {
            Vertices.push_back(
                UiVertex{
                    .Position = Place.Apply(Vec2{Xs[Column], Ys[Row]}),
                    .Uv = Vec2{Us[Column], Vs[Row]},
                    .ColorRgba8 = Options.ColorRgba8,
                }
            );
        }
    }
    for (u32 Row = 0; Row < 3; ++Row) {
        for (u32 Column = 0; Column < 3; ++Column) {
            const u32 TopLeft = (Row * 4u) + Column;
            Indices.insert(Indices.end(), {TopLeft, TopLeft + 1u, TopLeft + 5u, TopLeft, TopLeft + 5u, TopLeft + 4u});
        }
    }
    Commands.push_back(
        UiDrawCommand{
            .FirstIndex = FirstIndex,
            .IndexCount = 54u,
            .VertexOffset = FirstVertex,
            .Scissor = Options.Scissor.value_or(UiScissor{.Width = DisplayWidth, .Height = DisplayHeight}),
            .BindlessTextureIndex = Options.BindlessTextureIndex,
            .Kind = UiShapeKind::Triangles,
        }
    );
}

void UiDrawList::AddSdfText(const UiSdfTextDrawOptions& Options) {
    const auto Visible = static_cast<usize>(
        std::ceil(std::clamp(Options.VisibleRatio, 0.0f, 1.0f) * static_cast<f32>(Options.Quads.size()))
    );
    const std::span<const UiQuad> Quads = Options.Quads.first(Visible);
    if (Quads.empty()) {
        return;
    }
    const VertexPlacer Place(Options.Transform);
    const auto FirstVertex = static_cast<i32>(Vertices.size());
    const auto FirstIndex = static_cast<u32>(Indices.size());
    const u32 Color = Options.ColorRgba8;
    u32 Base = 0;
    for (const UiQuad& Quad : Quads) {
        const Vec2 Min = Quad.Min + Options.Offset;
        const Vec2 Max = Min + Quad.Size;
        Vertices.push_back(UiVertex{.Position = Place.Apply(Min), .Uv = Quad.UvMin, .ColorRgba8 = Color});
        Vertices.push_back(
            UiVertex{
                .Position = Place.Apply(Vec2{Max.x, Min.y}),
                .Uv = Vec2{Quad.UvMax.x, Quad.UvMin.y},
                .ColorRgba8 = Color,
            }
        );
        Vertices.push_back(UiVertex{.Position = Place.Apply(Max), .Uv = Quad.UvMax, .ColorRgba8 = Color});
        Vertices.push_back(
            UiVertex{
                .Position = Place.Apply(Vec2{Min.x, Max.y}),
                .Uv = Vec2{Quad.UvMin.x, Quad.UvMax.y},
                .ColorRgba8 = Color,
            }
        );
        Indices.insert(Indices.end(), {Base, Base + 1u, Base + 2u, Base, Base + 2u, Base + 3u});
        Base += 4u;
    }
    Commands.push_back(
        UiDrawCommand{
            .FirstIndex = FirstIndex,
            .IndexCount = static_cast<u32>(Quads.size() * 6u),
            .VertexOffset = FirstVertex,
            .Scissor = Options.Scissor.value_or(UiScissor{.Width = DisplayWidth, .Height = DisplayHeight}),
            .BindlessTextureIndex = Options.BindlessTextureIndex,
            .Kind = UiShapeKind::SdfText,
            .TextGrowPixels = Options.GrowPixels,
        }
    );
}

}  // namespace plana::core
