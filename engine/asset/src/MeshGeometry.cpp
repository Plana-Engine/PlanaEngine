#include "plana/asset/MeshGeometry.h"

#include <span>
#include <utility>

#include "plana/asset/BuiltinPrimitives.h"

namespace plana::asset {

namespace {

void AddMesh(
    AssetManager& Assets,
    const std::string& MeshAssetPath,
    const core::Mat4& ToModel,
    MeshGeometry& OutGeometry
) {
    MeshLease Lease = Assets.LoadMeshSync(MeshAssetPath);
    if (const MeshAssetPtr MeshData = Assets.TryGetMesh(Lease.Get()); MeshData != nullptr) {
        const u32 FirstVertex = static_cast<u32>(OutGeometry.Positions.size());
        for (const PbrStaticVertex& Vertex : MeshData->Vertices) {
            const core::Vec3 Position{Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]};
            OutGeometry.Positions.emplace_back(ToModel * core::Vec4(Position, 1.0f));
        }
        for (const SubmeshBinaryDescription& Submesh : MeshData->Submeshes) {
            const MeshLodSliceBinary& Finest = Submesh.Lods[0];
            for (const u32 Index : std::span(MeshData->Indices).subspan(Finest.FirstIndex, Finest.IndexCount)) {
                OutGeometry.Indices.push_back(FirstVertex + Submesh.BaseVertex + Index);
            }
        }
    }
    OutGeometry.Leases.push_back(std::move(Lease));
}

}  // namespace

MeshGeometry LoadMeshGeometry(AssetManager* Assets, const std::string& MeshAssetPath) {
    MeshGeometry Geometry;
    if (MeshAssetPath.empty()) {
        return Geometry;
    }
    if (IsBuiltinPrimitiveMeshPath(MeshAssetPath)) {
        BuiltinPrimitiveMesh Primitive = BuildBuiltinPrimitiveMesh(MeshAssetPath);
        Geometry.Positions.reserve(Primitive.Vertices.size());
        for (const BuiltinPrimitiveVertex& Vertex : Primitive.Vertices) {
            Geometry.Positions.push_back(Vertex.Position);
        }
        Geometry.Indices = std::move(Primitive.Indices);
        return Geometry;
    }
    if (Assets == nullptr) {
        return Geometry;
    }
    const CookedModelEntry* const Model = Assets->FindCookedModel(MeshAssetPath);
    if (Model == nullptr || Model->Nodes.empty()) {
        AddMesh(*Assets, MeshAssetPath, core::Mat4{1.0f}, Geometry);
        return Geometry;
    }
    for (const CookedModelNodeDescription& Node : Model->Nodes) {
        if (!Node.MeshLogicalPath.empty()) {
            AddMesh(*Assets, Node.MeshLogicalPath, Node.LocalToModel, Geometry);
        }
    }
    return Geometry;
}

}  // namespace plana::asset
