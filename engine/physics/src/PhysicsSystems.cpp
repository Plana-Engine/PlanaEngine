#include "plana/physics/PhysicsSystems.h"

#include "PhysicsWriteKey.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::physics {

namespace {

using SyncFromWorldSystemWorld = world::SystemWorld<
    world::Reads<
        world::FixedTime,
        RigidBodyComponent,
        LockedAxesComponent,
        ColliderComponent,
        SensorComponent,
        CharacterControllerComponent,
        CharacterExternalControlComponent,
        RagdollComponent,
        SurfaceMaterialsTuningParams,
        PhysicsLayersTuningParams>,
    world::Writes<
        PhysicsWorld,
        world::TransformComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent>,
    world::Sends<>,
    world::Takes<TeleportRequest, SetVelocityRequest, RagdollRecoverRequest>>;

void SyncFromWorld(SyncFromWorldSystemWorld& World) {
    World.GetResource<PhysicsWorld>().SyncFromWorld(World, World.GetResource<world::FixedTime>().DeltaSec);
}

using StepSystemWorld = world::SystemWorld<
    world::Reads<
        world::FixedTime,
        world::TransformComponent,
        CharacterControllerComponent,
        CharacterMoveInputComponent,
        CharacterExternalControlComponent,
        RagdollComponent,
        SensorComponent>,
    world::Writes<
        PhysicsWorld,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent,
        SensorRuntimeComponent,
        CollisionMessage,
        SensorEnteredMessage,
        SensorExitedMessage>,
    world::Sends<>,
    world::Takes<BodyImpulseRequest, CharacterJumpRequest, CharacterRootMotionRequest, CharacterAnimationTurnRequest>>;

void Step(StepSystemWorld& World) {
    World.GetResource<PhysicsWorld>().Step(World, World.GetResource<world::FixedTime>().DeltaSec);
}

using SyncToWorldSystemWorld = world::SystemWorld<
    world::Reads<CharacterControllerComponent, CharacterExternalControlComponent, RagdollComponent>,
    world::Writes<
        PhysicsWorld,
        world::TransformComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerRuntimeComponent,
        RagdollRuntimeComponent>>;

void SyncToWorld(SyncToWorldSystemWorld& World) {
    World.GetResource<PhysicsWorld>().SyncToWorld(World);
}

using DebugDrawSystemWorld = world::SystemWorld<
    world::Reads<
        world::DebugDrawParams,
        PhysicsWorld,
        world::TransformComponent,
        ColliderComponent,
        SensorComponent,
        RigidBodyComponent,
        RigidBodyRuntimeComponent,
        CharacterControllerComponent,
        CharacterControllerRuntimeComponent,
        CharacterExternalControlComponent>,
    world::Writes<world::DebugDrawBuffer>>;

void EmitDebugDraw(DebugDrawSystemWorld& World) {
    const world::DebugDrawParams& Show = World.GetResource<world::DebugDrawParams>();
    if (!Show.PhysicsColliders && !Show.PhysicsContacts && !Show.PhysicsVelocities && !Show.PhysicsConstraints) {
        return;
    }
    world::DebugDrawBuffer& Debug = World.GetResource<world::DebugDrawBuffer>();
    World.GetResource<PhysicsWorld>().EmitDebugDraw(
        World,
        Debug,
        Debug.GetViewOrigin(),
        {
            .DrawColliders = Show.PhysicsColliders,
            .DrawContacts = Show.PhysicsContacts,
            .DrawVelocities = Show.PhysicsVelocities,
            .DrawConstraints = Show.PhysicsConstraints,
        }
    );
}

}  // namespace

core::Result<void> AddPhysicsSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PhysicsWorld& Physics
) {
    TargetWorld.SetService(Physics);
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "physics.sync_from_world",
                 .Stage = world::SystemStage::Physics,
                 .InPause = world::WhilePaused::RunsInAnyPause},
                &SyncFromWorld,
                PhysicsWrite
            )
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem({.Name = "physics.step", .Stage = world::SystemStage::Physics}, &Step, PhysicsWrite)
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "physics.sync_to_world",
                 .Stage = world::SystemStage::Physics,
                 .After = {"physics.step"},
                 .InPause = world::WhilePaused::RunsInAnyPause},
                &SyncToWorld,
                PhysicsWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem({.Name = "physics.debug_draw", .Stage = world::SystemStage::Extract}, &EmitDebugDraw)
    );
}

}  // namespace plana::physics
