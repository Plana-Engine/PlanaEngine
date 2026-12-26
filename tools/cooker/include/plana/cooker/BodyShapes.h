#pragma once

#include <span>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker {

// A mesh vertex and the joint that moves it most.
struct BodyPoint {
    core::Vec3 PositionM{0.0f, 0.0f, 0.0f};
    u32 Joint = 0;
    // Its share of the triangles around it.
    f32 AreaM2 = 0.0f;
};

void AppendBodyPoints(
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const asset::SkinnedVertexBinary> SkinVertices,
    std::span<const u32> Indices,
    std::vector<BodyPoint>& OutPoints
);

// Capsules for the trunk, the thighs, what hangs around them (skirts, coats), the forearms and the hands. A bone with
// too few points gets none.
[[nodiscard]] std::vector<asset::BodyShapeDescription> MeasureBodyShapes(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar,
    std::span<const BodyPoint> Points
);

}  // namespace plana::cooker
