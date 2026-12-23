#include "PreviewStage.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

constexpr f64 MinFloorSizeM = 20.0;
constexpr f64 FloorSizePerRadius = 16.0;
constexpr f64 MinFarPlaneM = 500.0;
constexpr f64 FarPlanePerRadius = 40.0;
constexpr core::DVec3 CameraSide{0.55, 0.45, -1.0};
constexpr core::Degrees CameraFovY{30.0f};
constexpr core::Degrees SunYaw{140.7f};
constexpr core::Degrees SunPitch{-44.6f};

[[nodiscard]] core::Quat GetSunRotation() {
    return glm::angleAxis(core::ToRadians(SunYaw).Value, core::Axis::Up) *
        glm::angleAxis(core::ToRadians(SunPitch).Value, core::Axis::Right);
}

}  // namespace

void SpawnPreviewStage(world::World& TargetWorld, const EntityBounds& Subject) {
    const f64 RadiusM = Subject.GetRadiusM();
    const core::DVec3 Center = Subject.GetCenter();
    world::Commands& Commands = TargetWorld.GetCommands();

    const bool BringsLight = TargetWorld.Find<world::DirectionalLightComponent>().IsValid() ||
        TargetWorld.Find<world::EnvironmentComponent>().IsValid();
    if (!BringsLight) {
        Commands.SpawnPrefab(
            core::PrefabPath("engine://prefabs/prefab_thumbnail/sun_and_sky.prefab.json"),
            {.Rotation = GetSunRotation(), .Name = "PreviewSunAndSky"}
        );
    }

    const f32 FloorSizeM = static_cast<f32>(std::max(MinFloorSizeM, RadiusM * FloorSizePerRadius));
    world::PrefabSpawnOptions Floor{
        .Position = core::WorldPosition64(core::DVec3{Center.x, Subject.Min.y, Center.z}),
        .Scale = core::Vec3{FloorSizeM, 1.0f, FloorSizeM},
    };
    Commands.SpawnPrefab(core::PrefabPath("engine://prefabs/preview_stage/floor.prefab.json"), std::move(Floor));

    const world::TransformComponent View = FrameBounds(Subject, CameraSide, CameraFovY);
    world::PrefabSpawnOptions Camera{.Position = View.Position, .Rotation = View.Rotation, .Name = "PreviewCamera"};
    Camera.SetRootField(&world::CameraComponent::Order, std::numeric_limits<i32>::max());
    Camera.SetRootField(&world::ProjectionComponent::FovYDeg, CameraFovY);
    Camera.SetRootField(
        &world::ProjectionComponent::FarPlaneM,
        static_cast<f32>(std::max(MinFarPlaneM, RadiusM * FarPlanePerRadius))
    );
    Commands.SpawnPrefab(
        core::PrefabPath("engine://prefabs/prefab_thumbnail/thumbnail_camera.prefab.json"),
        std::move(Camera)
    );

    TargetWorld.ApplyCommands();
    TargetWorld.SyncTransforms();
}

}  // namespace plana::runtime
