#pragma once

#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/landscape/LandscapeComponents.h"

namespace plana::asset {
struct TerrainAssetData;
}  // namespace plana::asset

namespace plana::render_extract {

inline constexpr u32 MaxGroundCoverCopies = 1'000'000;

struct GroundCoverCopy {
    core::Vec3 Position{0.0f, 0.0f, 0.0f};
    f32 Scale = 1.0f;
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    f32 VisibleDistanceM = 0.0f;
};

// One square of the area, a sphere around its copies. The copies seen from furthest away come first, and however many
// are taken from the front, they are spread evenly.
struct GroundCoverPatch {
    u32 First = 0;
    u32 Count = 0;
    core::Vec3 Center{0.0f, 0.0f, 0.0f};
    f32 RadiusM = 0.0f;
};

struct GroundCoverPlacement {
    std::vector<GroundCoverCopy> Copies;
    std::vector<GroundCoverPatch> Patches;
};

// The terrain that the copies stand on.
struct GroundUnderCover {
    const asset::TerrainAssetData& Terrain;
    core::Mat4 CoverToTerrain{1.0f};
};

// In the space of the entity. Without ground the copies stand in its XZ plane. An area with more than
// MaxGroundCoverCopies gets that many, spread over all of it.
[[nodiscard]] GroundCoverPlacement PlaceGroundCover(
    const landscape::GroundCoverComponent& Cover,
    const GroundUnderCover* Ground = nullptr
);

}  // namespace plana::render_extract
