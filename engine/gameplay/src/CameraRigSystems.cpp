#include "plana/gameplay/CameraRigSystems.h"

#include "GameplayWriteKey.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/physics/PhysicsWorld.h"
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

}  // namespace

bool AddCameraRigSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    CameraRigEngine& Rigs,
    std::string& OutError
) {
    TargetWorld.SetService(Rigs);
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.camera_rig", .Stage = world::SystemStage::PostPhysics},
            &StepCameraRigs,
            GameplayWrite
        ),
        OutError
    );
}

}  // namespace plana::gameplay
