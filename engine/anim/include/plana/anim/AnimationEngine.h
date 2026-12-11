#pragma once

#include <array>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/HumanoidRetargeter.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/anim/SpringBoneRuntimeComponent.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::anim {

void SampleAnimationClip(
    const asset::SkeletonAssetData& Skeleton,
    const asset::AnimationAssetData& Clip,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses
);

void BlendLocalPoses(
    std::span<const JointLocalTransform> PoseA,
    std::span<const JointLocalTransform> PoseB,
    f32 Alpha,
    std::vector<JointLocalTransform>& OutBlended
);

struct AnimationLodThrottleConfig {
    bool Enabled = false;
    f32 HalfRateDistanceM = 28.0f;
    f32 QuarterRateDistanceM = 55.0f;
};

// The animation of a tick runs as these systems, in this order (each its own scheduler system, so Inspect shows its
// time and DevTools can turn one off: without anim.adjust the base pose is shown as sampled):
// prepare: takes the animation requests, adds missing AnimatorRuntime, SkinnedMeshRuntime and SpringBoneRuntime
// components, resolves assets, picks the entities
//          evaluated this tick (distance throttling);
// state:   advances the Animator clocks and the state machine (the state played, transition snapshot, turn-around);
// trajectory: predicts the path of characters that use motion matching (AnimatorRuntimeComponent::Trajectory);
// motion_matching: builds the query from that path and the frame playing, searches the database and decides a jump;
// pose:    samples the base pose (clip, blend space or the motion matching frame, root motion, transition,
//          upper-body layer);
// adjust:  locomotion adjustments (lean, crouch, landing, stride warping, foot placement, foot lock), look-at and hand
//          IK;
// spring_bone: SpringBone secondary physics on the adjusted pose (SpringBoneRuntimeComponent), before the palette is
//          used;
// finish:  morphs and expressions, notifies, bone sockets.
enum class AnimationStage : u8 {
    Prepare = 0,
    State = 1,
    Trajectory = 2,
    MotionMatching = 3,
    Pose = 4,
    Adjust = 5,
    SpringBone = 6,
    Finish = 7,
};

struct AnimationStageSystem {
    AnimationStage Stage = AnimationStage::Prepare;
    std::string_view SystemName;
};

inline constexpr std::array<AnimationStageSystem, 8> AnimationStageOrder{{
    {.Stage = AnimationStage::Prepare, .SystemName = "anim.prepare"},
    {.Stage = AnimationStage::State, .SystemName = "anim.state"},
    {.Stage = AnimationStage::Trajectory, .SystemName = "anim.trajectory"},
    {.Stage = AnimationStage::MotionMatching, .SystemName = "anim.motion_matching"},
    {.Stage = AnimationStage::Pose, .SystemName = "anim.pose"},
    {.Stage = AnimationStage::Adjust, .SystemName = "anim.adjust"},
    {.Stage = AnimationStage::SpringBone, .SystemName = "anim.spring_bone"},
    {.Stage = AnimationStage::Finish, .SystemName = "anim.finish"},
}};

// What every animation stage reads and writes: the animated entities' components and anim's runtime components.
using AnimationStageWorld = world::SystemWorld<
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
        world::BoneSocketRuntimeComponent>>;
// anim.prepare: also where the entities and the viewer are, the bone sockets whose hosts it must pose, and this tick's
// animation requests.
using AnimationPrepareWorld = world::SystemWorld<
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
        world::ChildOfComponent>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        world::BoneSocketRuntimeComponent>,
    world::Sends<>,
    world::Takes<
        AnimationExternalDriveRequest,
        AnimationActionRequest,
        AnimationUpperBodyActionRequest>>;
// anim.finish: also the bone sockets it places and the notifies it writes.
using AnimationFinishWorld = world::SystemWorld<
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
        AnimationNotifyMessage>>;

// anim.ragdoll_pose: the ragdolled entity's skeleton and placement, and the pose it writes.
using AnimationRagdollPoseWorld = world::SystemWorld<
    world::Reads<SkinnedMeshComponent, AnimatorComponent, world::TransformComponent>,
    world::Writes<AnimatorRuntimeComponent, SkinnedMeshRuntimeComponent>>;

// Instance-owned CPU skeletal animation evaluator shared across Window, Headless, and Dedicated
// Server modes (zero RHI/Vulkan/Physics dependency).
class AnimationEngine {
public:
    // An engine service (plana/world/EngineService.h): systems declare it in their view to use it.
    static constexpr std::string_view ServiceName = "AnimationEngine";

    AnimationEngine();
    ~AnimationEngine();

    AnimationEngine(const AnimationEngine&) = delete;
    AnimationEngine& operator=(const AnimationEngine&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    // Drops the per-entity caches (asset leases, rigs, scratch). Everything the next evaluation reads back lives in
    // AnimatorRuntimeComponent, so this never changes the animation result.
    void ResetCaches();
    // ResetCaches() plus the scene clock (SpringBone wind time). Call when the world itself is replaced.
    void ResetState();

    [[nodiscard]] AnimationGraphStore& GetAnimationGraphStore() noexcept;
    [[nodiscard]] const AnimationGraphStore& GetAnimationGraphStore() const noexcept;

    // Global SpringBone secondary physics tuning (tuning domain "spring_bone").
    [[nodiscard]] SpringBoneTuningStore& GetSpringBoneTuning() noexcept;
    [[nodiscard]] const SpringBoneTuningStore& GetSpringBoneTuning() const noexcept;

    void SetViewerWorldPosition(const core::WorldPosition64& ViewerPosition) noexcept;
    void SetLodThrottleConfig(const AnimationLodThrottleConfig& Config) noexcept;

    // The animation stages, one scheduler system each (anim.prepare ... anim.finish). Prepare picks the SkinnedMesh +
    // Animator entities evaluated this tick; RunStage evaluates them for one of the stages between, in deterministic
    // EntityId order (JobSystem::ParallelFor); Finish ends the tick. A stage whose stage before it has not run since
    // the last prepare does nothing (finish then only places BoneSocket children). The world poses of bone socket
    // children follow in world.sync_animated_transforms.
    void Prepare(
        AnimationPrepareWorld TargetWorld,
        asset::AssetManager& Assets,
        f32 DeltaSec,
        bool WaitForAssets = false
    );
    void RunStage(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs);
    void Finish(AnimationFinishWorld TargetWorld, asset::AssetManager& Assets, core::JobSystem& Jobs);

    // Every AnimationStage in order and then the world poses: a whole tick of animation, for tools and tests without a
    // system scheduler.
    void Step(
        world::World& TargetWorld,
        asset::AssetManager& Assets,
        core::JobSystem& Jobs,
        f32 DeltaSec,
        bool WaitForAssets = false
    );

    // anim.ragdoll_pose: puts physics-driven ragdoll world limb poses (AnimationRagdollPoseRequest) onto the entity's
    // skeleton so GPU skinning, leaf bones, and subsequent Get-Up transitions stay continuous.
    void ApplyRagdollWorldPoses(
        AnimationRagdollPoseWorld TargetWorld,
        asset::AssetManager& Assets,
        world::EntityId Entity,
        std::span<const RagdollLimbWorldPose> LimbPoses,
        bool WaitForAssets = false
    );

    [[nodiscard]] core::Json Inspect() const;
    [[nodiscard]] core::Json InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const;

private:
    // The per-entity work of State..Finish; returns whether it ran (the stage it continues ran since the last prepare).
    [[nodiscard]] bool RunItems(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::anim
