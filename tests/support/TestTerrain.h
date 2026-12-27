#pragma once

#include <cmath>
#include <limits>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/Terrain.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::test {

// 64 m by 128 m of round hills up to 12 m high; the first ground material changes to the second from West to East.
[[nodiscard]] inline asset::TerrainAssetData MakeHills() {
    asset::TerrainAssetData Terrain{};
    Terrain.Header = {
        .SampleCountX = 65u,
        .SampleCountZ = 129u,
        .CellSizeM = 1.0f,
        .LowestM = -2.0f,
        .HighestM = 12.0f,
    };
    for (u32 Z = 0; Z < Terrain.Header.SampleCountZ; ++Z) {
        for (u32 X = 0; X < Terrain.Header.SampleCountX; ++X) {
            const f32 Share =
                0.5f + 0.5f * std::sin(static_cast<f32>(X) * 0.13f) * std::cos(static_cast<f32>(Z) * 0.09f);
            Terrain.Heights.push_back(static_cast<u16>(std::lround(Share * 65535.0f)));
            const u32 Second = X * 255u / 64u;
            Terrain.LayerWeightsRgba8.push_back((255u - Second) | (Second << 8u));
        }
    }
    return Terrain;
}

// Off the terrain the height is not a number, which no check accepts.
[[nodiscard]] inline asset::TerrainSample SampleOnTerrain(
    const asset::TerrainAssetData& Terrain,
    core::Vec2 PositionXzM
) {
    return asset::SampleTerrain(Terrain, PositionXzM)
        .value_or(asset::TerrainSample{.HeightM = std::numeric_limits<f32>::quiet_NaN()});
}

}  // namespace plana::test
