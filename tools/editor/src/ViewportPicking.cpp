#include "ViewportPicking.h"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

// The ray in the space the positions are in; distances stay those of the world ray.
struct LocalRay {
    core::Vec3 Origin{0.0f, 0.0f, 0.0f};
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
};

constexpr f32 Missed = std::numeric_limits<f32>::max();

// Moller-Trumbore, hitting both sides.
f32 FindTriangleHit(const LocalRay& Ray, const core::Vec3& A, const core::Vec3& B, const core::Vec3& C) noexcept {
    const core::Vec3 Edge1 = B - A;
    const core::Vec3 Edge2 = C - A;
    const core::Vec3 P = glm::cross(Ray.Direction, Edge2);
    const f32 Determinant = glm::dot(Edge1, P);
    if (Determinant == 0.0f) {
        return Missed;
    }
    const core::Vec3 FromA = Ray.Origin - A;
    const f32 U = glm::dot(FromA, P) / Determinant;
    const core::Vec3 Q = glm::cross(FromA, Edge1);
    const f32 V = glm::dot(Ray.Direction, Q) / Determinant;
    const f32 Distance = glm::dot(Edge2, Q) / Determinant;
    const bool Inside = U >= 0.0f && V >= 0.0f && U + V <= 1.0f;
    return Inside && Distance > 0.0f ? Distance : Missed;
}

f32 FindNearestHit(
    const LocalRay& Ray,
    std::span<const core::Vec3> Positions,
    std::span<const u32> Indices,
    usize BaseVertex
) noexcept {
    f32 Nearest = Missed;
    for (usize Index = 0; Index + 2 < Indices.size(); Index += 3) {
        const usize A = BaseVertex + Indices[Index];
        const usize B = BaseVertex + Indices[Index + 1];
        const usize C = BaseVertex + Indices[Index + 2];
        if (std::max({A, B, C}) < Positions.size()) {
            Nearest = std::min(Nearest, FindTriangleHit(Ray, Positions[A], Positions[B], Positions[C]));
        }
    }
    return Nearest;
}

bool HitsSphere(const LocalRay& Ray, const core::Vec3& Center, f32 RadiusM) noexcept {
    const core::Vec3 Offset = Center - Ray.Origin;
    const f32 LengthSquared = glm::dot(Ray.Direction, Ray.Direction);
    if (LengthSquared <= 0.0f) {
        return false;
    }
    const f32 Along = std::max(0.0f, glm::dot(Offset, Ray.Direction) / LengthSquared);
    const core::Vec3 Nearest = Offset - (Ray.Direction * Along);
    return glm::dot(Nearest, Nearest) <= RadiusM * RadiusM;
}

core::Vec3 PositionOf(const asset::PbrStaticVertex& Vertex) noexcept {
    return {Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]};
}

std::vector<core::Vec3> PosePositions(const asset::MeshAssetData& Mesh, std::span<const core::Mat4> Bones) {
    std::vector<core::Vec3> Positions;
    Positions.reserve(Mesh.Vertices.size());
    const bool Skinned = Mesh.HasSkinning() && !Bones.empty();
    for (usize Index = 0; Index < Mesh.Vertices.size(); ++Index) {
        const core::Vec3 Rest = PositionOf(Mesh.Vertices[Index]);
        if (!Skinned) {
            Positions.push_back(Rest);
            continue;
        }
        const asset::SkinnedVertexBinary& Skin = Mesh.SkinVertices[Index];
        core::Vec4 Posed{0.0f, 0.0f, 0.0f, 0.0f};
        f32 Total = 0.0f;
        for (usize Joint = 0; Joint < Skin.JointIndices.size(); ++Joint) {
            const auto Weight = static_cast<f32>(Skin.WeightsUnorm16[Joint]);
            const usize Bone = std::min<usize>(Skin.JointIndices[Joint], Bones.size() - 1);
            Posed += Bones[Bone] * core::Vec4{Rest, 1.0f} * Weight;
            Total += Weight;
        }
        Positions.push_back(Total > 0.0f ? core::Vec3{Posed} / Total : Rest);
    }
    return Positions;
}

f32 FindMeshHit(const LocalRay& Ray, const asset::MeshAssetData& Mesh, std::span<const core::Mat4> Bones) {
    const std::array<f32, 4>& Sphere = Mesh.Header.BoundingSphere;
    // A pose can move a skinned mesh out of its resting sphere.
    if (Bones.empty() && !HitsSphere(Ray, core::Vec3{Sphere[0], Sphere[1], Sphere[2]}, Sphere[3])) {
        return Missed;
    }
    const std::vector<core::Vec3> Positions = PosePositions(Mesh, Bones);
    f32 Nearest = Missed;
    for (const asset::SubmeshBinaryDescription& Submesh : Mesh.Submeshes) {
        const asset::MeshLodSliceBinary& Finest = Submesh.Lods[0];
        const auto Indices = std::span(Mesh.Indices).subspan(Finest.FirstIndex, Finest.IndexCount);
        Nearest = std::min(Nearest, FindNearestHit(Ray, Positions, Indices, Submesh.BaseVertex));
    }
    return Nearest;
}

f32 FindBuiltinHit(const LocalRay& Ray, render::RenderMeshKind Kind) {
    static const render::ProceduralGeometryAtlas Atlas = render::BuildProceduralGeometryAtlas();
    const render::MeshSlice& Slice = Atlas.GetSlice(Kind);
    std::vector<core::Vec3> Positions;
    Positions.reserve(Atlas.Vertices.size());
    for (const render::StaticMeshVertex& Vertex : Atlas.Vertices) {
        Positions.push_back(Vertex.Position);
    }
    const auto Indices = std::span(Atlas.Indices).subspan(Slice.FirstIndex, Slice.IndexCount);
    return FindNearestHit(Ray, Positions, Indices, static_cast<usize>(Slice.VertexOffset));
}

}  // namespace

world::EntityId FindEntityAlongRay(runtime::Runtime& Engine, const WorldRay& Ray) {
    const render::RenderScene Scene = Engine.BuildWorldRenderScene();
    asset::AssetManager& Assets = Engine.GetAssetManager();
    f32 Nearest = Missed;
    u64 Found = 0;
    const bool PrefabOpen = Engine.FindOpenPrefabRoot().IsValid();
    for (const render::RenderObject& Object : Scene.Objects) {
        if (PrefabOpen && Engine.GetWorld().IsSpawnedAtRuntime(world::EntityId::Unpack64(Object.EntityId))) {
            continue;
        }
        const core::Mat4 ToLocal = glm::inverse(Object.BuildCameraRelativeModelMatrix(Ray.Origin));
        const LocalRay Local{
            .Origin = core::Vec3{ToLocal[3]},
            .Direction = core::Vec3{ToLocal * core::Vec4{Ray.Direction, 0.0f}},
        };
        f32 Distance = Missed;
        if (Object.CookedMeshPath.empty()) {
            Distance = FindBuiltinHit(Local, Object.MeshKind);
        } else if (const asset::MeshLease Lease = Assets.LoadMeshAsync(Object.CookedMeshPath); Lease.IsValid()) {
            if (const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get()); Mesh != nullptr) {
                const auto Bones = Object.HasSkinning ? std::span<const core::Mat4>(Scene.BoneMatrices)
                                                            .subspan(Object.BonePaletteOffset, Object.BoneCount)
                                                      : std::span<const core::Mat4>{};
                Distance = FindMeshHit(Local, *Mesh, Bones);
            }
        }
        if (Distance < Nearest) {
            Nearest = Distance;
            Found = Object.EntityId;
        }
    }
    return world::EntityId::Unpack64(Found);
}

world::EntityId ChooseClicked(const world::World& World, world::EntityId Hit, world::EntityId Selected) {
    world::PrefabInstanceInfo Clicked;
    if (!World.IsAlive(Hit) || !world::FindPrefabInstanceOf(World, Hit, Clicked)) {
        return Hit;
    }
    world::PrefabInstanceInfo Current;
    const bool SameInstance = World.IsAlive(Selected) && world::FindPrefabInstanceOf(World, Selected, Current) &&
        Current.Root == Clicked.Root;
    return SameInstance ? Hit : Clicked.Root;
}

}  // namespace plana::editor
