#include "plana/cooker/WaterFlowCooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <utility>

#include "CookerFiles.h"
#include "WaterSurface.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"

namespace plana::cooker {

namespace {

constexpr std::string_view WaterFlowSuffix = ".water.json";
constexpr u32 BakeVersion = 2;  // raise it when the same file and terrain give another flow, so that they cook again
constexpr u64 MaxCells = 16'000'000;
constexpr usize MinCellsForCoarseStart = 10'000;
constexpr f32 MinWaterDepthM = 0.005f;  // a thinner film is left out

[[nodiscard]] bool IsPositive(f32 Value) {
    return std::isfinite(Value) && Value > 0.0f;
}

void RaiseGround(WaterTerrain& Terrain, std::span<const core::Vec3> Face) {
    const auto ToCells = [&Terrain](const core::Vec3& Corner) {
        return (core::Vec2{Corner.x, Corner.z} - Terrain.MinXzM) / Terrain.CellSizeM - 0.5f;
    };
    const core::Vec2 A = ToCells(Face[0]);
    const core::Vec2 B = ToCells(Face[1]);
    const core::Vec2 C = ToCells(Face[2]);
    const f32 Area = (B.x - A.x) * (C.y - A.y) - (C.x - A.x) * (B.y - A.y);
    if (Area == 0.0f) {
        return;  // a wall seen from above
    }
    const core::IVec2 Low = glm::max(core::IVec2{glm::ceil(glm::min(A, glm::min(B, C)))}, core::IVec2{0});
    const core::IVec2 High = glm::min(
        core::IVec2{glm::floor(glm::max(A, glm::max(B, C)))},
        core::IVec2{glm::uvec2{Terrain.CellCountX, Terrain.CellCountZ}} - 1
    );
    for (i32 Row = Low.y; Row <= High.y; ++Row) {
        for (i32 Column = Low.x; Column <= High.x; ++Column) {
            const f32 X = static_cast<f32>(Column);
            const f32 Z = static_cast<f32>(Row);
            const f32 WeightB = ((X - A.x) * (C.y - A.y) - (C.x - A.x) * (Z - A.y)) / Area;
            const f32 WeightC = ((B.x - A.x) * (Z - A.y) - (X - A.x) * (B.y - A.y)) / Area;
            constexpr f32 Slack = 1e-4f;  // a cell center on the edge between two faces belongs to both, not to neither
            if (WeightB < -Slack || WeightC < -Slack || WeightB + WeightC > 1.0f + Slack) {
                continue;
            }
            const f32 Height = Face[0].y + WeightB * (Face[1].y - Face[0].y) + WeightC * (Face[2].y - Face[0].y);
            std::optional<f32>& Ground =
                Terrain.GroundHeightsM[static_cast<usize>(Row) * Terrain.CellCountX + static_cast<usize>(Column)];
            Ground = std::max(Ground.value_or(Height), Height);
        }
    }
}

[[nodiscard]] core::Result<WaterTerrain> MeasureTerrain(std::span<const core::Vec3> Triangles, f32 CellSizeM) {
    core::Vec3 Low{std::numeric_limits<f32>::max()};
    core::Vec3 High{std::numeric_limits<f32>::lowest()};
    for (const core::Vec3& Corner : Triangles) {
        if (!core::IsFiniteVec3(Corner)) {
            return core::Fail(core::ErrorCode::InvalidData, "the terrain has a corner that is not finite");
        }
        Low = glm::min(Low, Corner);
        High = glm::max(High, Corner);
    }
    const f64 CountX = Triangles.empty() ? 0.0 : std::floor(static_cast<f64>((High.x - Low.x) / CellSizeM) + 1e-3);
    const f64 CountZ = Triangles.empty() ? 0.0 : std::floor(static_cast<f64>((High.z - Low.z) / CellSizeM) + 1e-3);
    if (CountX < 1.0 || CountZ < 1.0 || CountX * CountZ > static_cast<f64>(MaxCells)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "the terrain is {:.0f} x {:.0f} cells of {} m; it has to be 1 to {} cells in all, so change "
                "cell_size_m",
                CountX,
                CountZ,
                CellSizeM,
                MaxCells
            )
        );
    }
    WaterTerrain Terrain{
        .CellCountX = static_cast<u32>(CountX),
        .CellCountZ = static_cast<u32>(CountZ),
        .CellSizeM = CellSizeM,
        .MinXzM = core::Vec2{Low.x, Low.z},
    };
    Terrain.GroundHeightsM.resize(static_cast<usize>(Terrain.CellCountX) * Terrain.CellCountZ);
    for (usize Index = 0; Index + 2u < Triangles.size(); Index += 3u) {
        RaiseGround(Terrain, Triangles.subspan(Index, 3u));
    }
    return Terrain;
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

struct CookedTerrain {
    std::vector<core::Vec3> Triangles;
    std::string Identity;  // changes with the terrain
};

[[nodiscard]] core::Result<CookedTerrain> LoadCookedTerrain(
    const std::filesystem::path& CookedDirectory,
    const std::string& ModelKey,
    core::JobSystem& Jobs
) {
    platform::VirtualFileSystem Files;
    asset::AssetManager Assets;
    Files.Initialize();
    Files.MountDirectory("cooked", PathToUtf8(CookedDirectory), 1000);
    if (!Assets.Initialize(Files, Jobs)) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot read the cooked assets in '{}'", PathToUtf8(CookedDirectory))
        );
    }
    const asset::CookedModelEntry* const Model = Assets.FindModelPrefab(ModelKey);
    if (Model == nullptr) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("the terrain model '{}' is not in '{}'; cook it first", ModelKey, PathToUtf8(CookedDirectory))
        );
    }
    CookedTerrain Terrain{};
    for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
        const asset::MeshLease Lease = Assets.LoadMeshSync(Node.MeshLogicalPath);
        const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
        if (Mesh == nullptr) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("the terrain mesh '{}' could not be loaded", Node.MeshLogicalPath)
            );
        }
        Terrain.Identity += Mesh->ContentHash.ToString();
        Terrain.Identity += core::AsText(core::BytesOf(Node.LocalToModel));
        for (const asset::SubmeshBinaryDescription& Submesh : Mesh->Submeshes) {
            const asset::MeshLodSliceBinary& Finest = Submesh.Lods[0];
            for (u32 Offset = 0; Offset < Finest.IndexCount; ++Offset) {
                const u32 Vertex = Submesh.BaseVertex + Mesh->Indices[Finest.FirstIndex + Offset];
                const std::array<f32, 3>& Position = Mesh->Vertices[Vertex].Position;
                Terrain.Triangles.emplace_back(
                    Node.LocalToModel * core::Vec4{Position[0], Position[1], Position[2], 1.0f}
                );
            }
        }
    }
    return Terrain;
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
    return Lower.size() > WaterFlowSuffix.size() && Lower.ends_with(WaterFlowSuffix);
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
            ? "engine://water/" + FileName.substr(0, FileName.size() - WaterFlowSuffix.size())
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
