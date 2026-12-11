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

}  // namespace plana::core
