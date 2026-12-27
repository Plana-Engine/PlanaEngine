#include "TerrainMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::render_extract {

namespace {

constexpr u32 Cells = asset::TerrainTileCells;
constexpr u32 Corners = Cells + 1u;

// The heights of one tile and where they are.
struct TileView {
    const asset::TerrainAssetData& Terrain;
    core::UVec2 First;

    [[nodiscard]] f32 HeightM(u32 X, u32 Z) const noexcept {
        return asset::TerrainHeightM(Terrain, First.x + X, First.y + Z);
    }

    [[nodiscard]] asset::PbrStaticVertex MakeVertex(u32 X, u32 Z, f32 LoweredM) const noexcept {
        const core::UVec2 Corner = First + core::UVec2{X, Z};
        const core::Vec3 Position = asset::TerrainCornerM(Terrain, Corner.x, Corner.y);
        const core::Vec3 Normal = asset::TerrainCornerNormal(Terrain, Corner.x, Corner.y);
        const core::Vec3 Tangent = glm::normalize(core::Vec3{Normal.y, -Normal.x, 0.0f});
        const core::Vec2 Uv = (core::Vec2{Corner} + 0.5f) /
            core::Vec2{core::UVec2{Terrain.Header.SampleCountX, Terrain.Header.SampleCountZ}};
        return asset::PbrStaticVertex{
            .Position = {Position.x, Position.y - LoweredM, Position.z},
            .Normal = {Normal.x, Normal.y, Normal.z},
            .Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f},
            .Uv0 = {Uv.x, Uv.y},
        };
    }
};

// How far a corner that a level leaves out lies from the triangle drawn in its place.
[[nodiscard]] f32 MeasureLodErrorM(const TileView& Tile, u32 Step) {
    f32 LargestM = 0.0f;
    for (u32 Z = 0; Z < Corners; ++Z) {
        for (u32 X = 0; X < Corners; ++X) {
            const core::UVec2 Cell = glm::min(core::UVec2{X, Z} / Step, core::UVec2{Cells / Step - 1u}) * Step;
            const core::Vec2 In = core::Vec2{core::UVec2{X, Z} - Cell} / static_cast<f32>(Step);
            const f32 Side = In.x > In.y ? Tile.HeightM(Cell.x + Step, Cell.y) : Tile.HeightM(Cell.x, Cell.y + Step);
            const f32 DrawnM = (1.0f - std::max(In.x, In.y)) * Tile.HeightM(Cell.x, Cell.y) +
                std::abs(In.x - In.y) * Side + std::min(In.x, In.y) * Tile.HeightM(Cell.x + Step, Cell.y + Step);
            LargestM = std::max(LargestM, std::abs(DrawnM - Tile.HeightM(X, Z)));
        }
    }
    return LargestM;
}

[[nodiscard]] constexpr u32 CornerIndex(u32 X, u32 Z) noexcept {
    return Z * Corners + X;
}

// The corners along the edge of a tile, counterclockwise seen from above. Edge is 0 to 3.
[[nodiscard]] constexpr core::UVec2 EdgeCorner(u32 Edge, u32 Along) noexcept {
    switch (Edge) {
        case 0:
            return {0u, Along};
        case 1:
            return {Along, Cells};
        case 2:
            return {Cells, Cells - Along};
        default:
            return {Cells - Along, 0u};
    }
}

[[nodiscard]] constexpr u32 SkirtIndex(u32 Edge, u32 Along) noexcept {
    return Corners * (Corners + Edge) + Along;
}

void AppendLevel(std::vector<u32>& Indices, u32 Step) {
    for (u32 Z = 0; Z < Cells; Z += Step) {
        for (u32 X = 0; X < Cells; X += Step) {
            const u32 Lowest = CornerIndex(X, Z);
            const u32 Highest = CornerIndex(X + Step, Z + Step);
            Indices.insert(
                Indices.end(),
                {Lowest, CornerIndex(X, Z + Step), Highest, Lowest, Highest, CornerIndex(X + Step, Z)}
            );
        }
    }
    for (u32 Edge = 0; Edge < 4u; ++Edge) {
        for (u32 Along = 0; Along < Cells; Along += Step) {
            const core::UVec2 From = EdgeCorner(Edge, Along);
            const core::UVec2 To = EdgeCorner(Edge, Along + Step);
            const u32 Top = CornerIndex(From.x, From.y);
            const u32 NextTop = CornerIndex(To.x, To.y);
            const u32 Bottom = SkirtIndex(Edge, Along);
            const u32 NextBottom = SkirtIndex(Edge, Along + Step);
            Indices.insert(Indices.end(), {Top, Bottom, NextBottom, Top, NextBottom, NextTop});
        }
    }
}

void MeasureBounds(asset::MeshAssetData& Mesh) {
    core::Vec3 Low{std::numeric_limits<f32>::max()};
    core::Vec3 High{std::numeric_limits<f32>::lowest()};
    for (const asset::PbrStaticVertex& Vertex : Mesh.Vertices) {
        const core::Vec3 Position{Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]};
        Low = glm::min(Low, Position);
        High = glm::max(High, Position);
    }
    const core::Vec3 Center = 0.5f * (Low + High);
    Mesh.Header.BoundsMin = {Low.x, Low.y, Low.z};
    Mesh.Header.BoundsMax = {High.x, High.y, High.z};
    Mesh.Header.BoundingSphere = {Center.x, Center.y, Center.z, glm::length(High - Center)};
}

// Half the size of Larger, each texel the mean of the four it covers.
[[nodiscard]] asset::TextureMipPayload HalveMip(const asset::TextureMipPayload& Larger) {
    asset::TextureMipPayload Mip{
        .MipLevel = Larger.MipLevel + 1u,
        .Width = std::max(Larger.Width / 2u, 1u),
        .Height = std::max(Larger.Height / 2u, 1u),
    };
    Mip.Pixels.reserve(4u * static_cast<usize>(Mip.Width) * Mip.Height);
    const auto Read = [&Larger](u32 X, u32 Y, u32 Channel) {
        const usize Texel =
            static_cast<usize>(std::min(Y, Larger.Height - 1u)) * Larger.Width + std::min(X, Larger.Width - 1u);
        return static_cast<u32>(Larger.Pixels[4u * Texel + Channel]);
    };
    for (u32 Y = 0; Y < Mip.Height; ++Y) {
        for (u32 X = 0; X < Mip.Width; ++X) {
            for (u32 Channel = 0; Channel < 4u; ++Channel) {
                const u32 Sum = Read(2u * X, 2u * Y, Channel) + Read(2u * X + 1u, 2u * Y, Channel) +
                    Read(2u * X, 2u * Y + 1u, Channel) + Read(2u * X + 1u, 2u * Y + 1u, Channel);
                Mip.Pixels.push_back(static_cast<u8>((Sum + 2u) / 4u));
            }
        }
    }
    return Mip;
}

}  // namespace

asset::MeshAssetData MakeTerrainTile(
    const asset::TerrainAssetData& Terrain,
    core::UVec2 Tile,
    std::string MaterialPath
) {
    const TileView View{.Terrain = Terrain, .First = Tile * Cells};
    std::array<f32, asset::MaxMeshLods> ErrorsM{};
    for (u32 Lod = 1; Lod < asset::MaxMeshLods; ++Lod) {
        ErrorsM.at(Lod) = std::max(MeasureLodErrorM(View, 1u << Lod), ErrorsM.at(Lod - 1u));
    }
    // The neighbor along an edge may be as far off the other way.
    const f32 SkirtM = 2.0f * ErrorsM.back() + 0.05f * Terrain.Header.CellSizeM;

    asset::MeshAssetData Mesh{};
    Mesh.MaterialSlotPaths = {std::move(MaterialPath)};
    Mesh.Vertices.reserve(static_cast<usize>(Corners) * (Corners + 4u));
    for (u32 Z = 0; Z < Corners; ++Z) {
        for (u32 X = 0; X < Corners; ++X) {
            Mesh.Vertices.push_back(View.MakeVertex(X, Z, 0.0f));
        }
    }
    for (u32 Edge = 0; Edge < 4u; ++Edge) {
        for (u32 Along = 0; Along < Corners; ++Along) {
            const core::UVec2 Corner = EdgeCorner(Edge, Along);
            Mesh.Vertices.push_back(View.MakeVertex(Corner.x, Corner.y, SkirtM));
        }
    }
    MeasureBounds(Mesh);

    asset::SubmeshBinaryDescription Submesh{
        .VertexCount = static_cast<u32>(Mesh.Vertices.size()),
        .LodCount = asset::MaxMeshLods,
        .BoundsMin = Mesh.Header.BoundsMin,
        .BoundsMax = Mesh.Header.BoundsMax,
        .BoundingSphere = Mesh.Header.BoundingSphere,
    };
    const f32 LongestSideM = std::max(
        {Submesh.BoundsMax[0] - Submesh.BoundsMin[0],
         Submesh.BoundsMax[1] - Submesh.BoundsMin[1],
         Submesh.BoundsMax[2] - Submesh.BoundsMin[2]}
    );
    for (u32 Lod = 0; Lod < asset::MaxMeshLods; ++Lod) {
        const auto First = static_cast<u32>(Mesh.Indices.size());
        AppendLevel(Mesh.Indices, 1u << Lod);
        Submesh.Lods.at(Lod) = {
            .FirstIndex = First,
            .IndexCount = static_cast<u32>(Mesh.Indices.size()) - First,
            .SimplifyErrorRelative = ErrorsM.at(Lod) / LongestSideM,
        };
    }
    Mesh.Submeshes.push_back(Submesh);
    Mesh.Header.TotalVertexCount = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Header.TotalIndexCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Header.SubmeshCount = 1u;
    return Mesh;
}

bool IsSameTerrainTile(const asset::TerrainAssetData& Before, const asset::TerrainAssetData& After, core::UVec2 Tile) {
    // The normals along the edge of a tile depend on the corners one cell further out.
    const core::UVec2 First = glm::max(Tile * Cells, core::UVec2{1u}) - 1u;
    const core::UVec2 End =
        glm::min((Tile + 1u) * Cells + 2u, core::UVec2{After.Header.SampleCountX, After.Header.SampleCountZ});
    for (u32 Z = First.y; Z < End.y; ++Z) {
        const auto Row = static_cast<std::ptrdiff_t>(static_cast<usize>(Z) * After.Header.SampleCountX);
        if (!std::equal(
                After.Heights.begin() + Row + First.x,
                After.Heights.begin() + Row + End.x,
                Before.Heights.begin() + Row + First.x
            )) {
            return false;
        }
    }
    return true;
}

asset::TextureAssetData MakeTerrainWeightsTexture(const asset::TerrainAssetData& Terrain) {
    asset::TextureMipPayload Mip{.Width = Terrain.Header.SampleCountX, .Height = Terrain.Header.SampleCountZ};
    Mip.Pixels.reserve(4u * Terrain.LayerWeightsRgba8.size());
    for (const u32 Weights : Terrain.LayerWeightsRgba8) {
        for (u32 Layer = 0; Layer < asset::TerrainLayerCount; ++Layer) {
            Mip.Pixels.push_back(static_cast<u8>((Weights >> (8u * Layer)) & 0xFFu));
        }
    }
    asset::TextureAssetData Texture{};
    Texture.Mips.push_back(std::move(Mip));
    while (Texture.Mips.back().Width > 1u || Texture.Mips.back().Height > 1u) {
        Texture.Mips.push_back(HalveMip(Texture.Mips.back()));
    }
    Texture.Header.Width = Terrain.Header.SampleCountX;
    Texture.Header.Height = Terrain.Header.SampleCountZ;
    Texture.Header.MipLevels = static_cast<u32>(Texture.Mips.size());
    Texture.Header.PixelFormat = asset::CookedPixelFormat::RGBA8Unorm;
    Texture.Header.IsSrgb = 0u;
    return Texture;
}

asset::MaterialAssetData MakeTerrainMaterial(
    const landscape::TerrainComponent& Terrain,
    std::string WeightsTexturePath
) {
    // The shader tells places apart up to 1024 m and shows each picture at 3/4 of its rate as well.
    constexpr f32 PatternPeriodM = 256.0f;
    asset::MaterialAssetData Material{};
    Material.TexturePaths[asset::MaterialTextureSlot::Custom] = std::move(WeightsTexturePath);
    Material.CustomShaderPath = "engine://shaders/TerrainSurface.slang";
    const usize LayerCount = std::min(Terrain.Layers.size(), Material.LayerMaterialPaths.size());
    for (usize Index = 0; Index < LayerCount; ++Index) {
        const landscape::TerrainLayer& Layer = Terrain.Layers[Index];
        const f32 Repeats =
            std::max(std::round(PatternPeriodM / std::max(Layer.TileSizeM, landscape::MinTerrainLayerTileSizeM)), 1.0f);
        Material.LayerMaterialPaths.at(Index) = Layer.MaterialAssetPath.GetPath();
        Material.Description.CustomParams.at(Index) = PatternPeriodM / Repeats;
    }
    return Material;
}

}  // namespace plana::render_extract
