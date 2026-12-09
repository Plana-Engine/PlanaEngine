#include "plana/render/ProceduralGeometry.h"

#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Assert.h"

namespace plana::render {

namespace {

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
static_assert(BuiltinMeshes.size() == RenderMeshKindCount, "every RenderMeshKind is a built-in primitive");

}  // namespace

ProceduralGeometryAtlas BuildProceduralGeometryAtlas() {
    ProceduralGeometryAtlas Atlas{};
    Atlas.Vertices.reserve(2048);
    Atlas.Indices.reserve(10240);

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
