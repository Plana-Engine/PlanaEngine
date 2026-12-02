#pragma once

// M7 spot light shadow atlas allocation. Each frame the CastShadows spot lights are ranked by priority (how large
// the light's reach looks from the camera); the top ones get a square power-of-two tile, larger for higher
// priority, packed without overlap into one square depth atlas. Deterministic: ties keep the light order.

#include <span>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render {

struct LocalShadowCandidate {
    u32 LightIndex = 0;
    // Range / distance to the camera (roughly the light's on-screen size); higher = bigger tile.
    f32 Priority = 0.0f;
};

struct LocalShadowTile {
    u32 LightIndex = 0;
    u32 X = 0;
    u32 Y = 0;
    u32 Size = 0;
};

// Tile edge for a priority: a quarter, eighth or sixteenth of the atlas edge.
[[nodiscard]] u32 ChooseLocalShadowTileSize(f32 Priority, u32 AtlasResolution) noexcept;

// Picks at most MaxTiles candidates (highest priority first, ties by input order) and packs their tiles.
void AllocateLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& OutTiles
);

}  // namespace plana::render
