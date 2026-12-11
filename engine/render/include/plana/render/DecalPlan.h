#pragma once

#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

// Indices into Decals in the order the renderer lays them down: the MaxDecals whose box centers are nearest to Eye
// (ties by scene order), then by SortOrder from low to high, so a higher order lies on top; equal orders keep scene
// order.
[[nodiscard]] std::vector<u32> PlanDecalDrawOrder(
    std::span<const RenderDecal> Decals,
    const core::WorldPosition64& Eye,
    u32 MaxDecals
);

}  // namespace plana::render
