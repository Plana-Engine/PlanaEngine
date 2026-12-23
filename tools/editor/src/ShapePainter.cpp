#include "ShapePainter.h"

#include <array>

namespace plana::editor {

core::Vec2 UnitOr(core::Vec2 Vector, core::Vec2 Fallback) noexcept {
    const f32 Length = glm::length(Vector);
    return Length > 0.001f ? Vector / Length : Fallback;
}

void ShapePainter::AddLine(core::Vec2 From, core::Vec2 To, f32 Width, u32 Color) {
    const core::Vec2 Along = UnitOr(To - From, {1.0f, 0.0f});
    const core::Vec2 Side = core::Vec2{-Along.y, Along.x} * (Width * 0.5f);
    AddConvex(std::array{From + Side, To + Side, To - Side, From - Side}, Color);
}

void ShapePainter::AddConvex(std::span<const core::Vec2> Points, u32 Color) {
    const auto Base = static_cast<u32>(Vertices.size() - FirstVertex);
    const auto Count = static_cast<u32>(Points.size());
    core::Vec2 Middle{0.0f, 0.0f};
    for (const core::Vec2 Point : Points) {
        Middle += Point / static_cast<f32>(Count);
    }
    for (const core::Vec2 Point : Points) {
        const core::Vec2 Outward = UnitOr(Point - Middle, {0.0f, 0.0f});
        Vertices.push_back({.Position = Point, .ColorRgba8 = Color});
        Vertices.push_back({.Position = Point + Outward, .ColorRgba8 = Color & 0x00FFFFFFu});
    }
    for (u32 Index = 0; Index < Count; ++Index) {
        const u32 Inner = Base + (2 * Index);
        const u32 NextInner = Base + (2 * ((Index + 1) % Count));
        if (Index >= 2) {
            Indices.insert(Indices.end(), {Base, Inner - 2, Inner});
        }
        Indices.insert(Indices.end(), {Inner, Inner + 1, NextInner, NextInner, Inner + 1, NextInner + 1});
    }
}

void ShapePainter::AddSquare(core::Vec2 Center, f32 HalfSize, u32 Color) {
    AddConvex(
        std::array{
            Center + core::Vec2{-HalfSize, -HalfSize},
            Center + core::Vec2{HalfSize, -HalfSize},
            Center + core::Vec2{HalfSize, HalfSize},
            Center + core::Vec2{-HalfSize, HalfSize},
        },
        Color
    );
}

void ShapePainter::AddGrid(
    core::Vec2 Min,
    core::Vec2 Max,
    u32 Columns,
    u32 Rows,
    const std::function<core::Vec4(f32 Across, f32 Down)>& ColorAt
) {
    const auto Base = static_cast<u32>(Vertices.size() - FirstVertex);
    for (u32 Row = 0; Row <= Rows; ++Row) {
        for (u32 Column = 0; Column <= Columns; ++Column) {
            const core::Vec2 Share{
                static_cast<f32>(Column) / static_cast<f32>(Columns),
                static_cast<f32>(Row) / static_cast<f32>(Rows),
            };
            Vertices.push_back(
                {.Position = Min + ((Max - Min) * Share), .ColorRgba8 = core::PackUiColor(ColorAt(Share.x, Share.y))}
            );
        }
    }
    for (u32 Row = 0; Row < Rows; ++Row) {
        for (u32 Column = 0; Column < Columns; ++Column) {
            const u32 Corner = Base + (Row * (Columns + 1)) + Column;
            const u32 Below = Corner + Columns + 1;
            Indices.insert(Indices.end(), {Corner, Corner + 1, Below + 1, Corner, Below + 1, Below});
        }
    }
}

}  // namespace plana::editor
