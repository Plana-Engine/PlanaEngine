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

// After the animation stages placed the bone sockets: the world poses again, so a child on a bone socket follows the
// bone posed this tick. Nothing to do in a world without bone sockets.
void SyncAnimatedTransformsSystem(TransformSyncWorld& World) {
    bool AnySocket = false;
    World.Each<BoneSocketRuntimeComponent>([&](EntityId /*Entity*/, const BoneSocketRuntimeComponent&) {
        AnySocket = true;
    });
    if (AnySocket) {
        SyncTransforms(World);
    }
}

}  // namespace

core::Result<void> AddWorldSystems(SystemScheduler& Systems) {
    if (core::Result<void> Added = Systems.AddSyncPoint("world.apply_commands", SystemStage::PrePhysics); !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(MakeSystem(
            {.Name = "world.sync_tick_start_transforms", .Stage = SystemStage::Input},
            &SyncTransformsSystem,
            WorldWrite
        ));
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(MakeSystem(
            {.Name = "world.sync_transforms", .Stage = SystemStage::TransformSync},
            &SyncTransformsSystem,
            WorldWrite
        ));
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(MakeSystem(
            {.Name = "world.sync_camera_transforms", .Stage = SystemStage::PostPhysics},
            &SyncTransformsSystem,
            WorldWrite
        ));
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(MakeSystem(
            {.Name = "world.sync_frame_transforms", .Stage = SystemStage::FrameUpdate},
            &SyncTransformsSystem,
            WorldWrite
        ));
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddSystem(MakeSystem(
            {.Name = "world.select_active_camera", .Stage = SystemStage::FrameUpdate},
            &SelectActiveCameraSystem,
            WorldWrite
        ));
        !Added) {
        return Added;
    }
    return Systems.AddSystem(MakeSystem(
        {.Name = "world.sync_animated_transforms", .Stage = SystemStage::Animation},
        &SyncAnimatedTransformsSystem,
        WorldWrite
    ));
}

}  // namespace plana::world
