#include "InterpolationSystems.h"

#include <limits>

#include "RuntimeWriteKey.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::runtime {

namespace {

using TickStartPoseWorld = world::SystemWorld<
    world::Reads<
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::CameraComponent,
        anim::SkinnedMeshRuntimeComponent,
        world::FixedTime>,
    world::Writes<world::PreviousGlobalTransformRuntimeComponent>>;

void RecordTickStartPoses(TickStartPoseWorld& World) {
    const u64 Tick = World.GetResource<world::FixedTime>().Tick;
    World.Each<world::PreviousGlobalTransformRuntimeComponent>(
        [&](world::EntityId Entity, world::PreviousGlobalTransformRuntimeComponent& Previous) {
            const auto* Current = World.TryGet<world::GlobalTransformComponent>(Entity);
            if (Current == nullptr) {
                Previous.Tick = std::numeric_limits<u64>::max();
                return;
            }
            const auto* Camera = World.TryGet<world::CameraComponent>(Entity);
            Previous.Position = Current->Position;
            Previous.Rotation = Current->Rotation;
            Previous.Scale = Current->Scale;
            Previous.TeleportSerial = Current->TeleportSerial;
            Previous.CameraCutSerial = Camera != nullptr ? Camera->CutSerial : 0u;
            Previous.Tick = Tick;
            Previous.Shown = world::IsShown(World, Entity);
            const auto* Shown = World.TryGet<anim::SkinnedMeshRuntimeComponent>(Entity);
            if (Shown != nullptr && !Shown->ShowsLeaderPose) {
                Previous.SkinningMatrices.assign(Shown->SkinningMatrices.begin(), Shown->SkinningMatrices.end());
            } else {
                Previous.SkinningMatrices.clear();
            }
        }
    );
}

}  // namespace

core::Result<void> AddInterpolationSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "runtime.record_tick_start_poses",
             .Stage = world::SystemStage::Input,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &RecordTickStartPoses,
            RuntimeWrite
        )
    );
}

}  // namespace plana::runtime
