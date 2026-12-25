#include "plana/anim/AnimationSystems.h"

#include <algorithm>
#include <iterator>
#include <string>

#include "AnimationWriteKey.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/PathText.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::anim {

namespace {

using PrepareSystemWorld = world::SystemWorld<
    world::Reads<
        SkinnedMeshComponent,
        LeaderPoseComponent,
        world::GlobalVisibilityComponent,
        AnimatorComponent,
        AnimationClipPlayerComponent,
        AnimationGraphPlayerComponent,
        FootPlacementComponent,
        FootPlacementRuntimeComponent,
        LocomotionInputRuntimeComponent,
        FootLockComponent,
        LocomotionLeanComponent,
        StrideWarpingComponent,
        LandingAbsorptionComponent,
        CrouchPoseComponent,
        LookAtIkComponent,
        HandIkComponent,
        ExpressionComponent,
        SpringBoneComponent,
        world::TransformComponent,
        world::GlobalTransformComponent,
        world::BoneSocketComponent,
        world::ChildOfComponent,
        world::FixedTime,
        world::ActiveCamera,
        AnimationTuningParams,
        SpringBoneTuningParams,
        AnimationEngine>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        AnimationCacheRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationWorldState,
        CharacterModelsResource,
        asset::AssetManager>,
    world::Sends<>,
    world::Takes<AnimationExternalDriveRequest, AnimationActionRequest, AnimationUpperBodyActionRequest>>;

void ListCharacterModels(PrepareSystemWorld& World) {
    const asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();
    CharacterModelsResource& Listed = World.GetResource<CharacterModelsResource>();
    const u64 Revision = Assets.GetManifestRevision();
    if (Listed.AssetManifestRevision == Revision) {
        return;
    }
    Listed = CharacterModelsResource{.AssetManifestRevision = Revision};
    for (const asset::CookedModelEntry& Model : Assets.ListHumanoidModels()) {
        Listed.Models.push_back(
            CharacterModel{
                .Mesh = core::MeshPath(core::PathText{Model.SourceLogicalPath}),
                .Skeleton = core::SkeletonPath(core::PathText{Model.SkeletonLogicalPath}),
                .Avatar = core::AvatarPath(core::PathText{Model.AvatarLogicalPath}),
            }
        );
    }
}

void Prepare(PrepareSystemWorld& World) {
    ListCharacterModels(World);
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    if (!Time.IsPaused()) {
        World.Each<AnimatorRuntimeComponent>([](world::EntityId, AnimatorRuntimeComponent& Run) {
            Run.PendingRootMotion = RootMotionDelta{};
        });
    }
    core::WorldPosition64 ViewerPosition{0.0, 0.0, 0.0};
    if (const auto* Active = World.TryGetResource<world::ActiveCamera>(); Active != nullptr) {
        if (const auto* CameraTransform = World.TryGet<world::GlobalTransformComponent>(Active->Entity)) {
            ViewerPosition = CameraTransform->Position;
        }
    }
    const AnimationTuningParams& Params = World.GetResource<AnimationTuningParams>();
    World.GetResource<AnimationEngine>().Prepare(
        World,
        World.GetResource<asset::AssetManager>(),
        AnimationPrepareOptions{
            .DeltaSec = Time.DeltaSec,
            .ViewerPosition = ViewerPosition,
            .Throttle =
                {
                    .Enabled = Params.EnableLodThrottling,
                    .HalfRateDistanceM = Params.LodHalfRateDistanceM,
                    .QuarterRateDistanceM =
                        std::max(Params.LodHalfRateDistanceM + 1.0f, Params.LodQuarterRateDistanceM),
                },
            .WaitForAssets = Time.Deterministic,
        }
    );
}

using StageSystemWorld = world::SystemWorld<
    world::Reads<
        SkinnedMeshComponent,
        LeaderPoseComponent,
        world::GlobalVisibilityComponent,
        AnimatorComponent,
        AnimationClipPlayerComponent,
        AnimationGraphPlayerComponent,
        FootPlacementComponent,
        FootPlacementRuntimeComponent,
        LocomotionInputRuntimeComponent,
        FootLockComponent,
        LocomotionLeanComponent,
        StrideWarpingComponent,
        LandingAbsorptionComponent,
        CrouchPoseComponent,
        LookAtIkComponent,
        HandIkComponent,
        ExpressionComponent,
        SpringBoneComponent,
        AnimationEngine>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        AnimationCacheRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        core::JobSystem>>;

template <AnimationStage Stage>
void RunStage(StageSystemWorld& World) {
    World.GetResource<AnimationEngine>().RunStage(Stage, World, World.GetResource<core::JobSystem>());
}

using FinishSystemWorld = world::SystemWorld<
    world::Reads<
        SkinnedMeshComponent,
        LeaderPoseComponent,
        world::GlobalVisibilityComponent,
        AnimatorComponent,
        AnimationClipPlayerComponent,
        AnimationGraphPlayerComponent,
        FootPlacementComponent,
        FootPlacementRuntimeComponent,
        LocomotionInputRuntimeComponent,
        FootLockComponent,
        LocomotionLeanComponent,
        StrideWarpingComponent,
        LandingAbsorptionComponent,
        CrouchPoseComponent,
        LookAtIkComponent,
        HandIkComponent,
        ExpressionComponent,
        SpringBoneComponent,
        world::BoneSocketComponent,
        world::ChildOfComponent,
        AnimationEngine>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        AnimationCacheRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationNotifyMessage,
        asset::AssetManager,
        core::JobSystem>>;

void Finish(FinishSystemWorld& World) {
    World.GetResource<AnimationEngine>()
        .Finish(World, World.GetResource<asset::AssetManager>(), World.GetResource<core::JobSystem>());
}

using RagdollPoseSystemWorld = world::SystemWorld<
    world::Reads<SkinnedMeshComponent, AnimatorComponent, world::TransformComponent, world::FixedTime, AnimationEngine>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        AnimationCacheRuntimeComponent,
        asset::AssetManager>,
    world::Sends<>,
    world::Takes<AnimationRagdollPoseRequest>>;

void ApplyRagdollPoses(RagdollPoseSystemWorld& World) {
    const AnimationEngine& Animation = World.GetResource<AnimationEngine>();
    asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();
    const bool WaitForAssets = World.GetResource<world::FixedTime>().Deterministic;
    for (const AnimationRagdollPoseRequest& Request : World.TakeRequests<AnimationRagdollPoseRequest>()) {
        Animation.ApplyRagdollWorldPoses(World, Assets, World.Resolve(Request.Target), Request.Limbs, WaitForAssets);
    }
}

[[nodiscard]] world::SystemPlacement PlacementOf(AnimationStage Stage) {
    const auto Found = std::ranges::find(AnimationStageOrder, Stage, &AnimationStageSystem::Stage);
    world::SystemPlacement Placement{
        .Name = std::string(Found->SystemName),
        .Stage = world::SystemStage::Animation,
        .InPause = world::WhilePaused::RunsInAnyPause,
    };
    if (Found != AnimationStageOrder.begin()) {
        Placement.After.emplace_back(std::prev(Found)->SystemName);
    }
    if (Stage == AnimationStage::Finish) {
        Placement.Before.emplace_back("world.sync_animated_transforms");
    }
    return Placement;
}

template <AnimationStage Stage>
[[nodiscard]] world::SystemDescription MakeStageSystem() {
    return world::MakeSystem(PlacementOf(Stage), &RunStage<Stage>, AnimationWrite);
}

}  // namespace

core::Result<void> AddAnimationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    AnimationEngine& Animation
) {
    TargetWorld.SetService(Animation);
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "anim.ragdoll_pose", .Stage = world::SystemStage::Physics},
            &ApplyRagdollPoses,
            AnimationWrite
        ),
        world::MakeSystem(PlacementOf(AnimationStage::Prepare), &Prepare, AnimationWrite),
        MakeStageSystem<AnimationStage::State>(),
        MakeStageSystem<AnimationStage::Trajectory>(),
        MakeStageSystem<AnimationStage::MotionMatching>(),
        MakeStageSystem<AnimationStage::Pose>(),
        MakeStageSystem<AnimationStage::Adjust>(),
        MakeStageSystem<AnimationStage::SpringBone>(),
        world::MakeSystem(PlacementOf(AnimationStage::Finish), &Finish, AnimationWrite),
    });
}

}  // namespace plana::anim
