#include "plana/gameplay/CameraRigSystems.h"

#include <algorithm>
#include <array>
#include <optional>

#include "CameraRigSystem.h"
#include "CameraShakePose.h"
#include "GameplayWriteKey.h"
#include "RigLook.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/CameraShake.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/DrawPose.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using DrawnCameraSystemWorld = world::SystemWorld<
    world::Reads<
        world::FrameTime,
        world::ActiveCamera,
        DrawnCameraInput,
        physics::PhysicsWorld,
        world::TransformComponent,
        world::ChildOfComponent,
        world::GlobalTransformComponent,
        world::PreviousGlobalTransformRuntimeComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        world::FreeFlyCameraComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent,
        world::FollowLagRuntimeComponent,
        CameraShakeComponent,
        CameraShakeRuntimeComponent,
        PlayerComponent>,
    world::Writes<world::DrawnCamera>>;

struct DrawnView {
    core::WorldPosition64 Position{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// Look input that no tick has used yet turns the drawn view of the camera that follows this machine's player.
template <typename RigComponent>
[[nodiscard]] core::Vec2 PendingLookOf(const DrawnCameraSystemWorld& World, const RigComponent& Rig) {
    const world::EntityId Player = FindControllingPlayer(World, FindFollowedEntity(World, Rig));
    const auto* Local = World.TryGet<PlayerComponent>(Player);
    return Local != nullptr && Local->Slot == 0u ? World.GetResource<DrawnCameraInput>().PendingLook
                                                 : core::Vec2{0.0f, 0.0f};
}

[[nodiscard]] std::optional<DrawnView> ResolveThirdPersonView(
    const DrawnCameraSystemWorld& World,
    const world::FrameTime& Time,
    world::EntityId Camera
) {
    const auto* Rig = World.TryGet<ThirdPersonCameraComponent>(Camera);
    const auto* Run = World.TryGet<ThirdPersonCameraRuntimeComponent>(Camera);
    const auto* Transform = World.TryGet<world::TransformComponent>(Camera);
    if (Rig == nullptr || !Rig->Enabled || Run == nullptr || !Run->HasStarted || Transform == nullptr ||
        World.Has<world::ChildOfComponent>(Camera)) {
        return std::nullopt;
    }
    const world::EntityId PivotEntity = FindOrbitPivot(World, *Rig);
    const auto* PivotTick = World.TryGet<world::GlobalTransformComponent>(PivotEntity);
    if (PivotTick == nullptr) {
        return std::nullopt;
    }
    core::DVec3 PivotMovedM =
        world::BlendBetweenTicks(World, Time, PivotEntity, *PivotTick).Position.OffsetFrom(PivotTick->Position);
    if (const auto* Lag = World.TryGet<world::FollowLagRuntimeComponent>(Camera)) {
        PivotMovedM +=
            core::DVec3{Lag->PreviousBehindM - Lag->BehindM} * (1.0 - std::max(Time.InterpolationAlpha, 0.0));
    }
    const RigLook TickLook{.YawDeg = Run->OrbitYawDeg, .PitchDeg = Run->OrbitPitchDeg};
    const RigLook Look = TurnedBy(TickLook, PendingLookOf(World, *Rig), *Rig);
    const std::array Ignored{FindFollowedEntity(World, *Rig), PivotEntity};
    const auto& Physics = World.GetResource<physics::PhysicsWorld>();
    const core::WorldPosition64 Center = Transform->Position.Translated(TickLook.Forward() * Run->CurrentArmLengthM)
                                             .Translated(-ShoulderOffsetM(*Rig, TickLook) * Run->ShoulderFraction)
                                             .Translated(PivotMovedM);
    const f32 ShoulderFraction =
        std::min(Run->ShoulderFraction, FreeShoulderFraction(Physics, *Rig, Center, Look, Ignored));
    const core::WorldPosition64 Pivot = Center.Translated(ShoulderOffsetM(*Rig, Look) * ShoulderFraction);
    const f32 ArmLengthM = std::min(Run->CurrentArmLengthM, FreeArmLengthM(Physics, *Rig, Pivot, Look, Ignored));
    return DrawnView{.Position = Pivot.Translated(-Look.Forward() * ArmLengthM), .Rotation = Look.Rotation()};
}

[[nodiscard]] std::optional<core::Quat> ResolveFirstPersonRotation(
    const DrawnCameraSystemWorld& World,
    world::EntityId Camera,
    const world::GlobalTransformComponent& Tick
) {
    const auto* Rig = World.TryGet<FirstPersonCameraComponent>(Camera);
    const auto* Run = World.TryGet<FirstPersonCameraRuntimeComponent>(Camera);
    const auto* Transform = World.TryGet<world::TransformComponent>(Camera);
    if (Rig == nullptr || !Rig->Enabled || Run == nullptr || !Run->HasStarted || Transform == nullptr) {
        return std::nullopt;
    }
    const RigLook Look = TurnedBy({.YawDeg = Run->YawDeg, .PitchDeg = Run->PitchDeg}, PendingLookOf(World, *Rig), *Rig);
    const core::Quat ParentRotation = Tick.Rotation * glm::inverse(Transform->Rotation);
    return glm::normalize(ParentRotation * Look.Rotation());
}

world::GlobalTransformComponent ResolveRigPose(
    const DrawnCameraSystemWorld& World,
    world::EntityId CameraEntity,
    const world::GlobalTransformComponent& Tick
) {
    const world::FrameTime& Time = World.GetResource<world::FrameTime>();
    world::GlobalTransformComponent Pose = world::BlendBetweenTicks(World, Time, CameraEntity, Tick);
    if (World.GetResource<DrawnCameraInput>().FreeFlyMovesPerFrame &&
        World.Has<world::FreeFlyCameraComponent>(CameraEntity)) {
        Pose = Tick;
    } else if (Time.InterpolationAlpha < 1.0 && Time.LatestTick != 0u) {
        if (const std::optional<DrawnView> View = ResolveThirdPersonView(World, Time, CameraEntity)) {
            Pose.Position = View->Position;
            Pose.Rotation = View->Rotation;
        } else {
            Pose.Rotation = ResolveFirstPersonRotation(World, CameraEntity, Tick).value_or(Pose.Rotation);
        }
    }
    return Pose;
}

void TrackCameraSwitch(
    world::DrawnCamera& Drawn,
    const world::DrawnCamera& Previous,
    const world::CameraComponent& Camera,
    const world::FrameTime& Time
) {
    Drawn.ViewCutSerial = Previous.ViewCutSerial;
    Drawn.CameraCutSerial = Camera.CutSerial;
    const bool Switched = Previous.Entity != Drawn.Entity;
    if (Switched && Previous.Entity.IsValid() && Camera.BlendInSec > 0.0f) {
        Drawn.BlendFromPose = Previous.Pose;
        Drawn.BlendFromProjection = Previous.Projection;
        Drawn.BlendDurationSec = Camera.BlendInSec;
        return;
    }
    if (Switched || Camera.CutSerial != Previous.CameraCutSerial) {
        ++Drawn.ViewCutSerial;
        return;
    }
    if (Previous.IsBlending()) {
        Drawn.BlendFromPose = Previous.BlendFromPose;
        Drawn.BlendFromProjection = Previous.BlendFromProjection;
        Drawn.BlendDurationSec = Previous.BlendDurationSec;
        const f64 Advance = Time.Frame != Previous.Frame ? std::max(Time.GameDeltaSec, 0.0) : 0.0;
        Drawn.BlendElapsedSec = Previous.BlendElapsedSec + Advance;
    }
}

void ApplyCameraBlend(world::DrawnCamera& Drawn) {
    if (!Drawn.IsBlending()) {
        return;
    }
    const f32 Linear = static_cast<f32>(Drawn.BlendElapsedSec / Drawn.BlendDurationSec);
    const f32 Eased = Linear * Linear * (3.0f - (2.0f * Linear));
    Drawn.Pose.Position = Drawn.BlendFromPose.Position.Translated(
        Drawn.Pose.Position.OffsetFrom(Drawn.BlendFromPose.Position) * static_cast<f64>(Eased)
    );
    Drawn.Pose.Rotation = core::SlerpShortest(Drawn.BlendFromPose.Rotation, Drawn.Pose.Rotation, Eased);
    Drawn.Projection.FovYDeg =
        core::Degrees{glm::mix(Drawn.BlendFromProjection.FovYDeg.Value, Drawn.Projection.FovYDeg.Value, Eased)};
    Drawn.Projection.OrthographicHeightM =
        glm::mix(Drawn.BlendFromProjection.OrthographicHeightM, Drawn.Projection.OrthographicHeightM, Eased);
}

void ApplyCameraShake(const DrawnCameraSystemWorld& World, world::DrawnCamera& Drawn) {
    const auto* Shake = World.TryGet<CameraShakeComponent>(Drawn.Entity);
    const auto* Run = World.TryGet<CameraShakeRuntimeComponent>(Drawn.Entity);
    if (Shake == nullptr || Run == nullptr) {
        return;
    }
    const CameraShakePose Added =
        ResolveCameraShake(*Shake, *Run, World.GetResource<world::FrameTime>().InterpolationAlpha);
    Drawn.Pose.Position = Drawn.Pose.Position.Translated(Drawn.Pose.Rotation * Added.OffsetM);
    Drawn.Pose.Rotation = glm::normalize(Drawn.Pose.Rotation * Added.Turn);
}

void ResolveDrawnCamera(DrawnCameraSystemWorld& World) {
    world::DrawnCamera& Drawn = World.GetResource<world::DrawnCamera>();
    const world::DrawnCamera Previous = Drawn;
    Drawn = world::DrawnCamera{.ViewCutSerial = Previous.ViewCutSerial};
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* Tick = World.TryGet<world::GlobalTransformComponent>(CameraEntity);
    const auto* Camera = World.TryGet<world::CameraComponent>(CameraEntity);
    if (Tick == nullptr || Camera == nullptr) {
        return;
    }
    const world::FrameTime& Time = World.GetResource<world::FrameTime>();
    const world::GlobalTransformComponent Blended = world::BlendBetweenTicks(World, Time, CameraEntity, *Tick);
    const auto* Projection = World.TryGet<world::ProjectionComponent>(CameraEntity);
    Drawn.Entity = CameraEntity;
    Drawn.Frame = Time.Frame;
    Drawn.Pose = ResolveRigPose(World, CameraEntity, *Tick);
    Drawn.Projection = Projection != nullptr ? *Projection : world::ProjectionComponent{};
    TrackCameraSwitch(Drawn, Previous, *Camera, Time);
    ApplyCameraBlend(Drawn);
    ApplyCameraShake(World, Drawn);
    Drawn.AheadOfTicks = Drawn.Pose.Position != Blended.Position || Drawn.Pose.Rotation != Blended.Rotation;
}

}  // namespace

core::Result<void> AddCameraRigSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystems({
        DescribeCameraRigSystem(),
        world::MakeSystem(
            {.Name = "gameplay.drawn_camera", .Stage = world::SystemStage::Extract},
            &ResolveDrawnCamera,
            GameplayWrite
        ),
    });
}

}  // namespace plana::gameplay
