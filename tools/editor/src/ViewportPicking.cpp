#include "ViewportPicking.h"

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

// The ray in the space the positions are in; distances stay those of the world ray.
struct LocalRay {
    core::Vec3 Origin{0.0f, 0.0f, 0.0f};
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
    bool Mirrored = false;
};

constexpr f32 Missed = std::numeric_limits<f32>::max();

enum class HitSides : u8 { Front, Both };

// Moller-Trumbore. The determinant is positive where the ray meets the counterclockwise side. That side is the front
// one on screen, so a mirrored object shows its other side.
f32 FindTriangleHit(
    const LocalRay& Ray,
    const core::Vec3& A,
    const core::Vec3& B,
    const core::Vec3& C,
    HitSides Sides
) noexcept {
    const core::Vec3 Edge1 = B - A;
    const core::Vec3 Edge2 = C - A;
    const core::Vec3 P = glm::cross(Ray.Direction, Edge2);
    const f32 Determinant = glm::dot(Edge1, P);
    if (Determinant == 0.0f || (Sides == HitSides::Front && (Determinant < 0.0f) != Ray.Mirrored)) {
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
    usize BaseVertex,
    HitSides Sides
) noexcept {
    f32 Nearest = Missed;
    for (usize Index = 0; Index + 2 < Indices.size(); Index += 3) {
        const usize A = BaseVertex + Indices[Index];
        const usize B = BaseVertex + Indices[Index + 1];
        const usize C = BaseVertex + Indices[Index + 2];
        if (std::max({A, B, C}) < Positions.size()) {
            Nearest = std::min(Nearest, FindTriangleHit(Ray, Positions[A], Positions[B], Positions[C], Sides));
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

// The back of a surface that is not double-sided is not drawn. A material that is not loaded yet hits on both sides.
HitSides FindDrawnSides(asset::AssetManager& Assets, std::string_view MaterialPath) {
    const asset::MaterialLease Lease = Assets.LoadMaterialAsync(MaterialPath);
    const asset::MaterialAssetPtr Material = Lease.HoldsSlot() ? Assets.GetMaterial(Lease.Get()) : nullptr;
    return Material != nullptr && Material->Description.DoubleSided == 0u ? HitSides::Front : HitSides::Both;
}

f32 FindMeshHit(
    const LocalRay& Ray,
    const asset::MeshAssetData& Mesh,
    std::span<const core::Mat4> Bones,
    asset::AssetManager& Assets,
    std::string_view MaterialOverride
) {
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
        const std::string_view Material = !MaterialOverride.empty() ? MaterialOverride
            : Submesh.MaterialSlot < Mesh.MaterialSlotPaths.size()
            ? std::string_view(Mesh.MaterialSlotPaths[Submesh.MaterialSlot])
            : std::string_view{};
        const HitSides Sides = Material.empty() ? HitSides::Front : FindDrawnSides(Assets, Material);
        Nearest = std::min(Nearest, FindNearestHit(Ray, Positions, Indices, Submesh.BaseVertex, Sides));
    }
    return Nearest;
}

f32 FindBuiltinHit(const LocalRay& Ray, render::RenderMeshKind Kind, HitSides Sides) {
    static const render::ProceduralGeometryAtlas Atlas = render::BuildProceduralGeometryAtlas();
    const render::MeshSlice& Slice = Atlas.GetSlice(Kind);
    std::vector<core::Vec3> Positions;
    Positions.reserve(Atlas.Vertices.size());
    for (const render::StaticMeshVertex& Vertex : Atlas.Vertices) {
        Positions.push_back(Vertex.Position);
    }
    const auto Indices = std::span(Atlas.Indices).subspan(Slice.FirstIndex, Slice.IndexCount);
    return FindNearestHit(Ray, Positions, Indices, static_cast<usize>(Slice.VertexOffset), Sides);
}

enum class PreviewStageHits : bool { Skipped, Counted };

std::vector<SurfaceHit> ListDrawnSurfaces(runtime::Runtime& Engine, const WorldRay& Ray, PreviewStageHits StageHits) {
    const render::RenderScene Scene = Engine.BuildWorldRenderScene();
    asset::AssetManager& Assets = Engine.GetAssetManager();
    std::vector<SurfaceHit> Hits;
    const bool SkipsStage = StageHits == PreviewStageHits::Skipped && Engine.IsPreviewStageShown();
    for (const render::RenderObject& Object : Scene.Objects) {
        if (SkipsStage && Engine.GetWorld().IsSpawnedAtRuntime(world::EntityId::Unpack64(Object.EntityId))) {
            continue;
        }
        const core::Mat4 ToLocal = glm::inverse(Object.BuildCameraRelativeModelMatrix(Ray.Origin));
        const LocalRay Local{
            .Origin = core::Vec3{ToLocal[3]},
            .Direction = core::Vec3{ToLocal * core::Vec4{Ray.Direction, 0.0f}},
            .Mirrored = glm::determinant(core::Mat3{ToLocal}) < 0.0f,
        };
        f32 Distance = Missed;
        if (Object.CookedMeshPath.IsEmpty()) {
            const HitSides Sides = Object.MaterialOverridePath.IsEmpty()
                ? HitSides::Front
                : FindDrawnSides(Assets, Object.MaterialOverridePath.GetText());
            Distance = FindBuiltinHit(Local, Object.MeshKind, Sides);
        } else if (
            const asset::MeshLease Lease = Assets.LoadMeshAsync(Object.CookedMeshPath.GetText()); Lease.HoldsSlot()
        ) {
            if (const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get()); Mesh != nullptr) {
                const auto Bones = Object.HasSkinning
                    ? std::span(Scene.Poses.To->Matrices).subspan(Object.BonePaletteOffset, Object.BoneCount)
                    : std::span<const core::Mat4>{};
                Distance = FindMeshHit(Local, *Mesh, Bones, Assets, Object.MaterialOverridePath.GetText());
            }
        }
        if (Distance != Missed) {
            Hits.push_back({.Entity = world::EntityId::Unpack64(Object.EntityId), .DistanceM = Distance});
        }
    }
    std::ranges::stable_sort(Hits, {}, &SurfaceHit::DistanceM);
    return Hits;
}

}  // namespace

std::optional<SurfaceHit> FindSurfaceAlongRay(
    runtime::Runtime& Engine,
    const WorldRay& Ray,
    std::span<const world::EntityId> Passed
) {
    const std::vector<SurfaceHit> Hits = ListDrawnSurfaces(Engine, Ray, PreviewStageHits::Counted);
    const auto First = std::ranges::find_if(Hits, [&Passed](const SurfaceHit& Hit) {
        return !std::ranges::contains(Passed, Hit.Entity);
    });
    return First == Hits.end() ? std::nullopt : std::optional(*First);
}

std::vector<world::EntityId> ListEntitiesAlongRay(runtime::Runtime& Engine, const WorldRay& Ray) {
    std::vector<world::EntityId> Entities;
    for (const SurfaceHit& Hit : ListDrawnSurfaces(Engine, Ray, PreviewStageHits::Skipped)) {
        if (!std::ranges::contains(Entities, Hit.Entity)) {
            Entities.push_back(Hit.Entity);
        }
    }
    return Entities;
}

std::vector<world::EntityId> ListEntitiesInBox(
    runtime::Runtime& Engine,
    const ViewportView& View,
    core::Vec2 Corner,
    core::Vec2 OtherCorner
) {
    const core::Vec2 Min = glm::min(Corner, OtherCorner);
    const core::Vec2 Max = glm::max(Corner, OtherCorner);
    const world::World& World = Engine.GetWorld();
    std::vector<world::EntityId> Entities;
    for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
        const auto* const Pose = World.TryGet<world::GlobalTransformComponent>(Entity);
        const std::optional<core::Vec2> Pixels =
            Pose != nullptr && !World.IsSpawnedAtRuntime(Entity) ? View.ToPixels(Pose->Position) : std::nullopt;
        if (!Pixels.has_value() || glm::clamp(*Pixels, Min, Max) != *Pixels) {
            continue;
        }
        const world::EntityId Whole = ChooseClicked(World, Entity, world::EntityId{});
        if (!std::ranges::contains(Entities, Whole)) {
            Entities.push_back(Whole);
        }
    }
    return Entities;
}

world::EntityId ChooseClicked(const world::World& World, world::EntityId Hit, world::EntityId Selected) {
    const auto Clicked = world::FindPrefabInstanceOf(World, Hit);
    if (!Clicked.has_value()) {
        return Hit;
    }
    const auto Current = world::FindPrefabInstanceOf(World, Selected);
    const bool SameInstance = Current.has_value() && Current->Root == Clicked->Root;
    return SameInstance ? Hit : Clicked->Root;
}

}  // namespace plana::editor
