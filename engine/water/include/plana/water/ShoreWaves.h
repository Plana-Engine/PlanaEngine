#pragma once

#include <optional>

#include "plana/asset/SeaShoreMap.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::water {

struct SeaComponent;

// The waves that come ashore: the longest of the sea, one after the other.
struct ShoreWaveTrain {
    f32 HeightM = 0.0f;  // of the crest over the still water, before the bottom changes it
    f32 PeriodSec = 1.0f;

    [[nodiscard]] static ShoreWaveTrain From(const SeaComponent& Sea);
};

struct ShoreWater {
    f32 DepthM = 0.0f;  // of the still water; below 0 on land
    f32 HeightM = 0.0f;  // of the wave over the still water
    f32 SheetHeightM = 0.0f;  // of the water that runs up the beach, over the still water
    f32 BehindEdgeM = 0.0f;  // from the front of that water back; below 0 where it has not come
    f32 RunUpM = 0.0f;  // how far that water has run up by now
    core::Vec2 TravelXz{0.0f, 0.0f};
    f32 Breaking = 0.0f;  // where the front of a wave falls over, more for a higher wave, 0 to 1

    [[nodiscard]] bool IsWet() const {
        return DepthM > 0.0f || BehindEdgeM > 0.0f;
    }
    // The surface over the still water where the wind waves are this high.
    [[nodiscard]] f32 SurfaceHeightM(f32 WindWavesM) const;
};

// Works out the same heights as engine/render/shaders/SeaShore.slang draws; TestSea compares the two. Empty outside the
// map. The place is in the space of the beach's terrain, SeaLevelM too.
[[nodiscard]] std::optional<ShoreWater> FindShoreWater(
    const asset::SeaShoreMap& Beach,
    const ShoreWaveTrain& Waves,
    const core::Vec2& PlaceM,
    f32 SeaLevelM,
    f64 TimeSec
);

// How much of the wind waves of each patch is left in water this deep: long ones feel the bottom first.
[[nodiscard]] core::Vec3 WindWavesLeft(f32 DepthM);

}  // namespace plana::water
