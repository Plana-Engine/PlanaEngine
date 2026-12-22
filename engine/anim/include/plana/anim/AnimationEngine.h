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
        world::ChildOfComponent,
        SpringBoneTuningParams>,
    world::Writes<
        AnimatorRuntimeComponent,
        SkinnedMeshRuntimeComponent,
        SpringBoneRuntimeComponent,
        world::BoneSocketRuntimeComponent>,
    world::Sends<>,
    world::Takes<AnimationExternalDriveRequest, AnimationActionRequest, AnimationUpperBodyActionRequest>>;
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

using AnimationRagdollPoseWorld = world::SystemWorld<
    world::Reads<SkinnedMeshComponent, AnimatorComponent, world::TransformComponent>,
    world::Writes<AnimatorRuntimeComponent, SkinnedMeshRuntimeComponent>>;

// The animation state the next tick reads that is not on components (per-entity caches, spring time), for rewind
// keyframes.
class AnimationSnapshot {
public:
    AnimationSnapshot();
    AnimationSnapshot(AnimationSnapshot&&) noexcept;
    AnimationSnapshot& operator=(AnimationSnapshot&&) noexcept;
    AnimationSnapshot(const AnimationSnapshot&) = delete;
    AnimationSnapshot& operator=(const AnimationSnapshot&) = delete;
    ~AnimationSnapshot();

private:
    friend class AnimationEngine;
    struct Data;
    std::unique_ptr<Data> Saved;
};

class AnimationEngine {
public:
    static constexpr std::string_view ServiceName = "AnimationEngine";

    AnimationEngine();
    ~AnimationEngine();

    AnimationEngine(const AnimationEngine&) = delete;
    AnimationEngine& operator=(const AnimationEngine&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    void ResetCaches();
    void ResetState();
    [[nodiscard]] AnimationSnapshot CaptureSnapshot() const;
    void RestoreSnapshot(const AnimationSnapshot& Snapshot);

    [[nodiscard]] AnimationGraphLibrary& GetAnimationGraphs() noexcept;
    [[nodiscard]] const AnimationGraphLibrary& GetAnimationGraphs() const noexcept;

    void SetViewerWorldPosition(const core::WorldPosition64& ViewerPosition) noexcept;
    void SetLodThrottleConfig(const AnimationLodThrottleConfig& Config) noexcept;

    void Prepare(
        AnimationPrepareWorld TargetWorld,
        asset::AssetManager& Assets,
        f32 DeltaSec,
        bool WaitForAssets = false
    );
    void RunStage(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs);
    void Finish(AnimationFinishWorld TargetWorld, asset::AssetManager& Assets, core::JobSystem& Jobs);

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
    [[nodiscard]] bool CanRunItems(AnimationStage Stage) const;
    void RunItems(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::anim
