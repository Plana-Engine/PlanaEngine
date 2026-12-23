#pragma once

// Flat shapes of the Editor's own drawings: the gizmo, color fields and curves. Straight edges fade out over one pixel.

#include <functional>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"

namespace plana::editor {

// Vector with length one, or Fallback when it has none.
[[nodiscard]] core::Vec2 UnitOr(core::Vec2 Vector, core::Vec2 Fallback) noexcept;

// Adds triangles after those already in the lists, with indices counted from its first vertex.
class ShapePainter {
public:
    ShapePainter(std::vector<core::UiVertex>& InOutVertices, std::vector<u32>& InOutIndices)
        : Vertices(InOutVertices)
        , Indices(InOutIndices)
        , FirstVertex(InOutVertices.size()) {}

    void AddLine(core::Vec2 From, core::Vec2 To, f32 Width, u32 Color);
    void AddConvex(std::span<const core::Vec2> Points, u32 Color);
    void AddSquare(core::Vec2 Center, f32 HalfSize, u32 Color);
    // A box of Columns by Rows cells whose corners take ColorAt(share from the left, share from the top).
    void AddGrid(
        core::Vec2 Min,
        core::Vec2 Max,
        u32 Columns,
        u32 Rows,
        const std::function<core::Vec4(f32 Across, f32 Down)>& ColorAt
    );

private:
    std::vector<core::UiVertex>& Vertices;
    std::vector<u32>& Indices;
    usize FirstVertex;
};

}  // namespace plana::editor
