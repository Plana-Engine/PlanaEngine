#include "plana/gameplay/CameraRigSystems.h"

#include <algorithm>
#include <optional>

#include "GameplayWriteKey.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/DrawPose.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using CameraRigSystemWorld = world::SystemWorld<
    world::Reads<
        world::CameraComponent,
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
        FirstPersonCameraRuntimeComponent>,
    world::Sends<>,
    world::Takes<CameraAimRequest>>;

void RunCameraRigs(CameraRigSystemWorld& World) {
    StepCameraRigs(World);
}

using DrawnCameraSystemWorld = world::SystemWorld<
    world::Reads<
        world::FrameTime,
        world::ActiveCamera,
        DrawnCameraInput,
        physics::PhysicsWorld,
        world::TransformComponent,
        world::ChildOfComponent,
        world::GlobalTransformComponent,
        world::GlobalTransformRuntimeComponent,
        world::CameraComponent,
        world::ProjectionComponent,
        world::FreeFlyCameraComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent,
        PlayerComponent>,
    world::Writes<world::DrawnCamera>>;

// A spring-arm camera drawn between ticks orbits by the look input no tick has taken yet, around its focus as drawn
// this frame, with the arm swept against walls again (ResolveThirdPersonView). nullopt for any other
// camera or when the frame shows the latest tick. When simulation and rendering run on separate threads (ROADMAP "CPU
// 프레임 병렬화"), this sweep must not query the physics world the simulation thread is changing.
std::optional<CameraRigView> ResolveThirdPersonDrawView(
    const DrawnCameraSystemWorld& World,
    const world::FrameTime& Time,
    const core::Vec2& PendingLook,
    world::EntityId CameraEntity
) {
    const world::EntityId Pivot = FindThirdPersonPivot(World, CameraEntity);
    const auto* PivotTick = World.TryGet<world::GlobalTransformComponent>(Pivot);
    if (PivotTick == nullptr) {
        return std::nullopt;
    }
    const core::DVec3 PivotDrawOffset =
        world::BlendBetweenTicks(World, Time, Pivot, *PivotTick).Position.OffsetFrom(PivotTick->Position);
    return ResolveThirdPersonView(
        World,
        World.GetResource<physics::PhysicsWorld>(),
        CameraEntity,
        PendingLook,
        PivotDrawOffset
    );
}

std::optional<core::Quat> ResolveFirstPersonDrawLook(
    const DrawnCameraSystemWorld& World,
    const core::Vec2& PendingLook,
    world::EntityId CameraEntity,
    const world::GlobalTransformComponent& TickTransform
) {
    const auto* Local = World.TryGet<world::TransformComponent>(CameraEntity);
    const std::optional<core::Quat> Turned = ResolveFirstPersonLook(World, CameraEntity, PendingLook);
    if (Local == nullptr || !Turned.has_value()) {
        return std::nullopt;
    }
    return glm::normalize(TickTransform.Rotation * glm::inverse(Local->Rotation) * *Turned);
}

// Where the active camera's own rig puts the view this frame, between the fixed ticks.
world::GlobalTransformComponent ResolveRigPose(
    const DrawnCameraSystemWorld& World,
    world::EntityId CameraEntity,
    const world::GlobalTransformComponent& Tick
) {
    const world::FrameTime& Time = World.GetResource<world::FrameTime>();
    const DrawnCameraInput& Input = World.GetResource<DrawnCameraInput>();
    world::GlobalTransformComponent Pose = world::BlendBetweenTicks(World, Time, CameraEntity, Tick);
    if (Input.FreeFlyMovesPerFrame && World.Has<world::FreeFlyCameraComponent>(CameraEntity)) {
        Pose = Tick;
    } else if (Time.InterpolationAlpha < 1.0 && Time.LatestTick != 0u) {
        if (const std::optional<CameraRigView> View =
                ResolveThirdPersonDrawView(World, Time, Input.PendingLook, CameraEntity)) {
            Pose.Position = View->Position;
            Pose.Rotation = View->Rotation;
        } else {
            Pose.Rotation =
                ResolveFirstPersonDrawLook(World, Input.PendingLook, CameraEntity, Tick).value_or(Pose.Rotation);
        }
    }
    return Pose;
}

// Starts, continues or ends the ease from the previous active camera (CameraComponent::BlendInSec), and counts a
// jump of the view (ViewCutSerial) when the switch has no blend or the camera marked a cut.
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
        // The scene can be drawn more than once a frame (a capture); the ease advances once per frame.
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
    Drawn.AheadOfTicks = Drawn.Pose.Position != Blended.Position || Drawn.Pose.Rotation != Blended.Rotation;
}

}  // namespace

core::Result<void> AddCameraRigSystems(world::SystemScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "gameplay.camera_rig", .Stage = world::SystemStage::PostPhysics},
                &RunCameraRigs,
                GameplayWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.drawn_camera", .Stage = world::SystemStage::Extract},
            &ResolveDrawnCamera,
            GameplayWrite
        )
    );
}

}  // namespace plana::gameplay
