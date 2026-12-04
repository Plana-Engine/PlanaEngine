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

// Tiles of a point light, in this face order: +X, -X, +Y, -Y, +Z, -Z (the shaders pick the face of the dominant
// axis of the light-to-surface vector the same way).
inline constexpr u32 LocalShadowPointFaceCount = 6u;

struct LocalShadowCandidate {
    u32 LightIndex = 0;
    // Range / distance to the camera (roughly the light's on-screen size); higher = bigger tile.
    f32 Priority = 0.0f;
    // true: six cube face tiles (point light); false: one tile (spot light).
    bool IsPoint = false;
};

struct LocalShadowTile {
    u32 LightIndex = 0;
    // Cube face of a point light tile (0..5), 0 for a spot light.
    u32 Face = 0;
    u32 X = 0;
    u32 Y = 0;
    u32 Size = 0;
};

// Tile edge for a priority: a quarter, eighth or sixteenth of the atlas edge.
[[nodiscard]] u32 ChooseLocalShadowTileSize(f32 Priority, u32 AtlasResolution) noexcept;

// Tile edge of one candidate: ChooseLocalShadowTileSize, halved (down to a sixteenth) for a point light face.
[[nodiscard]] u32 ChooseLocalShadowCandidateTileSize(
    const LocalShadowCandidate& Candidate,
    u32 AtlasResolution
) noexcept;

// Picks at most MaxLights candidates using at most MaxTiles tiles (larger tiles first, then highest priority, ties
// by input order) and packs their tiles. A light is given all of its tiles or none; a light that no longer fits is
// skipped and smaller ones may still fit.
void AllocateLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxLights,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& OutTiles
);

}  // namespace plana::render
