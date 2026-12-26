#include "plana/asset/Terrain.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace plana::asset {

namespace {

[[nodiscard]] core::Vec2 SizeInCells(const TerrainHeaderBinaryDescription& Header) noexcept {
    return core::Vec2{core::UVec2{Header.SampleCountX, Header.SampleCountZ} - 1u};
}

[[nodiscard]] usize SampleIndex(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept {
    return static_cast<usize>(Z) * Terrain.Header.SampleCountX + X;
}

[[nodiscard]] bool SplitsIntoTiles(u32 SampleCount) noexcept {
    return SampleCount > TerrainTileCells && SampleCount <= MaxTerrainSamplesPerSide &&
        (SampleCount - 1u) % TerrainTileCells == 0u;
}

}  // namespace

core::Result<void> CheckTerrainHeader(const TerrainHeaderBinaryDescription& Header) {
    if (!SplitsIntoTiles(Header.SampleCountX) || !SplitsIntoTiles(Header.SampleCountZ)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "a terrain has a multiple of {} and one more heights along each side, {} at most, such as 513 x 513 or "
                "1025 x 2049, not {} x {}",
                TerrainTileCells,
                MaxTerrainSamplesPerSide,
                Header.SampleCountX,
                Header.SampleCountZ
            )
        );
    }
    if (!(std::isfinite(Header.CellSizeM) && Header.CellSizeM > 0.0f)) {
        return core::Fail(core::ErrorCode::InvalidData, "the cell size of a terrain must be above 0");
    }
    if (!(std::isfinite(Header.LowestM) && std::isfinite(Header.HighestM) && Header.HighestM > Header.LowestM)) {
        return core::Fail(core::ErrorCode::InvalidData, "the highest point of a terrain must be above its lowest");
    }
    return {};
}

core::UVec2 CountTerrainTiles(const TerrainHeaderBinaryDescription& Header) noexcept {
    return (core::UVec2{Header.SampleCountX, Header.SampleCountZ} - 1u) / TerrainTileCells;
}

f32 TerrainHeightM(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept {
    const f32 Share = static_cast<f32>(Terrain.Heights[SampleIndex(Terrain, X, Z)]) /
        static_cast<f32>(std::numeric_limits<u16>::max());
    return std::lerp(Terrain.Header.LowestM, Terrain.Header.HighestM, Share);
}

core::Vec3 TerrainCornerM(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept {
    const core::Vec2 Xz =
        (core::Vec2{core::UVec2{X, Z}} - 0.5f * SizeInCells(Terrain.Header)) * Terrain.Header.CellSizeM;
    return {Xz.x, TerrainHeightM(Terrain, X, Z), Xz.y};
}

core::Vec3 TerrainCornerNormal(const TerrainAssetData& Terrain, u32 X, u32 Z) noexcept {
    const u32 West = X > 0u ? X - 1u : X;
    const u32 East = std::min(X + 1u, Terrain.Header.SampleCountX - 1u);
    const u32 North = Z > 0u ? Z - 1u : Z;
    const u32 South = std::min(Z + 1u, Terrain.Header.SampleCountZ - 1u);
    const f32 SlopeX = (TerrainHeightM(Terrain, East, Z) - TerrainHeightM(Terrain, West, Z)) /
        (static_cast<f32>(East - West) * Terrain.Header.CellSizeM);
    const f32 SlopeZ = (TerrainHeightM(Terrain, X, South) - TerrainHeightM(Terrain, X, North)) /
        (static_cast<f32>(South - North) * Terrain.Header.CellSizeM);
    return glm::normalize(core::Vec3{-SlopeX, 1.0f, -SlopeZ});
}

std::optional<TerrainSample> SampleTerrain(const TerrainAssetData& Terrain, const core::Vec2& PositionXzM) {
    const core::Vec2 Size = SizeInCells(Terrain.Header);
    const core::Vec2 InCells = PositionXzM / Terrain.Header.CellSizeM + 0.5f * Size;
    if (!(InCells.x >= 0.0f && InCells.y >= 0.0f && InCells.x <= Size.x && InCells.y <= Size.y)) {
        return std::nullopt;
    }
    const core::UVec2 Cell{glm::min(glm::floor(InCells), Size - 1.0f)};
    const core::Vec2 InCell = InCells - core::Vec2{Cell};

    // The cell is cut from its lowest X and Z to its highest.
    const bool TowardX = InCell.x > InCell.y;
    const core::UVec2 Side = TowardX ? core::UVec2{Cell.x + 1u, Cell.y} : core::UVec2{Cell.x, Cell.y + 1u};
    const std::array<core::UVec2, 3> Corners{Cell, Side, Cell + 1u};
    const std::array<f32, 3> Weights{
        1.0f - std::max(InCell.x, InCell.y),
        std::abs(InCell.x - InCell.y),
        std::min(InCell.x, InCell.y),
    };

    TerrainSample Sample{};
    core::Vec3 Normal{0.0f};
    for (usize Index = 0; Index < Corners.size(); ++Index) {
        const core::UVec2 Corner = Corners.at(Index);
        const f32 Weight = Weights.at(Index);
        Sample.HeightM += Weight * TerrainHeightM(Terrain, Corner.x, Corner.y);
        Normal += Weight * TerrainCornerNormal(Terrain, Corner.x, Corner.y);
        const u32 Packed = Terrain.LayerWeightsRgba8[SampleIndex(Terrain, Corner.x, Corner.y)];
        for (u32 Layer = 0; Layer < TerrainLayerCount; ++Layer) {
            Sample.LayerWeights.at(Layer) += Weight * static_cast<f32>((Packed >> (8u * Layer)) & 0xFFu);
        }
    }
    Sample.Normal = glm::normalize(Normal);
    f32 Sum = 0.0f;
    for (const f32 LayerWeight : Sample.LayerWeights) {
        Sum += LayerWeight;
    }
    for (f32& LayerWeight : Sample.LayerWeights) {
        LayerWeight = Sum > 0.0f ? LayerWeight / Sum : 0.0f;
    }
    if (Sum <= 0.0f) {
        Sample.LayerWeights.front() = 1.0f;
    }
    return Sample;
}

}  // namespace plana::asset
