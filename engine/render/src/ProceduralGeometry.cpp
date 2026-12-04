#include "plana/render/ProceduralGeometry.h"

#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Assert.h"

namespace plana::render {

namespace {

void AppendQuadFace(
    std::vector<StaticMeshVertex>& Vertices,
    std::vector<u32>& Indices,
    const core::Vec3& Normal,
    const core::Vec3& Color,
    const core::Vec3& P0,
    const core::Vec3& P1,
    const core::Vec3& P2,
    const core::Vec3& P3
) {
    const auto LocalBase = static_cast<u32>(Vertices.size());
    Vertices.push_back({.Position = P0, .Normal = Normal, .Color = Color, .Uv = {0.0f, 0.0f}});
    Vertices.push_back({.Position = P1, .Normal = Normal, .Color = Color, .Uv = {1.0f, 0.0f}});
    Vertices.push_back({.Position = P2, .Normal = Normal, .Color = Color, .Uv = {1.0f, 1.0f}});
    Vertices.push_back({.Position = P3, .Normal = Normal, .Color = Color, .Uv = {0.0f, 1.0f}});
    Indices.insert(
        Indices.end(),
        {LocalBase + 0, LocalBase + 1, LocalBase + 2, LocalBase + 0, LocalBase + 2, LocalBase + 3}
    );
}

MeshSlice AppendDemoCube(std::vector<StaticMeshVertex>& OutVertices, std::vector<u32>& OutIndices) {
    const auto VertexOffset = static_cast<i32>(OutVertices.size());
    const auto FirstIndex = static_cast<u32>(OutIndices.size());

    std::vector<StaticMeshVertex> LocalVertices;
    std::vector<u32> LocalIndices;
    LocalVertices.reserve(24);
    LocalIndices.reserve(36);

    // Exact golden image reference cube ([-0.8, 0.8] with per-face distinct colors).
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 0.0f, 1.0f},
        {0.95f, 0.35f, 0.32f},
        {-0.8f, -0.8f, 0.8f},
        {0.8f, -0.8f, 0.8f},
        {0.8f, 0.8f, 0.8f},
        {-0.8f, 0.8f, 0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 0.0f, -1.0f},
        {0.22f, 0.78f, 0.85f},
        {0.8f, -0.8f, -0.8f},
        {-0.8f, -0.8f, -0.8f},
        {-0.8f, 0.8f, -0.8f},
        {0.8f, 0.8f, -0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {1.0f, 0.0f, 0.0f},
        {0.30f, 0.86f, 0.48f},
        {0.8f, -0.8f, 0.8f},
        {0.8f, -0.8f, -0.8f},
        {0.8f, 0.8f, -0.8f},
        {0.8f, 0.8f, 0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {-1.0f, 0.0f, 0.0f},
        {0.96f, 0.76f, 0.25f},
        {-0.8f, -0.8f, -0.8f},
        {-0.8f, -0.8f, 0.8f},
        {-0.8f, 0.8f, 0.8f},
        {-0.8f, 0.8f, -0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 1.0f, 0.0f},
        {0.36f, 0.58f, 0.98f},
        {-0.8f, 0.8f, 0.8f},
        {0.8f, 0.8f, 0.8f},
        {0.8f, 0.8f, -0.8f},
        {-0.8f, 0.8f, -0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, -1.0f, 0.0f},
        {0.72f, 0.38f, 0.92f},
        {-0.8f, -0.8f, -0.8f},
        {0.8f, -0.8f, -0.8f},
        {0.8f, -0.8f, 0.8f},
        {-0.8f, -0.8f, 0.8f}
    );

    OutVertices.insert(OutVertices.end(), LocalVertices.begin(), LocalVertices.end());
    OutIndices.insert(OutIndices.end(), LocalIndices.begin(), LocalIndices.end());
    return MeshSlice{
        .FirstIndex = FirstIndex,
        .IndexCount = static_cast<u32>(LocalIndices.size()),
        .VertexOffset = VertexOffset,
    };
}

MeshSlice AppendBuiltinPrimitive(
    std::vector<StaticMeshVertex>& OutVertices,
    std::vector<u32>& OutIndices,
    std::string_view MeshAssetPath
) {
    const asset::BuiltinPrimitiveMesh Mesh = asset::BuildBuiltinPrimitiveMesh(MeshAssetPath);
    PLANA_VERIFY(!Mesh.Indices.empty(), "Built-in primitive key without geometry");
    const auto VertexOffset = static_cast<i32>(OutVertices.size());
    const auto FirstIndex = static_cast<u32>(OutIndices.size());
    const core::Vec3 White{1.0f, 1.0f, 1.0f};
    for (const asset::BuiltinPrimitiveVertex& Vertex : Mesh.Vertices) {
        OutVertices.push_back({.Position = Vertex.Position, .Normal = Vertex.Normal, .Color = White, .Uv = Vertex.Uv});
    }
    OutIndices.insert(OutIndices.end(), Mesh.Indices.begin(), Mesh.Indices.end());
    return MeshSlice{
        .FirstIndex = FirstIndex,
        .IndexCount = static_cast<u32>(Mesh.Indices.size()),
        .VertexOffset = VertexOffset,
    };
}

struct BuiltinMeshEntry {
    RenderMeshKind Kind = RenderMeshKind::Box;
    std::string_view MeshAssetPath;
};

constexpr std::array<BuiltinMeshEntry, 7> BuiltinMeshes = {{
    {.Kind = RenderMeshKind::Box, .MeshAssetPath = asset::BuiltinBoxMeshPath},
    {.Kind = RenderMeshKind::Sphere, .MeshAssetPath = asset::BuiltinSphereMeshPath},
    {.Kind = RenderMeshKind::Plane, .MeshAssetPath = asset::BuiltinPlaneMeshPath},
    {.Kind = RenderMeshKind::Capsule, .MeshAssetPath = asset::BuiltinCapsuleMeshPath},
    {.Kind = RenderMeshKind::Cylinder, .MeshAssetPath = asset::BuiltinCylinderMeshPath},
    {.Kind = RenderMeshKind::Cone, .MeshAssetPath = asset::BuiltinConeMeshPath},
    {.Kind = RenderMeshKind::Ramp, .MeshAssetPath = asset::BuiltinRampMeshPath},
}};
static_assert(BuiltinMeshes.size() == asset::BuiltinPrimitiveMeshPaths.size());
static_assert(BuiltinMeshes.size() + 1 == RenderMeshKindCount, "every RenderMeshKind but DemoCube is a primitive");

}  // namespace

ProceduralGeometryAtlas BuildProceduralGeometryAtlas() {
    ProceduralGeometryAtlas Atlas{};
    Atlas.Vertices.reserve(2048);
    Atlas.Indices.reserve(10240);

    Atlas.Slices[static_cast<usize>(RenderMeshKind::DemoCube)] = AppendDemoCube(Atlas.Vertices, Atlas.Indices);
    for (const BuiltinMeshEntry& Entry : BuiltinMeshes) {
        Atlas.Slices[static_cast<usize>(Entry.Kind)] =
            AppendBuiltinPrimitive(Atlas.Vertices, Atlas.Indices, Entry.MeshAssetPath);
    }
    return Atlas;
}

std::optional<RenderMeshKind> FindBuiltinMesh(std::string_view MeshAssetPath) noexcept {
    for (const BuiltinMeshEntry& Entry : BuiltinMeshes) {
        if (Entry.MeshAssetPath == MeshAssetPath) {
            return Entry.Kind;
        }
    }
    return std::nullopt;
}

}  // namespace plana::render
