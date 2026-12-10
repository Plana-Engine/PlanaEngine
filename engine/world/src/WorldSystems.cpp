#include "plana/world/WorldSystems.h"

#include "TransformSync.h"
#include "WorldWriteKey.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"

namespace plana::world {

namespace {

void SyncTransformsSystem(TransformSyncWorld& World) {
    SyncTransforms(World);
}

}  // namespace

bool AddWorldSystems(SystemScheduler& Systems, std::string& OutError) {
    return Systems.AddSyncPoint("world.apply_commands", SystemStage::PrePhysics, OutError) &&
        Systems.AddSystem(
            MakeSystem(
                {.Name = "world.sync_transforms", .Stage = SystemStage::TransformSync},
                &SyncTransformsSystem,
                WorldWrite
            ),
            OutError
        );
}

}  // namespace plana::world
