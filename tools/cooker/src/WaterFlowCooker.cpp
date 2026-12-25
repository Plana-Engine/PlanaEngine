#include "plana/cooker/WaterFlowCooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <utility>

#include "CookerFiles.h"
#include "TerrainGrid.h"
#include "WaterSurface.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"

namespace plana::cooker {

namespace {

constexpr u32 BakeVersion = 2;  // raise it when the same file and terrain give another flow, so that they cook again
constexpr usize MinCellsForCoarseStart = 10'000;
constexpr f32 MinWaterDepthM = 0.005f;  // a thinner film is left out

[[nodiscard]] bool IsPositive(f32 Value) {
    return std::isfinite(Value) && Value > 0.0f;
}

struct RiverOnGrid {
    WaterTerrain Terrain;
    SettledWaterFlow Flow;
};

// Cells of half the size take eight times as long, so a large grid starts from the river settled on cells of twice the
// size. Where that one does not settle, the grid starts dry.
[[nodiscard]] core::Result<RiverOnGrid> SettleRiver(
    const WaterFlowDescription& Description,
    std::span<const core::Vec3> Triangles,
    f32 CellSizeM,
    core::JobSystem& Jobs
) {
    core::Result<WaterTerrain> Terrain = MeasureTerrain(Triangles, CellSizeM);
    if (!Terrain) {
        return core::Fail(Terrain.error());
    }
    core::Result<WaterFlowSimulation> Simulation =
        WaterFlowSimulation::Create(*Terrain, Description.Sources, Description.ManningRoughness, Jobs);
    if (!Simulation) {
        return core::Fail(Simulation.error());
    }
    if (Terrain->GroundHeightsM.size() >= MinCellsForCoarseStart) {
        if (const core::Result<RiverOnGrid> Coarse = SettleRiver(Description, Triangles, 2.0f * CellSizeM, Jobs)) {
            Simulation->StartFrom(Coarse->Terrain, Coarse->Flow.Cells);
        }
    }
    f64 InflowCubicMPerSec = 0.0;
    for (const WaterSource& Source : Description.Sources) {
        InflowCubicMPerSec += static_cast<f64>(Source.FlowCubicMPerSec);
    }
    core::Result<SettledWaterFlow> Settled =
        SettleWaterFlow(*Simulation, InflowCubicMPerSec, static_cast<f64>(Description.MaxDurationSec));
    if (!Settled) {
        return core::Fail(Settled.error());
    }
    return RiverOnGrid{.Terrain = std::move(*Terrain), .Flow = std::move(*Settled)};
}

[[nodiscard]] core::Result<asset::SerializedAssetContainer> PackWaterFlowMap(
    const asset::WaterFlowMap& Map,
    const core::Uuid& SourceHash
) {
    const std::array<asset::AssetChunkWriteInput, 2> Chunks = {{
        {.ChunkId = asset::ChunkWaterFlowHeader, .Payload = core::BytesOf(Map.Header)},
        {.ChunkId = asset::ChunkWaterFlowCells, .Payload = core::BytesOfArray(Map.Cells)},
    }};
    return asset::SerializeAssetContainer(asset::AssetKind::WaterFlow, SourceHash, Chunks);
}

}  // namespace

bool IsWaterFlowFileName(std::string_view FileName) {
    const std::string Lower = ToLowerAscii(FileName);
    return Lower.size() > core::WaterFlowFileSuffix.size() && Lower.ends_with(core::WaterFlowFileSuffix);
}

core::Result<WaterFlowDescription> ParseWaterFlowDescription(std::string_view JsonText) {
    const core::Result<core::Json> Root = core::Json::Parse(JsonText);
    if (!Root) {
        return core::Fail(Root.error());
    }
    WaterFlowDescription Description{};
    core::JsonObjectReader Reader(*Root, "water flow");
    Reader.ReadRequired("terrain", Description.Terrain);
    Reader.ReadRequired("cell_size_m", Description.CellSizeM);
    Reader.Read("manning_roughness", Description.ManningRoughness);
    Reader.Read("max_duration_sec", Description.MaxDurationSec);
    Reader.ReadArray("sources", Description.Sources, [](core::JsonObjectReader& Item, WaterSource& Source) {
        Item.ReadRequired("position_xz_m", Source.PositionXzM);
        Item.ReadRequired("radius_m", Source.RadiusM);
        Item.ReadRequired("flow_cubic_m_per_sec", Source.FlowCubicMPerSec);
        if (!Item.HasError() && !(IsPositive(Source.RadiusM) && IsPositive(Source.FlowCubicMPerSec))) {
            Item.Fail("flow_cubic_m_per_sec", "and radius_m must be above 0");
        }
    });
    if (!Reader.HasError() && Description.Sources.empty()) {
        Reader.Fail("sources", "needs at least one place where water rises");
    }
    if (!Reader.HasError() && !(IsPositive(Description.CellSizeM) && IsPositive(Description.MaxDurationSec))) {
        Reader.Fail("cell_size_m", "and max_duration_sec must be above 0");
    }
    if (!Reader.HasError() && !(std::isfinite(Description.ManningRoughness) && Description.ManningRoughness >= 0.0f)) {
        Reader.Fail("manning_roughness", "must not be negative");
    }
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    return Description;
}

core::Result<BakedWaterFlow> BakeWaterFlow(
    const WaterFlowDescription& Description,
    std::span<const core::Vec3> Triangles,
    core::JobSystem& Jobs
) {
    const core::Result<RiverOnGrid> River = SettleRiver(Description, Triangles, Description.CellSizeM, Jobs);
    if (!River) {
        return core::Fail(River.error());
    }
    const WaterTerrain& Terrain = River->Terrain;
    const SettledWaterFlow& Settled = River->Flow;

    BakedWaterFlow Baked{
        .Map =
            {.Header =
                 {.CellCountX = Terrain.CellCountX,
                  .CellCountZ = Terrain.CellCountZ,
                  .CellSizeM = Terrain.CellSizeM,
                  .MinXM = Terrain.MinXzM.x,
                  .MinZM = Terrain.MinXzM.y},
             .Cells = {}},
        .SimulatedSec = Settled.SimulatedSec,
    };
    Baked.Map.Cells.reserve(Settled.Cells.size());
    for (usize Index = 0; Index < Settled.Cells.size(); ++Index) {
        const WaterAverageCell& Average = Settled.Cells[Index];
        asset::WaterFlowCell Cell{.SurfaceHeightM = Terrain.GroundHeightsM[Index].value_or(0.0f)};
        if (Average.DepthM >= MinWaterDepthM) {
            Cell.SurfaceHeightM += Average.DepthM;
            Cell.DepthM = Average.DepthM;
            Cell.VelocityXMps = Average.DischargeXzSquareMPerSec.x / Average.DepthM;
            Cell.VelocityZMps = Average.DischargeXzSquareMPerSec.y / Average.DepthM;
        }
        Baked.Map.Cells.push_back(Cell);
    }
    SpreadFoam(Baked.Map);
    return Baked;
}

core::Result<WaterFlowCookSummary> CookWaterFlowFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const WaterFlowCookOptions& Options
) {
    const std::filesystem::path InPath = Utf8ToPath(InputPhysicalPath);
    const std::string FileName = PathToUtf8(InPath.filename());
    WaterFlowCookSummary Summary{
        .LogicalKey = Options.LogicalKey.empty()
            ? "engine://water/" + FileName.substr(0, FileName.size() - core::WaterFlowFileSuffix.size())
            : Options.LogicalKey,
    };
    Summary.SurfaceMeshKey = Summary.LogicalKey + "/surface";
    if (!HasContentRoot(Summary.LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Summary.LogicalKey));
    }
    const core::Result<std::vector<u8>> Text = platform::ReadFileBytes(InPath);
    if (!Text) {
        return core::Fail(Text.error());
    }
    const core::Result<WaterFlowDescription> Description = ParseWaterFlowDescription(core::AsText(*Text));
    if (!Description) {
        return core::Fail(Description.error());
    }

    core::JobSystem Jobs;
    Jobs.Initialize();
    const std::filesystem::path OutputDirectory = Utf8ToPath(OutputCookedPhysicalDirectory);
    const core::Result<CookedTerrain> Terrain = LoadCookedTerrain(OutputDirectory, Description->Terrain, Jobs);
    if (!Terrain) {
        return core::Fail(Terrain.error());
    }
    const std::string Source = std::format("water flow {}\n{}{}", BakeVersion, core::AsText(*Text), Terrain->Identity);
    const core::Uuid SourceHash = asset::ComputeContentHash128(core::TextBytes(Source));
    if (!Options.ForceRecook) {
        std::optional<std::string> CookedPath =
            FindCookedPathMadeFrom(OutputDirectory, Summary.LogicalKey, asset::AssetKind::WaterFlow, SourceHash);
        if (CookedPath &&
            FindCookedPathMadeFrom(OutputDirectory, Summary.SurfaceMeshKey, asset::AssetKind::Mesh, SourceHash)) {
            Summary.SkippedUpToDate = true;
            Summary.CookedRelativePath = std::move(*CookedPath);
            Summary.ManifestPath = PathToUtf8(ManifestPathIn(OutputDirectory));
            return Summary;
        }
    }

    const core::Result<BakedWaterFlow> Baked = BakeWaterFlow(*Description, Terrain->Triangles, Jobs);
    if (!Baked) {
        return core::Fail(Baked.error());
    }
    const core::Result<asset::SerializedAssetContainer> Container = PackWaterFlowMap(Baked->Map, SourceHash);
    if (!Container) {
        return core::Fail(Container.error());
    }
    const core::Result<CookedMesh> Surface = CookMeshData(MakeWaterSurfaceMesh(Baked->Map), SourceHash, true);
    if (!Surface) {
        return core::Fail(Surface.error().WithContext("water surface"));
    }
    const core::Result<CookedFile> WrittenSurface = WriteCookedAsset(
        OutputDirectory,
        Summary.SurfaceMeshKey,
        asset::AssetKind::Mesh,
        Surface->ContentHash,
        Surface->ContainerBytes,
        Options.ForceRecook
    );
    if (!WrittenSurface) {
        return core::Fail(WrittenSurface.error());
    }
    const core::Result<CookedFile> Written = WriteCookedAsset(
        OutputDirectory,
        Summary.LogicalKey,
        asset::AssetKind::WaterFlow,
        Container->ContentHash,
        Container->Bytes,
        Options.ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.CookedRelativePath = Written->CookedRelativePath;
    Summary.ManifestPath = Written->ManifestPath;
    Summary.CellCountX = Baked->Map.Header.CellCountX;
    Summary.CellCountZ = Baked->Map.Header.CellCountZ;
    Summary.SimulatedSec = Baked->SimulatedSec;
    return Summary;
}

}  // namespace plana::cooker
