#include "plana/asset/SeaShoreMap.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"

namespace plana::asset {

namespace {

[[nodiscard]] bool IsUsable(const SeaShoreHeaderBinaryDescription& Header) {
    return Header.CellCountX > 0u && Header.CellCountZ > 0u && Header.LevelCount > 0u &&
        std::isfinite(Header.CellSizeM) && Header.CellSizeM > 0.0f && std::isfinite(Header.MinXM) &&
        std::isfinite(Header.MinZM) && std::isfinite(Header.LowestLevelM) && std::isfinite(Header.LevelStepM) &&
        Header.LevelStepM > 0.0f;
}

[[nodiscard]] bool IsFinite(const SeaShoreArrival& Arrival) {
    return std::isfinite(Arrival.TimeSec) && std::isfinite(Arrival.TravelX) && std::isfinite(Arrival.TravelZ) &&
        std::isfinite(Arrival.BeachSlope);
}

void Add(SeaShoreArrival& Sum, const SeaShoreArrival& Arrival, f32 Weight) {
    Sum.TimeSec += Weight * Arrival.TimeSec;
    Sum.TravelX += Weight * Arrival.TravelX;
    Sum.TravelZ += Weight * Arrival.TravelZ;
    Sum.BeachSlope += Weight * Arrival.BeachSlope;
}

}  // namespace

core::Result<SeaShoreMap> ReadSeaShoreMap(std::span<const u8> ContainerBytes) {
    const core::Result<AssetContainerDirectory> Directory = ParseAssetContainerDirectory(ContainerBytes);
    if (!Directory) {
        return core::Fail(Directory.error().WithContext("sea shore map"));
    }
    if (Directory->Header.Kind != AssetKind::SeaShore) {
        return core::Fail(core::ErrorCode::InvalidData, "sea shore map: the file holds another kind of asset");
    }
    const std::optional<SeaShoreHeaderBinaryDescription> Header =
        core::ReadPod<SeaShoreHeaderBinaryDescription>(FindChunkBytes(ContainerBytes, *Directory, ChunkSeaShoreHeader));
    SeaShoreMap Map{};
    if (!Header ||
        !core::ReadPodArray(FindChunkBytes(ContainerBytes, *Directory, ChunkSeaShoreGround), Map.GroundHeightsM) ||
        !core::ReadPodArray(FindChunkBytes(ContainerBytes, *Directory, ChunkSeaShoreArrivals), Map.Arrivals)) {
        return core::Fail(core::ErrorCode::InvalidData, "sea shore map: the header or the cells are cut short");
    }
    Map.Header = *Header;
    if (!IsUsable(*Header) || Map.CellsPerLevel() != Map.GroundHeightsM.size() ||
        Map.Arrivals.size() / Header->LevelCount != Map.CellsPerLevel() ||
        Map.Arrivals.size() % Header->LevelCount != 0u ||
        !std::ranges::all_of(
            Map.GroundHeightsM,
            [](f32 HeightM) {
                return std::isfinite(HeightM);
            }
        ) ||
        !std::ranges::all_of(Map.Arrivals, IsFinite)) {
        return core::Fail(core::ErrorCode::InvalidData, "sea shore map: the cells do not match the header");
    }
    return Map;
}

std::optional<SeaShoreSample> SampleSeaShore(const SeaShoreMap& Map, const core::Vec2& PositionXzM, f32 SeaLevelM) {
    const SeaShoreHeaderBinaryDescription& Header = Map.Header;
    const core::Vec2 At = (PositionXzM - core::Vec2{Header.MinXM, Header.MinZM}) / Header.CellSizeM;
    const core::Vec2 Counts{static_cast<f32>(Header.CellCountX), static_cast<f32>(Header.CellCountZ)};
    if (!(At.x >= 0.0f && At.y >= 0.0f && At.x < Counts.x && At.y < Counts.y)) {
        return std::nullopt;
    }
    const core::Vec2 Inside = glm::clamp(At - 0.5f, core::Vec2{0.0f}, Counts - 1.0f);
    const core::Vec2 Low = glm::floor(Inside);
    const core::Vec2 Blend = Inside - Low;
    const f32 LevelAt = std::clamp(
        (SeaLevelM - Header.LowestLevelM) / Header.LevelStepM,
        0.0f,
        static_cast<f32>(Header.LevelCount - 1u)
    );
    const u32 LowLevel = static_cast<u32>(LevelAt);
    const u32 HighLevel = std::min(LowLevel + 1u, Header.LevelCount - 1u);
    const f32 LevelBlend = LevelAt - static_cast<f32>(LowLevel);
    SeaShoreSample Out{};
    for (u32 Corner = 0; Corner < 4u; ++Corner) {
        const u32 X = std::min(static_cast<u32>(Low.x) + (Corner & 1u), Header.CellCountX - 1u);
        const u32 Z = std::min(static_cast<u32>(Low.y) + (Corner >> 1u), Header.CellCountZ - 1u);
        const f32 Weight =
            ((Corner & 1u) != 0u ? Blend.x : 1.0f - Blend.x) * ((Corner >> 1u) != 0u ? Blend.y : 1.0f - Blend.y);
        const usize Cell = (static_cast<usize>(Z) * Header.CellCountX) + X;
        Out.GroundHeightM += Weight * Map.GroundHeightsM[Cell];
        Add(Out.Arrival, Map.Arrivals[(LowLevel * Map.CellsPerLevel()) + Cell], Weight * (1.0f - LevelBlend));
        Add(Out.Arrival, Map.Arrivals[(HighLevel * Map.CellsPerLevel()) + Cell], Weight * LevelBlend);
    }
    return Out;
}

}  // namespace plana::asset
