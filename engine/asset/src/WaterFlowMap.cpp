#include "plana/asset/WaterFlowMap.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"

namespace plana::asset {

namespace {

std::span<const u8> ChunkBytes(
    std::span<const u8> ContainerBytes,
    const AssetContainerDirectory& Directory,
    u32 ChunkId
) {
    const AssetChunkEntry* const Entry = FindChunkEntry(Directory.Chunks, ChunkId);
    if (Entry == nullptr || Entry->OffsetBytes > ContainerBytes.size() ||
        Entry->SizeBytes > ContainerBytes.size() - Entry->OffsetBytes) {
        return {};
    }
    return ContainerBytes.subspan(static_cast<usize>(Entry->OffsetBytes), static_cast<usize>(Entry->SizeBytes));
}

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
    const std::optional<WaterFlowHeaderBinaryDescription> Header =
        core::ReadPod<WaterFlowHeaderBinaryDescription>(ChunkBytes(ContainerBytes, *Directory, ChunkWaterFlowHeader));
    WaterFlowMap Map{};
    if (!Header || !core::ReadPodArray(ChunkBytes(ContainerBytes, *Directory, ChunkWaterFlowCells), Map.Cells)) {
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
            WetWeight += Weight;
        }
    }
    return WaterFlowSample{
        .SurfaceHeightM = Sum.SurfaceHeightM / WetWeight,
        .DepthM = Sum.DepthM / WetWeight,
        .VelocityXzMps = Sum.VelocityXzMps / WetWeight,
    };
}

}  // namespace plana::asset
