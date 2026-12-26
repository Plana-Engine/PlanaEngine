#pragma once

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationCacheRuntimeComponent.h"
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
#include "plana/core/Math.h"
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

// Where the picture is seen from. The view is ViewHeightM + DistanceM * ViewHeightPerM high at a distance.
struct AnimationViewer {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    f32 ViewHeightM = 0.0f;
    f32 ViewHeightPerM = 0.0f;
};

struct AnimationPrepareOptions {
    f32 DeltaSec = 0.0f;
    std::optional<AnimationViewer> Viewer;
    // Swings hair and cloth on top of the wind of SpringBoneTuningParams.
    core::Vec3 WeatherWindMps{0.0f, 0.0f, 0.0f};
    bool WaitForAssets = false;
};

// What the animation of the whole World carries to the next tick.
struct AnimationWorldState {
    static constexpr std::string_view ResourceName = "AnimationWorldState";
    using WriteKey = AnimationWriteKey;

    // Stands while the simulation is paused.
    f64 SimTimeSec = 0.0;
    u64 StepsExecuted = 0;
    // The assets the entity caches were made from.
    u64 AssetManifestRevision = 0;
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
        AnimationCacheRuntimeComponent,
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
        AnimationCacheRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationWorldState>,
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
        AnimationCacheRuntimeComponent,
        world::BoneSocketRuntimeComponent,
        AnimationNotifyMessage>>;

using AnimationRagdollPoseWorld = world::SystemWorld<
    world::Reads<SkinnedMeshComponent, AnimatorComponent, world::TransformComponent>,
    world::Writes<AnimatorRuntimeComponent, SkinnedMeshRuntimeComponent, AnimationCacheRuntimeComponent>>;
using AnimationCacheWorld = world::SystemWorld<world::Reads<>, world::Writes<AnimationCacheRuntimeComponent>>;

class AnimationEngine {
public:
    static constexpr std::string_view ServiceName = "AnimationEngine";

    AnimationEngine();
    ~AnimationEngine();

    AnimationEngine(const AnimationEngine&) = delete;
    AnimationEngine& operator=(const AnimationEngine&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    void DropSharedCaches();
    static void ForgetEntityCaches(AnimationCacheWorld TargetWorld);

    [[nodiscard]] AnimationGraphLibrary& GetAnimationGraphs() noexcept;
    [[nodiscard]] const AnimationGraphLibrary& GetAnimationGraphs() const noexcept;

    void Prepare(
        AnimationPrepareWorld TargetWorld,
        asset::AssetManager& Assets,
        const AnimationPrepareOptions& Options
    ) const;
    void RunStage(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs) const;
    void Finish(AnimationFinishWorld TargetWorld, asset::AssetManager& Assets, core::JobSystem& Jobs) const;

    void ApplyRagdollWorldPoses(
        AnimationRagdollPoseWorld TargetWorld,
        asset::AssetManager& Assets,
        world::EntityId Entity,
        std::span<const RagdollLimbWorldPose> LimbPoses,
        bool WaitForAssets = false
    ) const;

    [[nodiscard]] core::Json Inspect(const world::World& TargetWorld) const;
    [[nodiscard]] static core::Json InspectEntity(const world::World& TargetWorld, world::EntityId Entity);

private:
    [[nodiscard]] bool CanRunItems(AnimationStage Stage) const;
    void RunItems(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs) const;

    struct ImplState;
    std::unique_ptr<const ImplState> Impl;
};

}  // namespace plana::anim
