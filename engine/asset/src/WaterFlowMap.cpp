#include "plana/asset/WaterFlowMap.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"

namespace plana::asset {

namespace {

bool IsFinite(const WaterFlowCell& Cell) {
    return std::isfinite(Cell.SurfaceHeightM) && std::isfinite(Cell.DepthM) && std::isfinite(Cell.VelocityXMps) &&
        std::isfinite(Cell.VelocityZMps) && std::isfinite(Cell.Foam);
}

}  // namespace

core::Result<WaterFlowMap> ReadWaterFlowMap(std::span<const u8> ContainerBytes) {
    const core::Result<AssetContainerDirectory> Directory = ParseAssetContainerDirectory(ContainerBytes);
    if (!Directory) {
        return core::Fail(Directory.error().WithContext("water flow map"));
    }
    if (Directory->Header.Kind != AssetKind::WaterFlow) {
        return core::Fail(core::ErrorCode::InvalidData, "water flow map: the file holds another kind of asset");
    }
    const std::optional<WaterFlowHeaderBinaryDescription> Header = core::ReadPod<WaterFlowHeaderBinaryDescription>(
        FindChunkBytes(ContainerBytes, *Directory, ChunkWaterFlowHeader)
    );
    WaterFlowMap Map{};
    if (!Header || !core::ReadPodArray(FindChunkBytes(ContainerBytes, *Directory, ChunkWaterFlowCells), Map.Cells)) {
        return core::Fail(core::ErrorCode::InvalidData, "water flow map: the header or the cells are cut short");
    }
    Map.Header = *Header;
    const bool HeaderIsUsable = Header->CellCountX > 0u && Header->CellCountZ > 0u &&
        std::isfinite(Header->CellSizeM) && Header->CellSizeM > 0.0f && std::isfinite(Header->MinXM) &&
        std::isfinite(Header->MinZM);
    if (!HeaderIsUsable || static_cast<u64>(Header->CellCountX) * Header->CellCountZ != Map.Cells.size() ||
        !std::ranges::all_of(Map.Cells, IsFinite)) {
        return core::Fail(core::ErrorCode::InvalidData, "water flow map: the cells do not match the header");
    }
    return Map;
}

std::optional<WaterFlowSample> SampleWaterFlow(const WaterFlowMap& Map, const core::Vec2& PositionXzM) {
    const WaterFlowHeaderBinaryDescription& Header = Map.Header;
    const f32 CellX = (PositionXzM.x - Header.MinXM) / Header.CellSizeM;
    const f32 CellZ = (PositionXzM.y - Header.MinZM) / Header.CellSizeM;
    if (!(CellX >= 0.0f && CellZ >= 0.0f && CellX < static_cast<f32>(Header.CellCountX) &&
          CellZ < static_cast<f32>(Header.CellCountZ))) {
        return std::nullopt;
    }
    const auto CellAt = [&](i64 X, i64 Z) -> const WaterFlowCell& {
        const auto ClampedX = static_cast<usize>(std::clamp<i64>(X, 0, static_cast<i64>(Header.CellCountX) - 1));
        const auto ClampedZ = static_cast<usize>(std::clamp<i64>(Z, 0, static_cast<i64>(Header.CellCountZ) - 1));
        return Map.Cells[ClampedZ * Header.CellCountX + ClampedX];
    };
    if (CellAt(static_cast<i64>(CellX), static_cast<i64>(CellZ)).DepthM <= 0.0f) {
        return std::nullopt;
    }

    // Blends the four nearest cell centers, leaving dry ones out: their height is the bank, not the water.
    const f32 LowX = std::floor(CellX - 0.5f);
    const f32 LowZ = std::floor(CellZ - 0.5f);
    const f32 BlendX = CellX - 0.5f - LowX;
    const f32 BlendZ = CellZ - 0.5f - LowZ;
    WaterFlowSample Sum{};
    f32 WetWeight = 0.0f;
    for (const auto& [OffsetX, WeightX] : {std::pair{0, 1.0f - BlendX}, std::pair{1, BlendX}}) {
        for (const auto& [OffsetZ, WeightZ] : {std::pair{0, 1.0f - BlendZ}, std::pair{1, BlendZ}}) {
            const WaterFlowCell& Cell = CellAt(static_cast<i64>(LowX) + OffsetX, static_cast<i64>(LowZ) + OffsetZ);
            const f32 Weight = Cell.DepthM > 0.0f ? WeightX * WeightZ : 0.0f;
            Sum.SurfaceHeightM += Weight * Cell.SurfaceHeightM;
            Sum.DepthM += Weight * Cell.DepthM;
            Sum.VelocityXzMps += Weight * core::Vec2{Cell.VelocityXMps, Cell.VelocityZMps};
            Sum.Foam += Weight * Cell.Foam;
            WetWeight += Weight;
        }
    }
    return WaterFlowSample{
        .SurfaceHeightM = Sum.SurfaceHeightM / WetWeight,
        .DepthM = Sum.DepthM / WetWeight,
        .VelocityXzMps = Sum.VelocityXzMps / WetWeight,
        .Foam = Sum.Foam / WetWeight,
    };
}

std::optional<RiverBanks> FindRiverBanks(const WaterFlowMap& Map) {
    constexpr f32 Dry = std::numeric_limits<f32>::lowest();
    f32 LowestM = std::numeric_limits<f32>::max();
    f32 HighestM = Dry;
    std::vector<f32> WetHeightsM;
    WetHeightsM.reserve(Map.Cells.size());
    for (const WaterFlowCell& Cell : Map.Cells) {
        const bool Wet = Cell.DepthM > 0.0f;
        WetHeightsM.push_back(Wet ? Cell.SurfaceHeightM : Dry);
        if (Wet) {
            LowestM = std::min(LowestM, Cell.SurfaceHeightM - Cell.DepthM);
            HighestM = std::max(HighestM, Cell.SurfaceHeightM);
        }
    }
    if (HighestM == Dry) {
        return std::nullopt;
    }
    // Once from the first cell to the last and once back carries the heights over all dry cells.
    const i64 CountX = Map.Header.CellCountX;
    const i64 CountZ = Map.Header.CellCountZ;
    constexpr f32 FallPerM = 0.25f;
    const f32 StraightM = Map.Header.CellSizeM * FallPerM;
    const f32 AslantM = StraightM * std::numbers::sqrt2_v<f32>;
    const auto Carry = [&](i64 X, i64 Z, i64 Back) {
        const auto IndexOf = [CountX](i64 AtX, i64 AtZ) {
            return static_cast<usize>((AtZ * CountX) + AtX);
        };
        if (Map.Cells[IndexOf(X, Z)].DepthM > 0.0f) {
            return;
        }
        f32& HeightM = WetHeightsM[IndexOf(X, Z)];
        const auto From = [&](i64 AtX, i64 AtZ, f32 LowerM) {
            if (AtX >= 0 && AtZ >= 0 && AtX < CountX && AtZ < CountZ) {
                HeightM = std::max(HeightM, WetHeightsM[IndexOf(AtX, AtZ)] - LowerM);
            }
        };
        From(X - Back, Z, StraightM);
        From(X, Z - Back, StraightM);
        From(X - 1, Z - Back, AslantM);
        From(X + 1, Z - Back, AslantM);
    };
    for (i64 Z = 0; Z < CountZ; ++Z) {
        for (i64 X = 0; X < CountX; ++X) {
            Carry(X, Z, 1);
        }
    }
    for (i64 Z = CountZ - 1; Z >= 0; --Z) {
        for (i64 X = CountX - 1; X >= 0; --X) {
            Carry(X, Z, -1);
        }
    }

    constexpr f32 AboveWaterM = 0.5f;  // more than the ground stays wet
    const f32 TopM = HighestM + AboveWaterM;
    for (f32& HeightM : WetHeightsM) {
        HeightM = ((HeightM - LowestM) / (TopM - LowestM) * 2.0f) - 1.0f;
    }
    const core::Vec2 SizeM = core::Vec2{static_cast<f32>(CountX), static_cast<f32>(CountZ)} * Map.Header.CellSizeM;
    return RiverBanks{
        .MinM = {Map.Header.MinXM, LowestM, Map.Header.MinZM},
        .MaxM = {Map.Header.MinXM + SizeM.x, TopM, Map.Header.MinZM + SizeM.y},
        .CellCount = {Map.Header.CellCountX, Map.Header.CellCountZ},
        .WetHeights = std::move(WetHeightsM),
    };
}

}  // namespace plana::asset
