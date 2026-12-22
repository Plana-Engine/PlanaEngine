#include "FocusSelection.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

// Built-in primitives are unit sized: the corner of the unit box.
constexpr f32 BuiltinPrimitiveRadiusM = 0.866f;
constexpr f32 NoMeshRadiusM = 0.5f;

struct LocalSphere {
    core::Vec3 Center{0.0f, 0.0f, 0.0f};
    f32 RadiusM = 0.0f;
};

LocalSphere MeshSphereOf(asset::AssetManager& Assets, const render::RenderObject& Object) {
    if (Object.CookedMeshPath.empty()) {
        return {.RadiusM = BuiltinPrimitiveRadiusM};
    }
    const asset::MeshLease Lease = Assets.LoadMeshAsync(Object.CookedMeshPath);
    if (!Lease.IsValid() || Assets.GetMeshState(Lease.Get()) != asset::AssetLoadState::Ready) {
        return {.RadiusM = NoMeshRadiusM};
    }
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get());
    if (Mesh == nullptr) {
        return {.RadiusM = NoMeshRadiusM};
    }
    const auto& Sphere = Mesh->Header.BoundingSphere;
    return {.Center = core::Vec3{Sphere[0], Sphere[1], Sphere[2]}, .RadiusM = Sphere[3]};
}

struct WorldSphere {
    core::Vec3 Center{0.0f, 0.0f, 0.0f};
    f32 RadiusM = 0.0f;
};

WorldSphere Enclose(const WorldSphere& A, const WorldSphere& B) {
    const core::Vec3 Offset = B.Center - A.Center;
    const f32 Distance = glm::length(Offset);
    if (Distance + B.RadiusM <= A.RadiusM) {
        return A;
    }
    if (Distance + A.RadiusM <= B.RadiusM) {
        return B;
    }
    const f32 RadiusM = 0.5f * (Distance + A.RadiusM + B.RadiusM);
    return {.Center = A.Center + Offset * ((RadiusM - A.RadiusM) / Distance), .RadiusM = RadiusM};
}

}  // namespace

std::optional<EntityBounds> MeasureEntityBounds(runtime::Runtime& Engine, std::span<const world::EntityId> Entities) {
    const world::World& World = Engine.GetWorld();
    const render::RenderScene Scene = Engine.BuildWorldRenderScene();
    asset::AssetManager& Assets = Engine.GetAssetManager();
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    std::optional<WorldSphere> Bounds;
    const auto Add = [&Bounds](const WorldSphere& Part) {
        Bounds = Bounds.has_value() ? Enclose(*Bounds, Part) : Part;
    };
    for (const world::EntityId Entity : Entities) {
        const auto* const Transform = World.TryGet<world::GlobalTransformComponent>(Entity);
        if (Transform == nullptr) {
            continue;
        }
        if (!Bounds.has_value()) {
            Origin = Transform->Position;
        }
        bool Drawn = false;
        for (const render::RenderObject& Object : Scene.Objects) {
            if (Object.EntityId != Entity.Pack64()) {
                continue;
            }
            Drawn = true;
            const LocalSphere Local = MeshSphereOf(Assets, Object);
            const core::Mat4 Model = Object.BuildCameraRelativeModelMatrix(Origin);
            const f32 MaxScale = std::max(
                {glm::length(core::Vec3{Model[0]}),
                 glm::length(core::Vec3{Model[1]}),
                 glm::length(core::Vec3{Model[2]})}
            );
            Add({.Center = core::Vec3{Model * core::Vec4{Local.Center, 1.0f}}, .RadiusM = Local.RadiusM * MaxScale});
        }
        if (!Drawn) {
            Add({.Center = core::Vec3{Transform->Position.OffsetFrom(Origin)}, .RadiusM = NoMeshRadiusM});
        }
    }
    if (!Bounds.has_value()) {
        return std::nullopt;
    }
    return EntityBounds{.Center = Origin.Translated(Bounds->Center), .RadiusM = Bounds->RadiusM};
}

}  // namespace plana::editor
