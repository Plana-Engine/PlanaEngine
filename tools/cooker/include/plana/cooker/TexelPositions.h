#pragma once

#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct UvVertex {
    core::Vec3 PositionM{0.0f};
    core::Vec2 Uv{0.0f};
};

// Where on the model each texel of a square map lies. Texels outside the triangles are not used.
struct TexelPositions {
    std::vector<core::Vec3> PositionsM;
    std::vector<u8> Used;
};

// Every three vertices are a triangle.
[[nodiscard]] TexelPositions FindTexelPositions(std::span<const UvVertex> Triangles, u32 MapSize);

// Spreads the values over the edges of the UV islands, where filtering reads past them.
void PadIslands(std::vector<f32>& Values, std::vector<u8>& Used, u32 MapSize);

}  // namespace plana::cooker
