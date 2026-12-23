#include "plana/world/WorldSystems.h"

#include "ActiveCameraSystem.h"
#include "TransformSync.h"
#include "WorldWriteKey.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"

namespace plana::world {

namespace {

void SyncTransformsSystem(TransformSyncWorld& World) {
    SyncTransforms(World);
}

void SyncAnimatedTransformsSystem(TransformSyncWorld& World) {
    if (World.Find<BoneSocketRuntimeComponent>().IsValid()) {
        SyncTransforms(World);
    }
}

}  // namespace

core::Result<void> AddWorldSystems(SystemScheduler& Systems) {
    return Systems.AddSystems({
        MakeSystem(
            {.Name = "world.sync_tick_start_transforms",
             .Stage = SystemStage::Input,
             .InPause = WhilePaused::RunsInAnyPause},
            &SyncTransformsSystem,
            WorldWrite
        ),
        MakeSystem(
            {.Name = "world.sync_transforms", .Stage = SystemStage::Physics, .InPause = WhilePaused::RunsInAnyPause},
            &SyncTransformsSystem,
            WorldWrite
        ),
        MakeSystem(
            {.Name = "world.sync_camera_transforms",
             .Stage = SystemStage::Gameplay,
             .InPause = WhilePaused::RunsInAnyPause},
            &SyncTransformsSystem,
            WorldWrite
        ),
        MakeSystem(
            {.Name = "world.sync_frame_transforms", .Stage = SystemStage::FrameUpdate},
            &SyncTransformsSystem,
            WorldWrite
        ),
        MakeSystem(
            {.Name = "world.select_active_camera", .Stage = SystemStage::FrameUpdate},
            &SelectActiveCameraSystem,
            WorldWrite
        ),
        MakeSystem(
            {.Name = "world.sync_animated_transforms",
             .Stage = SystemStage::Animation,
             .InPause = WhilePaused::RunsInAnyPause},
            &SyncAnimatedTransformsSystem,
            WorldWrite
        ),
    });
}

}  // namespace plana::world
