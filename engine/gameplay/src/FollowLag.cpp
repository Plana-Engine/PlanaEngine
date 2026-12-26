#include "plana/gameplay/FollowLag.h"

#include <optional>

#include "GameplayWriteKey.h"
#include "RigLook.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

using FollowLagWorld = world::SystemWorld<
    world::Reads<
        world::FollowLagComponent,
        world::ChildOfComponent,
        world::TransformComponent,
        world::GlobalTransformComponent,
        world::CameraComponent,
        ThirdPersonCameraComponent,
        FixedAngleCameraComponent,
        PlayerComponent,
        world::FixedTime>,
    world::Writes<world::FollowLagRuntimeComponent>>;

struct FollowedPlace {
    world::EntityId Entity{};
    core::WorldPosition64 Point{};
    u32 TeleportSerial = 0;
};

template <typename RigComponent>
[[nodiscard]] std::optional<FollowedPlace> FindRigPivot(
    const FollowLagWorld& World,
    const RigComponent& Rig,
    world::EntityId Pivot
) {
    const auto* Transform = World.TryGet<world::TransformComponent>(Pivot);
    if (!Rig.Enabled || Transform == nullptr) {
        return std::nullopt;
    }
    return FollowedPlace{
        .Entity = Pivot,
        .Point = Transform->Position.Translated(Rig.PivotOffsetM),
        .TeleportSerial = Transform->TeleportSerial,
    };
}

[[nodiscard]] std::optional<FollowedPlace> FindFollowedPlace(
    const FollowLagWorld& World,
    world::EntityId Entity,
    const world::FollowLagRuntimeComponent& Run
) {
    if (const auto* Rig = World.TryGet<ThirdPersonCameraComponent>(Entity)) {
        return FindRigPivot(World, *Rig, FindOrbitPivot(World, *Rig));
    }
    if (const auto* Rig = World.TryGet<FixedAngleCameraComponent>(Entity)) {
        return FindRigPivot(World, *Rig, FindFollowedEntity(World, *Rig));
    }
    const auto* Child = World.TryGet<world::ChildOfComponent>(Entity);
    const world::EntityId Parent = Child != nullptr ? World.Resolve(Child->Parent) : world::EntityId{};
    const auto* Global = World.TryGet<world::GlobalTransformComponent>(Entity);
    if (Global == nullptr || !World.Has<world::GlobalTransformComponent>(Parent)) {
        return std::nullopt;
    }
    return FollowedPlace{
        .Entity = Parent,
        .Point = Global->Position.Translated(-Run.BehindM),
        .TeleportSerial = Global->TeleportSerial,
    };
}

[[nodiscard]] bool CanFollow(const FollowLagWorld& World, world::EntityId Entity) {
    const auto* Child = World.TryGet<world::ChildOfComponent>(Entity);
    return (Child != nullptr && Child->Parent.IsSet()) || World.Has<ThirdPersonCameraComponent>(Entity) ||
        World.Has<FixedAngleCameraComponent>(Entity);
}

[[nodiscard]] core::Vec3 TrailBehind(const world::FollowLagComponent& Lag, const core::Vec3& BehindM, f32 DeltaSec) {
    const core::Vec3 LeftM = BehindM * (1.0f - core::SmoothingBlend(Lag.CatchUpRatePerSec, DeltaSec));
    const f32 DistanceM = glm::length(LeftM);
    constexpr f32 ArrivedM = 1.0e-5f;
    if (DistanceM < ArrivedM) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    return DistanceM > Lag.MaxDistanceM ? LeftM * (Lag.MaxDistanceM / DistanceM) : LeftM;
}

void StepFollowLags(FollowLagWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<world::FollowLagComponent, world::FollowLagRuntimeComponent>(
        [&](world::EntityId Entity, const world::FollowLagComponent& Lag, const world::FollowLagRuntimeComponent& Run) {
            world::FollowLagRuntimeComponent Next{.FollowsNothing = !CanFollow(World, Entity)};
            if (Next.FollowsNothing && !Run.FollowsNothing) {
                PLANA_LOG_WARN(
                    "FollowLag does nothing on entity {}: it needs a ChildOf parent, a ThirdPersonCamera or a "
                    "FixedAngleCamera",
                    World.GetUuid(Entity).ToString()
                );
            }
            if (const std::optional<FollowedPlace> Place = FindFollowedPlace(World, Entity, Run)) {
                const auto* Camera = World.TryGet<world::CameraComponent>(Entity);
                Next.Followed = World.MakeRef(Place->Entity);
                Next.FollowedPoint = Place->Point;
                Next.CutSerial = Place->TeleportSerial + (Camera != nullptr ? Camera->CutSerial : 0u);
                if (Next.Followed.Id == Run.Followed.Id && Next.CutSerial == Run.CutSerial) {
                    const core::Vec3 MovedM{Place->Point.OffsetFrom(Run.FollowedPoint)};
                    Next.PreviousBehindM = Run.BehindM;
                    Next.BehindM = TrailBehind(Lag, Run.BehindM - MovedM, DeltaSec);
                }
            }
            World.Set(Entity, Next);
        }
    );
}

}  // namespace

core::Result<void> AddFollowLagSystems(world::SystemScheduler& Systems) {
    // Runs in a pause too: a paused tick makes the previous lag equal the current one, which holds the drawn view.
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.follow_lag",
             .Stage = world::SystemStage::PostPhysics,
             .InPause = world::WhilePaused::RunsInAnyPause},
            &StepFollowLags,
            GameplayWrite
        )
    );
}

}  // namespace plana::gameplay
