#include "plana/physics/PhysicsSystems.h"

#include "PhysicsWriteKey.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::physics {

namespace {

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

}  // namespace

bool AddPhysicsSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PhysicsWorld& Physics,
    std::string& OutError
) {
    TargetWorld.SetService(Physics);
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "physics.sync_to_world", .Stage = world::SystemStage::TransformSync},
            &SyncToWorld,
            PhysicsWrite
        ),
        OutError
    );
}

}  // namespace plana::physics
