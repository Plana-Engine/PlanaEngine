#pragma once

#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

[[nodiscard]] std::vector<u32> PlanDecalDrawOrder(
    std::span<const RenderDecal> Decals,
    const core::WorldPosition64& Eye,
    u32 MaxDecals
);

}  // namespace plana::render
