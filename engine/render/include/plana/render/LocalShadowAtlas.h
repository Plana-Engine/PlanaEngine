#pragma once

// Local light shadow atlas allocation. Each frame the CastShadows spot and point lights are ranked by priority (how
// large the light's reach looks from the camera); the top ones get square power-of-two tiles, larger for higher
// priority, packed without overlap into one square depth atlas. A spot light takes one tile; a point light takes six
// (one cube face each, LocalShadowPointFaceCount) at half the edge a spot of the same priority gets. Deterministic:
// ties keep the light order.

#include <span>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render {

inline constexpr u32 LocalShadowPointFaceCount = 6u;

struct LocalShadowCandidate {
    u32 LightIndex = 0;
    f32 Priority = 0.0f;
    bool IsPoint = false;
};

struct LocalShadowTile {
    u32 LightIndex = 0;
    u32 Face = 0;
    u32 X = 0;
    u32 Y = 0;
    u32 Size = 0;
};

[[nodiscard]] u32 ChooseLocalShadowTileSize(f32 Priority, u32 AtlasResolution) noexcept;

[[nodiscard]] u32 ChooseLocalShadowCandidateTileSize(
    const LocalShadowCandidate& Candidate,
    u32 AtlasResolution
) noexcept;

void AllocateLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxLights,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& OutTiles
);

}  // namespace plana::render
