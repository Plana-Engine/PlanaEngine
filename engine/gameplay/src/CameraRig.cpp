#include "plana/gameplay/CameraRig.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <utility>

#include "CameraRigSystem.h"
#include "GameplayWriteKey.h"
#include "RigLook.h"
#include "plana/core/Json.h"
#include "plana/core/Profiler.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using CameraRigWorld = world::SystemWorld<
    world::Reads<
        world::CameraComponent,
        world::ChildOfComponent,
        world::GlobalTransformComponent,
        ThirdPersonCameraComponent,
        FirstPersonCameraComponent,
        FixedAngleCameraComponent,
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        physics::PhysicsWorld>,
    world::Writes<
        world::TransformComponent,
        world::ProjectionComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraRuntimeComponent,
        world::FollowLagRuntimeComponent>,
    world::Sends<>,
    world::Takes<CameraAimRequest>>;

using AimByCamera = std::map<world::EntityId, CameraAimRequest>;

// This tick's global transforms are not made yet: a child is where it was, moved by what its topmost parent moved.
[[nodiscard]] core::WorldPosition64 FindWorldPosition(const CameraRigWorld& World, world::EntityId Entity) {
    world::EntityId Root = Entity;
    for (u32 Depth = 0; Depth < world::World::MaxTransformParentDepth; ++Depth) {
        const auto* const Child = World.TryGet<world::ChildOfComponent>(Root);
        const world::EntityId Parent = Child != nullptr ? World.Resolve(Child->Parent) : world::EntityId{};
        if (!World.Has<world::TransformComponent>(Parent)) {
            break;
        }
        Root = Parent;
    }
    const core::WorldPosition64 RootPosition = World.Get<world::TransformComponent>(Root).Position;
    if (Root == Entity) {
        return RootPosition;
    }
    const core::DVec3 RootMovedM = RootPosition.OffsetFrom(World.Get<world::GlobalTransformComponent>(Root).Position);
    return World.Get<world::GlobalTransformComponent>(Entity).Position.Translated(core::Vec3{RootMovedM});
}

// Starts the look over when the camera follows a new entity; the first one it follows is no cut.
template <typename RigRuntime>
void FollowEntity(
    const CameraRigWorld& World,
    world::EntityId Followed,
    RigRuntime& Run,
    world::TransformComponent& Camera
) {
    if (Run.Followed.Id == World.GetUuid(Followed)) {
        return;
    }
    if (Run.Followed.IsSet()) {
        Run.HasStarted = false;
        Camera.MarkTeleported();
    }
    Run.Followed = World.MakeRef(Followed);
}

[[nodiscard]] bool KeepsLook(const CameraRigWorld& World, const AimByCamera& Aims, world::EntityId Camera) {
    return World.GetResource<world::FixedTime>().HasTimeMoved() || Aims.contains(Camera);
}

template <typename RigComponent>
[[nodiscard]] RigLook StepLook(
    const CameraRigWorld& World,
    const AimByCamera& Aims,
    world::EntityId Camera,
    const RigComponent& Rig,
    world::EntityId Followed,
    RigLook Look
) {
    if (const auto Aim = Aims.find(Camera); Aim != Aims.end()) {
        Look.YawDeg = core::WrapSigned(Aim->second.YawDeg);
        Look.PitchDeg = std::clamp(Aim->second.PitchDeg, Rig.PitchMinDeg, Rig.PitchMaxDeg);
    }
    const auto* Player = World.TryGet<PlayerComponent>(FindControllingPlayer(World, Followed));
    if (Player == nullptr || World.GetResource<world::FixedTime>().IsPaused()) {
        return Look;
    }
    return TurnedBy(Look, World.GetResource<PlayerInputs>().ForPlayer(*Player).LookDelta, Rig);
}

template <typename RigComponent>
void PlaceCamera(
    CameraRigWorld& World,
    world::EntityId Camera,
    const RigComponent& Rig,
    const world::TransformComponent& Transform
) {
    if (auto* Projection = World.TryGet<world::ProjectionComponent>(Camera)) {
        Projection->FovYDeg = Rig.FovDeg;
    }
    World.Set(Camera, Transform);
}

void StepThirdPersonCamera(
    CameraRigWorld& World,
    const AimByCamera& Aims,
    world::EntityId Camera,
    world::TransformComponent Transform,
    const ThirdPersonCameraComponent& Rig,
    ThirdPersonCameraRuntimeComponent& Run
) {
    const world::EntityId Followed = FindFollowedEntity(World, Rig);
    if (!Rig.Enabled || !World.Has<world::TransformComponent>(Followed)) {
        return;
    }
    FollowEntity(World, Followed, Run, Transform);
    if (!Run.HasStarted) {
        Run.OrbitYawDeg = Rig.StartYawDeg;
        Run.OrbitPitchDeg = Rig.StartPitchDeg;
        Run.CurrentArmLengthM = Rig.ArmLengthM;
        Run.ShoulderFraction = 1.0f;
        Run.HasStarted = KeepsLook(World, Aims, Camera);
    }
    const RigLook Look =
        StepLook(World, Aims, Camera, Rig, Followed, {.YawDeg = Run.OrbitYawDeg, .PitchDeg = Run.OrbitPitchDeg});
    Run.OrbitYawDeg = Look.YawDeg;
    Run.OrbitPitchDeg = Look.PitchDeg;

    const world::EntityId PivotEntity = FindOrbitPivot(World, Rig);
    const std::array Ignored{Followed, PivotEntity};
    const auto& Physics = World.GetResource<physics::PhysicsWorld>();
    core::WorldPosition64 Center = FindWorldPosition(World, PivotEntity).Translated(Rig.PivotOffsetM);
    if (const auto* Lag = std::as_const(World).TryGet<world::FollowLagRuntimeComponent>(Camera)) {
        world::FollowLagRuntimeComponent Free = *Lag;
        Free.BehindM *= FreeFraction(Physics, Rig, Center, Free.BehindM, Ignored);
        Center = Center.Translated(Free.BehindM);
        World.Set(Camera, Free);
    }
    const f32 Recovered =
        core::SmoothingBlend(Rig.CollisionRecoverRatePerSec, World.GetResource<world::FixedTime>().DeltaSec);
    // In at once, so the camera never enters a wall; back out smoothly.
    const auto Follow = [Recovered](f32 Current, f32 Free) {
        return Free < Current ? Free : glm::mix(Current, Free, Recovered);
    };
    Run.ShoulderFraction = Follow(Run.ShoulderFraction, FreeShoulderFraction(Physics, Rig, Center, Look, Ignored));
    const core::WorldPosition64 Pivot = Center.Translated(ShoulderOffsetM(Rig, Look) * Run.ShoulderFraction);
    const f32 FreeArmM = FreeArmLengthM(Physics, Rig, Pivot, Look, Ignored);
    Run.WallOccluded = FreeArmM < Rig.ArmLengthM;
    Run.CurrentArmLengthM = Follow(Run.CurrentArmLengthM, FreeArmM);
    Transform.Position = Pivot.Translated(-Look.Forward() * Run.CurrentArmLengthM);
    Transform.Rotation = Look.Rotation();
    PlaceCamera(World, Camera, Rig, Transform);
}

void StepFirstPersonCamera(
    CameraRigWorld& World,
    const AimByCamera& Aims,
    world::EntityId Camera,
    world::TransformComponent Transform,
    const FirstPersonCameraComponent& Rig,
    FirstPersonCameraRuntimeComponent& Run
) {
    const world::EntityId Followed = FindFollowedEntity(World, Rig);
    if (!Rig.Enabled || !World.Has<world::TransformComponent>(Followed)) {
        return;
    }
    FollowEntity(World, Followed, Run, Transform);
    if (!Run.HasStarted) {
        Run.YawDeg = Rig.StartYawDeg;
        Run.PitchDeg = Rig.StartPitchDeg;
        Run.HasStarted = KeepsLook(World, Aims, Camera);
    }
    const RigLook Look = StepLook(World, Aims, Camera, Rig, Followed, {.YawDeg = Run.YawDeg, .PitchDeg = Run.PitchDeg});
    Run.YawDeg = Look.YawDeg;
    Run.PitchDeg = Look.PitchDeg;
    Transform.Position = FindWorldPosition(World, Followed).Translated(Rig.EyeOffsetM);
    Transform.Rotation = Look.Rotation();
    PlaceCamera(World, Camera, Rig, Transform);
}

void StepFixedAngleCamera(
    CameraRigWorld& World,
    world::EntityId Camera,
    world::TransformComponent Transform,
    const FixedAngleCameraComponent& Rig
) {
    const world::EntityId Followed = FindFollowedEntity(World, Rig);
    if (!Rig.Enabled || !World.Has<world::TransformComponent>(Followed)) {
        return;
    }
    const auto* Lag = std::as_const(World).TryGet<world::FollowLagRuntimeComponent>(Camera);
    const core::WorldPosition64 Pivot = FindWorldPosition(World, Followed)
                                            .Translated(Rig.PivotOffsetM)
                                            .Translated(Lag != nullptr ? Lag->BehindM : core::Vec3{0.0f, 0.0f, 0.0f});
    Transform.Rotation = RigLook{.YawDeg = Rig.YawDeg, .PitchDeg = Rig.PitchDeg}.Rotation();
    Transform.Position = Pivot.Translated(-Transform.GetForward() * Rig.DistanceM);
    PlaceCamera(World, Camera, Rig, Transform);
}

void StepCameraRigs(CameraRigWorld& World) {
    PLANA_PROFILE_SCOPE("StepCameraRigs");
    AimByCamera Aims;
    for (const CameraAimRequest& Aim : World.TakeRequests<CameraAimRequest>()) {
        Aims.insert_or_assign(World.Resolve(Aim.Camera), Aim);
    }
    World.Each<
        world::TransformComponent,
        world::CameraComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent>([&](world::EntityId Camera,
                                               const world::TransformComponent& Transform,
                                               const world::CameraComponent&,
                                               const ThirdPersonCameraComponent& Rig,
                                               ThirdPersonCameraRuntimeComponent& Run) {
        StepThirdPersonCamera(World, Aims, Camera, Transform, Rig, Run);
    });
    World.Each<
        world::TransformComponent,
        world::CameraComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent>([&](world::EntityId Camera,
                                               const world::TransformComponent& Transform,
                                               const world::CameraComponent&,
                                               const FirstPersonCameraComponent& Rig,
                                               FirstPersonCameraRuntimeComponent& Run) {
        StepFirstPersonCamera(World, Aims, Camera, Transform, Rig, Run);
    });
    World.Each<world::TransformComponent, world::CameraComponent, FixedAngleCameraComponent>(
        [&](world::EntityId Camera,
            const world::TransformComponent& Transform,
            const world::CameraComponent&,
            const FixedAngleCameraComponent& Rig) {
            StepFixedAngleCamera(World, Camera, Transform, Rig);
        }
    );
}

}  // namespace

world::SystemDescription DescribeCameraRigSystem() {
    return world::MakeSystem(
        {.Name = "gameplay.camera_rig",
         .Stage = world::SystemStage::Gameplay,
         .Before = {"world.sync_camera_transforms"},
         .WritesOnly =
             {.OnlyWith = world::Access<
                  world::CameraComponent,
                  ThirdPersonCameraComponent,
                  FirstPersonCameraComponent,
                  FixedAngleCameraComponent>()},
         .InPause = world::WhilePaused::RunsInAnyPause},
        &StepCameraRigs,
        GameplayWrite
    );
}

bool WantsMouseLock(const world::World& SourceWorld) {
    // Only player 0 has the mouse.
    const platform::InputContextBindings* const Context =
        SourceWorld.GetTuning<platform::InputBindingsParams>().FindContext(InputContextOf(SourceWorld, 0u));
    if (Context != nullptr && Context->MouseMode != platform::InputMouseMode::FollowsCamera) {
        return Context->MouseMode == platform::InputMouseMode::Locked;
    }
    const world::EntityId Camera = world::ActiveCameraOf(SourceWorld);
    if (const auto* Rig = SourceWorld.TryGet<FirstPersonCameraComponent>(Camera)) {
        return Rig->Enabled && FindFollowedEntity(SourceWorld, *Rig).IsValid();
    }
    if (const auto* Rig = SourceWorld.TryGet<ThirdPersonCameraComponent>(Camera)) {
        return Rig->Enabled && FindFollowedEntity(SourceWorld, *Rig).IsValid();
    }
    return false;
}

core::Json InspectCameraRigs(const world::World& SourceWorld) {
    u32 Following = 0;
    const auto Count = [&](world::EntityId, const auto& Rig) {
        Following += Rig.Enabled && FindFollowedEntity(SourceWorld, Rig).IsValid() ? 1u : 0u;
    };
    SourceWorld.Each<FirstPersonCameraComponent>(Count);
    SourceWorld.Each<ThirdPersonCameraComponent>(Count);
    SourceWorld.Each<FixedAngleCameraComponent>(Count);
    return core::Json{
        {"subsystem", "plana::gameplay camera rigs"},
        {"active_rigs", Following},
        {"wants_mouse_lock", WantsMouseLock(SourceWorld)},
    };
}

}  // namespace plana::gameplay
