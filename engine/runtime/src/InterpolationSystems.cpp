#include "InterpolationSystems.h"

#include <limits>
#include <vector>

#include "RuntimeWriteKey.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/cloth/ClothRuntimeComponent.h"
#include "plana/core/JobSystem.h"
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
        cloth::ClothRuntimeComponent,
        world::FixedTime>,
    world::Writes<world::PreviousGlobalTransformRuntimeComponent, core::JobSystem>>;

void RecordTickStartPoses(TickStartPoseWorld& World) {
    const u64 Tick = World.GetResource<world::FixedTime>().Tick;
    struct PoseCopy {
        const world::SkinningPalette* From = nullptr;
        world::SkinningPalette* To = nullptr;
    };
    std::vector<PoseCopy> Poses;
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
            const world::SkinningPalette* const Palette =
                Shown != nullptr && !Shown->ShowsLeaderPose ? cloth::FindShownPalette(World, Entity) : nullptr;
            if (Palette == nullptr) {
                Previous.SkinningMatrices = {};
            } else if (Previous.SkinningMatrices.GetRevision() != Palette->GetRevision()) {
                Poses.push_back({.From = Palette, .To = &Previous.SkinningMatrices});
            }
        }
    );
    constexpr u32 PosesPerJob = 64;
    core::JobSystem& Jobs = World.GetResource<core::JobSystem>();
    Jobs.Wait(Jobs.ParallelFor(static_cast<u32>(Poses.size()), PosesPerJob, [&Poses](u32 Begin, u32 End) {
        for (u32 Pose = Begin; Pose < End; ++Pose) {
            *Poses[Pose].To = *Poses[Pose].From;
        }
    }));
}

}  // namespace

core::Result<void> AddInterpolationSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "runtime.record_tick_start_poses",
             .Stage = world::SystemStage::Input,
             .After = {"water.move_seas"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &RecordTickStartPoses,
            RuntimeWrite
        )
    );
}

}  // namespace plana::runtime
