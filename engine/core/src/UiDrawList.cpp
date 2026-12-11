#include "plana/core/UiDrawList.h"

namespace plana::core {

void UiDrawList::AddRect(const UiRectDrawOptions& Options) {
    const Vec2 Min = Options.Rect.Min;
    const Vec2 Max = Options.Rect.Min + Options.Rect.Size;
    const u32 Color = Options.FillColorRgba8;

    const auto FirstVertex = static_cast<i32>(Vertices.size());
    const auto FirstIndex = static_cast<u32>(Indices.size());
    Vertices.push_back(UiVertex{.Position = Min, .Uv = Options.UvMin, .ColorRgba8 = Color});
    Vertices.push_back(
        UiVertex{
            .Position = Vec2{Max.x, Min.y},
            .Uv = Vec2{Options.UvMax.x, Options.UvMin.y},
            .ColorRgba8 = Color,
        }
    );
    Vertices.push_back(UiVertex{.Position = Max, .Uv = Options.UvMax, .ColorRgba8 = Color});
    Vertices.push_back(
        UiVertex{
            .Position = Vec2{Min.x, Max.y},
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

void UiDrawList::AddSdfText(const UiSdfTextDrawOptions& Options) {
    if (Options.Quads.empty()) {
        return;
    }
    const auto FirstVertex = static_cast<i32>(Vertices.size());
    const auto FirstIndex = static_cast<u32>(Indices.size());
    const u32 Color = Options.ColorRgba8;
    u32 Base = 0;
    for (const UiQuad& Quad : Options.Quads) {
        const Vec2 Min = Quad.Min + Options.Offset;
        const Vec2 Max = Min + Quad.Size;
        Vertices.push_back(UiVertex{.Position = Min, .Uv = Quad.UvMin, .ColorRgba8 = Color});
        Vertices.push_back(
            UiVertex{.Position = Vec2{Max.x, Min.y}, .Uv = Vec2{Quad.UvMax.x, Quad.UvMin.y}, .ColorRgba8 = Color}
        );
        Vertices.push_back(UiVertex{.Position = Max, .Uv = Quad.UvMax, .ColorRgba8 = Color});
        Vertices.push_back(
            UiVertex{.Position = Vec2{Min.x, Max.y}, .Uv = Vec2{Quad.UvMin.x, Quad.UvMax.y}, .ColorRgba8 = Color}
        );
        Indices.insert(Indices.end(), {Base, Base + 1u, Base + 2u, Base, Base + 2u, Base + 3u});
        Base += 4u;
    }
    Commands.push_back(
        UiDrawCommand{
            .FirstIndex = FirstIndex,
            .IndexCount = static_cast<u32>(Options.Quads.size() * 6u),
            .VertexOffset = FirstVertex,
            .Scissor = Options.Scissor.value_or(UiScissor{.Width = DisplayWidth, .Height = DisplayHeight}),
            .BindlessTextureIndex = Options.BindlessTextureIndex,
            .Kind = UiShapeKind::SdfText,
        }
    );
}

}  // namespace plana::core
