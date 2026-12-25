#pragma once

#include <vector>

#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

// The kinds of local light that lit surfaces give a loop of their own, in the order the lights are stored.
enum class LocalLightKind : u8 {
    PointOrSpot = 0,
    PointOrSpotWithSource = 1,
    Rect = 2,
};

[[nodiscard]] LocalLightKind LocalLightKindOf(const RenderLocalLight& Light) noexcept;

// Stores the local lights by kind, each kind in its given order, and updates the objects that name a light.
void SortLocalLightsByKind(RenderScene& Scene);

// Index of the first light of a kind or of a later kind; the number of lights when there is none.
[[nodiscard]] u32 FindFirstLocalLight(const std::vector<RenderLocalLight>& SortedLights, LocalLightKind Kind) noexcept;

}  // namespace plana::render
