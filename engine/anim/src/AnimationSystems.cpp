#include "plana/anim/AnimationSystems.h"

#include <algorithm>

#include "AnimationWriteKey.h"
#include "SkeletonDebugDraw.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationTuning.h"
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
        SpringBoneTuningParams>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationEngine,
        asset::AssetManager>,
    world::Sends<>,
    world::Takes<AnimationExternalDriveRequest, AnimationActionRequest, AnimationUpperBodyActionRequest>>;

// The viewer (the active camera) and the animation tuning's LOD distances, then AnimationEngine::Prepare. The last
// tick's root motion was handed to physics earlier this tick (character.root_motion_handoff), so this tick gathers its
// own; with no time passing nothing was handed over and the motion still waits for the next tick that moves.
void Prepare(PrepareSystemWorld& World) {
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    if (!Time.IsPaused()) {
        World.Each<AnimatorRuntimeComponent>([](world::EntityId /*Entity*/, AnimatorRuntimeComponent& Run) {
            Run.PendingRootMotion = RootMotionDelta{};
        });
    }
    AnimationEngine& Animation = World.GetResource<AnimationEngine>();
    core::WorldPosition64 ViewerPosition{0.0, 0.0, 0.0};
    if (const auto* Active = World.TryGetResource<world::ActiveCamera>(); Active != nullptr) {
        if (const auto* CameraTransform = World.TryGet<world::GlobalTransformComponent>(Active->Entity)) {
            ViewerPosition = CameraTransform->Position;
        }
    }
    Animation.SetViewerWorldPosition(ViewerPosition);
    const AnimationTuningParams& Params = World.GetResource<AnimationTuningParams>();
    Animation.SetLodThrottleConfig(
        AnimationLodThrottleConfig{
            .Enabled = Params.EnableLodThrottling,
            .HalfRateDistanceM = Params.LodHalfRateDistanceM,
            .QuarterRateDistanceM = std::max(Params.LodHalfRateDistanceM + 1.0f, Params.LodQuarterRateDistanceM),
        }
    );
    Animation
        .Prepare(World, World.GetResource<asset::AssetManager>(), static_cast<f32>(Time.DeltaSec), Time.Deterministic);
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
        SpringBoneComponent>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationEngine,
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
        world::ChildOfComponent>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationNotifyMessage,
        AnimationEngine,
        asset::AssetManager,
        core::JobSystem>>;

void Finish(FinishSystemWorld& World) {
    World.GetResource<AnimationEngine>()
        .Finish(World, World.GetResource<asset::AssetManager>(), World.GetResource<core::JobSystem>());
}

using RagdollPoseSystemWorld = world::SystemWorld<
    world::Reads<SkinnedMeshComponent, AnimatorComponent, world::TransformComponent, world::FixedTime>,
    world::Writes<AnimatorRuntimeComponent, SkinnedMeshRuntimeComponent, AnimationEngine, asset::AssetManager>,
    world::Sends<>,
    world::Takes<AnimationRagdollPoseRequest>>;

// The limb poses character.humanoid_post_physics read from the ragdolls this tick, in the order sent.
void ApplyRagdollPoses(RagdollPoseSystemWorld& World) {
    AnimationEngine& Animation = World.GetResource<AnimationEngine>();
    asset::AssetManager& Assets = World.GetResource<asset::AssetManager>();
    const bool WaitForAssets = World.GetResource<world::FixedTime>().Deterministic;
    for (const AnimationRagdollPoseRequest& Request : World.TakeRequests<AnimationRagdollPoseRequest>()) {
        Animation.ApplyRagdollWorldPoses(World, Assets, World.Resolve(Request.Target), Request.Limbs, WaitForAssets);
    }
}

[[nodiscard]] world::SystemPlacement PlacementOf(AnimationStage Stage) {
    const auto Found = std::ranges::find(AnimationStageOrder, Stage, &AnimationStageSystem::Stage);
    return {.Name = std::string(Found->SystemName), .Stage = world::SystemStage::Animation};
}

template <AnimationStage Stage>
[[nodiscard]] core::Result<void> AddStage(world::SystemScheduler& Systems) {
    return Systems.AddSystem(world::MakeSystem(PlacementOf(Stage), &RunStage<Stage>, AnimationWrite));
}

}  // namespace

core::Result<void> AddAnimationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    AnimationEngine& Animation
) {
    TargetWorld.SetService(Animation);
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "anim.ragdoll_pose", .Stage = world::SystemStage::PostPhysics},
                &ApplyRagdollPoses,
                AnimationWrite
            )
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added =
            Systems.AddSystem(world::MakeSystem(PlacementOf(AnimationStage::Prepare), &Prepare, AnimationWrite));
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStage<AnimationStage::State>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStage<AnimationStage::Trajectory>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStage<AnimationStage::MotionMatching>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStage<AnimationStage::Pose>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStage<AnimationStage::Adjust>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStage<AnimationStage::SpringBone>(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added =
            Systems.AddSystem(world::MakeSystem(PlacementOf(AnimationStage::Finish), &Finish, AnimationWrite));
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "anim.skeleton_debug_draw", .Stage = world::SystemStage::Extract},
            &EmitSkeletonDebugDraw
        )
    );
}

}  // namespace plana::anim
