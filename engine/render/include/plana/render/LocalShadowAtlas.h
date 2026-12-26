#pragma once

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

// Behind the tiles that are there already, which keep their places. Those must not be smaller than the new ones.
void AppendLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxLights,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& Tiles
);

void AllocateLocalShadowTiles(
    std::span<const LocalShadowCandidate> Candidates,
    u32 MaxLights,
    u32 MaxTiles,
    u32 AtlasResolution,
    std::vector<LocalShadowTile>& OutTiles
);

}  // namespace plana::render
