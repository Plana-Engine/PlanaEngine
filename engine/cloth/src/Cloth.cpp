#include "plana/cloth/Cloth.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include "plana/anim/AnimationCacheRuntimeComponent.h"
#include "plana/cloth/ClothRuntimeComponent.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Profiler.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::cloth {

struct ClothWriteKey {};

namespace {

constexpr ClothWriteKey ClothWrite{};

using ClothSystemWorld = world::SystemWorld<
    world::Reads<
        anim::SkinnedMeshComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::AnimationCacheRuntimeComponent,
        anim::SpringBoneComponent,
        anim::SpringBoneTuningParams,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        world::FixedTime>,
    world::Writes<ClothRuntimeComponent, ClothSolvers, core::JobSystem>>;

// The capsules of the body itself. A shape with flat ends stands for the cloth.
[[nodiscard]] std::vector<physics::ClothCollider> ListBodyColliders(const asset::HumanoidAvatarData& Avatar) {
    using enum asset::HumanoidBoneId;
    std::vector<physics::ClothCollider> Colliders;
    for (const asset::BodyShapeDescription& Shape : Avatar.BodyShapes) {
        const bool IsNearCloth = Shape.Bone == Hips || Shape.Bone == LeftUpperLeg || Shape.Bone == RightUpperLeg ||
            Shape.Bone == LeftLowerLeg || Shape.Bone == RightLowerLeg;
        const i32 Joint = Avatar.FindJointIndex(Shape.Bone);
        if (IsNearCloth && !Shape.FlatEnds && Joint >= 0) {
            Colliders.push_back({
                .Joint = static_cast<u32>(Joint),
                .StartM = Shape.StartM,
                .EndM = Shape.EndM,
                .StartRadiusM = Shape.StartRadiusM,
                .EndRadiusM = Shape.EndRadiusM,
            });
        }
    }
    return Colliders;
}

struct ClothWork {
    const physics::ClothSolver* Solver = nullptr;
    const asset::ClothAssetData* Cloth = nullptr;
    const anim::SkinnedMeshRuntimeComponent* Pose = nullptr;
    const anim::SpringBoneComponent* Spring = nullptr;
    const world::GlobalTransformComponent* Transform = nullptr;
    ClothRuntimeComponent* Run = nullptr;
};

[[nodiscard]] const physics::ClothSolver& FindSolver(
    ClothSolvers& Solvers,
    const asset::SkeletonAssetPtr& Skeleton,
    const asset::HumanoidAvatarPtr& Avatar
) {
    ClothSolvers::Entry& Entry = Solvers.OfSkeleton[Skeleton];
    if (Entry.Solver == nullptr || Entry.Avatar != Avatar) {
        Entry.Avatar = Avatar;
        Entry.Solver = std::make_shared<physics::ClothSolver>(Skeleton, ListBodyColliders(*Avatar));
    }
    return *Entry.Solver;
}

[[nodiscard]] core::Vec3 WindAt(const anim::SpringBoneWindParams& Wind, f64 TimeSec) {
    const auto Phase = static_cast<f32>(std::fmod(TimeSec * static_cast<f64>(Wind.GustFrequencyHz), 1.0));
    const f32 Gust = 0.5f + 0.5f * std::sin(Phase * 2.0f * std::numbers::pi_v<f32>);
    return core::SafeNormalize(Wind.Direction, core::Axis::Right) * (Wind.Strength + Wind.GustStrength * Gust);
}

void StepCloth(const ClothWork& Work, const world::FixedTime& Time, const anim::SpringBoneTuningParams& Tuning) {
    ClothRuntimeComponent& Run = *Work.Run;
    const std::vector<core::Mat4>& Skinning = Work.Pose->SkinningMatrices.Get();
    const bool Simulates = Work.Solver != nullptr;
    const bool Paused = Time.DeltaSec <= 0.0f;
    if (Simulates && Paused && Run.Simulation.HeldBy == Skinning) {
        return;
    }
    std::vector<core::Mat4>& Shown = Run.ShownMatrices.Edit();
    Shown.resize(Skinning.size() + Work.Cloth->Vertices.size());
    std::ranges::copy(Skinning, Shown.begin());
    const std::span<core::Mat4> ClothMatrices = std::span(Shown).subspan(Skinning.size());
    if (!Simulates || Paused) {
        Run.Simulation = {};
        physics::FollowBones(*Work.Cloth, Skinning, ClothMatrices);
        return;
    }
    const world::GlobalTransformComponent& Transform = *Work.Transform;
    if (std::exchange(Run.TeleportSerial, Transform.TeleportSerial) != Transform.TeleportSerial) {
        Run.Simulation = {};
    }
    const f32 InverseScale = 1.0f / std::max(std::abs(Transform.Scale.y), 1e-4f);
    const core::Vec3 MoveM{Transform.Position.OffsetFrom(std::exchange(Run.EntityPosition, Transform.Position))};
    const anim::SpringBoneComponent& Spring = *Work.Spring;
    Work.Solver->Step(
        {
            .DeltaSec = Time.DeltaSec,
            .EntityRotation = Transform.Rotation,
            .EntityMoveM = MoveM * InverseScale,
            .GravityMps2 = core::Vec3{0.0f, -9.81f, 0.0f} * (Spring.GravityScale * Tuning.GravityScale * InverseScale),
            .WindMps =
                WindAt(Tuning.Wind, static_cast<f64>(Time.Tick) * Time.StepSec) * (Spring.WindScale * InverseScale),
            .AirDragPerSec = 3.0f * std::max(0.0f, Spring.DragScale * Tuning.DragScale),
            .FreedomScale = 1.0f / std::max(0.1f, Spring.StiffnessScale * Tuning.StiffnessScale),
            .ModelMatrices = Work.Pose->ModelSpaceMatrices,
            .SkinningMatrices = Skinning,
        },
        Run.Simulation,
        ClothMatrices
    );
}

void SimulateCloth(ClothSystemWorld& World) {
    PLANA_PROFILE_SCOPE("Cloth::Simulate");
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    const anim::SpringBoneTuningParams& Tuning = World.GetResource<anim::SpringBoneTuningParams>();
    ClothSolvers& Solvers = World.GetResource<ClothSolvers>();
    std::vector<ClothWork> Works;
    World.Each<anim::SkinnedMeshRuntimeComponent, anim::AnimationCacheRuntimeComponent, ClothRuntimeComponent>(
        [&](world::EntityId Entity,
            const anim::SkinnedMeshRuntimeComponent& Pose,
            const anim::AnimationCacheRuntimeComponent& Cache,
            ClothRuntimeComponent& Run) {
            const bool HasCloth = Cache.Skeleton != nullptr && !Cache.Skeleton->Cloth.IsEmpty() &&
                Pose.SkinningMatrices.Get().size() == Cache.Skeleton->Joints.size();
            if (!HasCloth || Pose.ShowsLeaderPose) {
                Run = {};
                return;
            }
            const auto* const Spring = World.TryGet<anim::SpringBoneComponent>(Entity);
            const auto* const Transform = World.TryGet<world::GlobalTransformComponent>(Entity);
            const bool Simulates = Tuning.Enabled && Spring != nullptr && Spring->Enabled && Transform != nullptr &&
                Cache.Avatar != nullptr && !Pose.LooksSmall && world::IsShown(World, Entity);
            Works.push_back({
                .Solver = Simulates ? &FindSolver(Solvers, Cache.Skeleton, Cache.Avatar) : nullptr,
                .Cloth = &Cache.Skeleton->Cloth,
                .Pose = &Pose,
                .Spring = Spring,
                .Transform = Transform,
                .Run = &Run,
            });
        }
    );
    // Only the solvers hold the skeletons that nobody wears any more.
    std::erase_if(Solvers.OfSkeleton, [](const auto& Entry) {
        return Entry.first.use_count() <= 2;
    });
    core::JobSystem& Jobs = World.GetResource<core::JobSystem>();
    const auto StepRange = [&](u32 Begin, u32 End) {
        for (u32 Index = Begin; Index < End; ++Index) {
            StepCloth(Works[Index], Time, Tuning);
        }
    };
    const auto WorkCount = static_cast<u32>(Works.size());
    if (WorkCount >= 2u && Jobs.IsInitialized()) {
        Jobs.Wait(Jobs.ParallelFor(WorkCount, 1u, StepRange));
    } else {
        StepRange(0u, WorkCount);
    }
}

}  // namespace

const core::TypeDescriptor& ClothRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ClothRuntimeComponent>(
            "Hanging cloth carried from tick to tick (runtime only, stepped by cloth.simulate)"
        )
            .Field("TeleportSerial", &ClothRuntimeComponent::TeleportSerial)
            .Build();
    return Description;
}

void RegisterClothTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ClothRuntimeComponent>();
}

core::Result<void> AddClothSystems(world::SystemScheduler& Systems, world::World& TargetWorld, ClothSolvers& Solvers) {
    TargetWorld.SetService(Solvers);
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "cloth.simulate",
             .Stage = world::SystemStage::Animation,
             .After = {"anim.finish"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &SimulateCloth,
            ClothWrite
        ),
    });
}

}  // namespace plana::cloth
