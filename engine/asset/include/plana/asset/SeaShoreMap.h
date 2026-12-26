#pragma once

#include <optional>
#include <span>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {

struct SeaShoreHeaderBinaryDescription {
    u32 CellCountX = 0;
    u32 CellCountZ = 0;
    f32 CellSizeM = 0.0f;
    f32 MinXM = 0.0f;
    f32 MinZM = 0.0f;
    u32 LevelCount = 0;
    f32 LowestLevelM = 0.0f;
    f32 LevelStepM = 0.0f;
};
static_assert(sizeof(SeaShoreHeaderBinaryDescription) == 32, "SeaShoreHeaderBinaryDescription must be 32 bytes");

// When a wave gets to a cell. Dry cells have the values of the shore below them, for the water that runs up to them.
struct SeaShoreArrival {
    f32 TimeSec = 0.0f;  // against the earliest shore, so most of the sea is below 0
    f32 TravelX = 0.0f;  // where the wave goes; as long as the part of the open sea's waves that gets here, 0 to 1
    f32 TravelZ = 0.0f;
    f32 BeachSlope = 0.0f;  // of the shore the wave ends at, height over length
    bool operator==(const SeaShoreArrival&) const = default;
};
static_assert(sizeof(SeaShoreArrival) == 16, "SeaShoreArrival must be 16 bytes");

// A beach and how waves arrive at it at several heights of the sea, in the space of the terrain model it was cooked
// from. Cells lie one after another along +X, then +Z.
struct SeaShoreMap {
    SeaShoreHeaderBinaryDescription Header;
    std::vector<f32> GroundHeightsM;
    std::vector<SeaShoreArrival> Arrivals;  // all cells of the lowest level, then those of the next one

    [[nodiscard]] usize CellsPerLevel() const {
        return static_cast<usize>(Header.CellCountX) * Header.CellCountZ;
    }
};

[[nodiscard]] core::Result<SeaShoreMap> ReadSeaShoreMap(std::span<const u8> ContainerBytes);

struct SeaShoreSample {
    f32 GroundHeightM = 0.0f;
    SeaShoreArrival Arrival;
};

// Empty outside the map. A sea lower or higher than the baked levels gets the nearest one.
[[nodiscard]] std::optional<SeaShoreSample> SampleSeaShore(
    const SeaShoreMap& Map,
    const core::Vec2& PositionXzM,
    f32 SeaLevelM
);

}  // namespace plana::asset
