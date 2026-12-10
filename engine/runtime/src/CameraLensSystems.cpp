#include "CameraLensSystems.h"

#include "RuntimeWriteKey.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"

namespace plana::runtime {

namespace {

using CameraLensWorld =
    world::SystemWorld<world::Reads<world::DepthOfFieldComponent>, world::Writes<world::DepthOfFieldRuntimeComponent>>;

void MatchCameraLenses(CameraLensWorld& World) {
    World.MatchRuntimeComponents<world::DepthOfFieldRuntimeComponent>();
}

}  // namespace

bool AddCameraLensSystems(world::SystemScheduler& Systems, std::string& OutError) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "runtime.camera_lens", .Stage = world::SystemStage::Input},
            &MatchCameraLenses,
            RuntimeWrite
        ),
        OutError
    );
}

}  // namespace plana::runtime
