#include "plana/runtime/EntityBounds.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr f64 MinFramedRadiusM = 0.05;
constexpr f64 FrameMargin = 1.05;

struct LocalBox {
    core::Vec3 Min{std::numeric_limits<f32>::max()};
    core::Vec3 Max{std::numeric_limits<f32>::lowest()};

    void Add(const core::Vec3& Point) {
        Min = glm::min(Min, Point);
        Max = glm::max(Max, Point);
    }
    [[nodiscard]] bool IsEmpty() const {
        return Min.x > Max.x;
    }
    [[nodiscard]] core::Vec3 GetCorner(u32 Index) const {
        return {
            (Index & 1u) != 0u ? Max.x : Min.x,
            (Index & 2u) != 0u ? Max.y : Min.y,
            (Index & 4u) != 0u ? Max.z : Min.z,
        };
    }
};

void AddCookedMesh(asset::AssetManager& Assets, const std::string& MeshPath, const core::Mat4& ToModel, LocalBox& Box) {
    const asset::MeshLease Lease = Assets.LoadMeshSync(MeshPath);
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
    if (Mesh == nullptr) {
        return;
    }
    const auto& Min = Mesh->Header.BoundsMin;
    const auto& Max = Mesh->Header.BoundsMax;
    const LocalBox MeshBox{.Min = {Min[0], Min[1], Min[2]}, .Max = {Max[0], Max[1], Max[2]}};
    for (u32 Corner = 0; Corner < 8u; ++Corner) {
        Box.Add(core::Vec3{ToModel * core::Vec4{MeshBox.GetCorner(Corner), 1.0f}});
    }
}

[[nodiscard]] LocalBox MeasureMesh(asset::AssetManager& Assets, const std::string& MeshPath) {
    LocalBox Box;
    if (asset::IsBuiltinPrimitiveMeshPath(MeshPath)) {
        for (const asset::BuiltinPrimitiveVertex& Vertex : asset::BuildBuiltinPrimitiveMesh(MeshPath).Vertices) {
            Box.Add(Vertex.Position);
        }
        return Box;
    }
    const asset::CookedModelEntry* const Model = Assets.FindCookedModel(MeshPath);
    if (Model == nullptr || Model->Nodes.empty()) {
        AddCookedMesh(Assets, MeshPath, core::Mat4{1.0f}, Box);
        return Box;
    }
    const bool Skinned = !Model->SkeletonLogicalPath.empty();
    for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
        if (!Node.MeshLogicalPath.empty()) {
            AddCookedMesh(Assets, Node.MeshLogicalPath, Skinned ? core::Mat4{1.0f} : Node.LocalToModel, Box);
        }
    }
    return Box;
}

[[nodiscard]] core::DVec3 ToVector(const core::WorldPosition64& Position) {
    return {Position.X, Position.Y, Position.Z};
}

}  // namespace

f64 EntityBounds::GetRadiusM() const noexcept {
    return glm::length(Max - Min) * 0.5;
}

std::optional<EntityBounds> MeasureEntityBounds(
    const world::World& SourceWorld,
    asset::AssetManager& Assets,
    std::span<const world::EntityId> Entities
) {
    std::optional<EntityBounds> Bounds;
    std::optional<core::DVec3> FirstPosition;
    for (const world::EntityId Entity : Entities) {
        const auto* const Global = SourceWorld.TryGet<world::GlobalTransformComponent>(Entity);
        if (Global == nullptr) {
            continue;
        }
        const core::DVec3 Origin = ToVector(Global->Position);
        FirstPosition = FirstPosition.value_or(Origin);
        const auto* const Mesh = SourceWorld.TryGet<world::MeshComponent>(Entity);
        if (Mesh == nullptr || !world::IsShown(SourceWorld, Entity)) {
            continue;
        }
        LocalBox Box = MeasureMesh(Assets, Mesh->MeshAssetPath.GetPath());
        if (Box.IsEmpty()) {
            Box = {.Min = core::Vec3{-0.5f}, .Max = core::Vec3{0.5f}};
        }
        for (u32 Corner = 0; Corner < 8u; ++Corner) {
            const core::DVec3 Point = Origin + core::DVec3{Global->Rotation * (Global->Scale * Box.GetCorner(Corner))};
            Bounds = Bounds.has_value()
                ? EntityBounds{.Min = glm::min(Bounds->Min, Point), .Max = glm::max(Bounds->Max, Point)}
                : EntityBounds{.Min = Point, .Max = Point};
        }
    }
    if (!Bounds.has_value() && FirstPosition.has_value()) {
        Bounds = EntityBounds{.Min = *FirstPosition - core::DVec3{0.5}, .Max = *FirstPosition + core::DVec3{0.5}};
    }
    return Bounds;
}

world::TransformComponent FrameBounds(
    const EntityBounds& Bounds,
    const core::DVec3& FromDirection,
    core::Degrees FovY
) {
    const f64 HalfFovRad = static_cast<f64>(core::ToRadians(FovY).Value) * 0.5;
    const f64 DistanceM = std::max(MinFramedRadiusM, Bounds.GetRadiusM()) / std::sin(HalfFovRad) * FrameMargin;
    const core::DVec3 Center = Bounds.GetCenter();
    world::TransformComponent View;
    View.Position = core::WorldPosition64(Center + glm::normalize(FromDirection) * DistanceM);
    View.SetLookAt(core::WorldPosition64(Center));
    return View;
}

}  // namespace plana::runtime
