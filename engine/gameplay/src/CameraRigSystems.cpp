#include "plana/gameplay/CameraRigSystems.h"

#include "GameplayWriteKey.h"
#include "plana/gameplay/CameraRigEngine.h"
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
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        physics::PhysicsWorld>,
    world::Writes<
        world::TransformComponent,
        world::ProjectionComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraRuntimeComponent,
        CameraRigEngine>,
    world::Sends<>,
    world::Takes<CameraAimRequest>>;

void StepCameraRigs(CameraRigSystemWorld& World) {
    (void)World.GetResource<CameraRigEngine>().Step(World);
}

using DrawnCameraSystemWorld = world::SystemWorld<
    world::Reads<
        world::FrameTime,
        world::ActiveCamera,
        DrawnCameraInput,
        CameraRigEngine,
        physics::PhysicsWorld,
        world::TransformComponent,
        world::ChildOfComponent,
        world::GlobalTransformComponent,
        world::GlobalTransformRuntimeComponent,
        world::CameraComponent,
        world::FreeFlyCameraComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent,
        PlayerComponent>,
    world::Writes<world::DrawnCamera>>;

// A spring-arm camera drawn between ticks orbits by the look input no tick has taken yet, around its focus as drawn
// this frame, with the arm swept against walls again (CameraRigEngine::ResolveThirdPersonView). nullopt for any other
// camera or when the frame shows the latest tick. When simulation and rendering run on separate threads (ROADMAP "CPU
// 프레임 병렬화"), this sweep must not query the physics world the simulation thread is changing.
std::optional<CameraRigView> ResolveThirdPersonDrawView(
    const DrawnCameraSystemWorld& World,
    const world::FrameTime& Time,
    const core::Vec2& PendingLook,
    world::EntityId CameraEntity
) {
    const CameraRigEngine& Rigs = World.GetResource<CameraRigEngine>();
    const world::EntityId Pivot = Rigs.FindThirdPersonPivot(World, CameraEntity);
    const auto* PivotTick = World.TryGet<world::GlobalTransformComponent>(Pivot);
    if (PivotTick == nullptr) {
        return std::nullopt;
    }
    const core::DVec3 PivotDrawOffset =
        world::BlendBetweenTicks(World, Time, Pivot, *PivotTick).Position.OffsetFrom(PivotTick->Position);
    return Rigs.ResolveThirdPersonView(
        World,
        World.GetResource<physics::PhysicsWorld>(),
        CameraEntity,
        PendingLook,
        PivotDrawOffset
    );
}

// A first-person camera drawn between ticks looks where the look input no tick has taken yet already turned it (mouse
// and stick), so turning the view waits for no tick; the tick that takes the input turns the rig the same way. Its
// position still blends. nullopt (draw the blended rotation) for any other camera.
std::optional<core::Quat> ResolveFirstPersonDrawLook(
    const DrawnCameraSystemWorld& World,
    const core::Vec2& PendingLook,
    world::EntityId CameraEntity,
    const world::GlobalTransformComponent& TickTransform
) {
    const auto* Local = World.TryGet<world::TransformComponent>(CameraEntity);
    const std::optional<core::Quat> Turned =
        World.GetResource<CameraRigEngine>().ResolveFirstPersonLook(World, CameraEntity, PendingLook);
    if (Local == nullptr || !Turned.has_value()) {
        return std::nullopt;
    }
    // The rig turns the local rotation; a parent's rotation (ChildOf) stays as the tick has it.
    return glm::normalize(TickTransform.Rotation * glm::inverse(Local->Rotation) * *Turned);
}

// gameplay.drawn_camera
void ResolveDrawnCamera(DrawnCameraSystemWorld& World) {
    world::DrawnCamera& Drawn = World.GetResource<world::DrawnCamera>();
    Drawn = world::DrawnCamera{};
    const world::EntityId CameraEntity = world::ActiveCameraOf(World);
    const auto* Tick = World.TryGet<world::GlobalTransformComponent>(CameraEntity);
    if (Tick == nullptr || !World.Has<world::CameraComponent>(CameraEntity)) {
        return;
    }
    const world::FrameTime& Time = World.GetResource<world::FrameTime>();
    const DrawnCameraInput& Input = World.GetResource<DrawnCameraInput>();
    const world::GlobalTransformComponent Blended = world::BlendBetweenTicks(World, Time, CameraEntity, *Tick);
    world::GlobalTransformComponent Pose = Blended;
    if (Input.FreeFlyMovesPerFrame && World.Has<world::FreeFlyCameraComponent>(CameraEntity)) {
        Pose = *Tick;
    } else if (Time.InterpolationAlpha < 1.0 && Time.LatestTick != 0u) {
        if (const std::optional<CameraRigView> View =
                ResolveThirdPersonDrawView(World, Time, Input.PendingLook, CameraEntity)) {
            Pose.Position = View->Position;
            Pose.Rotation = View->Rotation;
        } else {
            Pose.Rotation =
                ResolveFirstPersonDrawLook(World, Input.PendingLook, CameraEntity, *Tick).value_or(Pose.Rotation);
        }
    }
    Drawn.Entity = CameraEntity;
    Drawn.Pose = Pose;
    Drawn.AheadOfTicks = Pose.Position != Blended.Position || Pose.Rotation != Blended.Rotation;
}

}  // namespace

core::Result<void> AddCameraRigSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    CameraRigEngine& Rigs
) {
    TargetWorld.SetService(Rigs);
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "gameplay.camera_rig", .Stage = world::SystemStage::PostPhysics},
                &StepCameraRigs,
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
