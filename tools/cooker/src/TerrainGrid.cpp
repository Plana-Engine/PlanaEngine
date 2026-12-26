#include "TerrainGrid.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <optional>

#include "CookerFiles.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/ByteIo.h"
#include "plana/platform/FileSystem.h"

namespace plana::cooker {

namespace {

constexpr u64 MaxCells = 16'000'000;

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

}  // namespace

core::Result<CookedTerrain> LoadCookedTerrain(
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

core::Result<WaterTerrain> MeasureTerrain(std::span<const core::Vec3> Triangles, f32 CellSizeM) {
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

}  // namespace plana::cooker
