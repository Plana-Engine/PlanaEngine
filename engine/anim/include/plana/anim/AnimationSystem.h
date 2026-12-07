#pragma once

#include <array>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/HumanoidRetargeter.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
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
// prepare: takes the animation requests, adds missing AnimatorRuntimeComponents, resolves assets, picks the entities
//          evaluated this tick (distance throttling);
// state:   advances the Animator clocks and the state machine (the state played, transition snapshot, turn-around);
// trajectory: predicts the path of characters that use motion matching (AnimatorRuntimeComponent::Trajectory);
// motion_matching: builds the query from that path and the frame playing, searches the database and decides a jump;
// pose:    samples the base pose (clip, blend space or the motion matching frame, root motion, transition,
//          upper-body layer);
// adjust:  locomotion adjustments (lean, crouch, landing, stride warping, foot placement, foot lock), look-at and hand
//          IK;
// finish:  SpringBone, morphs and expressions, notifies, bone sockets.
enum class AnimationStage : u8 {
    Prepare = 0,
    State = 1,
    Trajectory = 2,
    MotionMatching = 3,
    Pose = 4,
    Adjust = 5,
    Finish = 6,
};

struct AnimationStageSystem {
    AnimationStage Stage = AnimationStage::Prepare;
    std::string_view SystemName;
};

inline constexpr std::array<AnimationStageSystem, 7> AnimationStageOrder{{
    {.Stage = AnimationStage::Prepare, .SystemName = "anim.prepare"},
    {.Stage = AnimationStage::State, .SystemName = "anim.state"},
    {.Stage = AnimationStage::Trajectory, .SystemName = "anim.trajectory"},
    {.Stage = AnimationStage::MotionMatching, .SystemName = "anim.motion_matching"},
    {.Stage = AnimationStage::Pose, .SystemName = "anim.pose"},
    {.Stage = AnimationStage::Adjust, .SystemName = "anim.adjust"},
    {.Stage = AnimationStage::Finish, .SystemName = "anim.finish"},
}};

// Instance-owned CPU skeletal animation evaluator shared across Window, Headless, and Dedicated
// Server modes (zero RHI/Vulkan/Physics dependency).
class AnimationSystem {
public:
    AnimationSystem();
    ~AnimationSystem();

    AnimationSystem(const AnimationSystem&) = delete;
    AnimationSystem& operator=(const AnimationSystem&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    void BindWorldLifecycle(world::World& TargetWorld);
    // Drops the per-entity caches (asset leases, rigs, skinning matrices). Everything the next evaluation
    // reads back lives in AnimatorRuntimeComponent, so this never changes the animation result.
    void ResetCaches();
    // ResetCaches() plus the scene clock (SpringBone wind time). Call when the world itself is replaced.
    void ResetState();

    [[nodiscard]] AnimationGraphStore& GetGraphStore() noexcept;
    [[nodiscard]] const AnimationGraphStore& GetGraphStore() const noexcept;

    // Global SpringBone secondary physics tuning (tuning domain "springbone", .springbone.json).
    [[nodiscard]] SpringBoneTuningStore& GetSpringBoneTuning() noexcept;
    [[nodiscard]] const SpringBoneTuningStore& GetSpringBoneTuning() const noexcept;

    void SetViewerWorldPosition(const core::WorldPosition64& ViewerPosition) noexcept;
    void SetLodThrottleConfig(const AnimationLodThrottleConfig& Config) noexcept;

    // Runs one AnimationStage: evaluates the SkeletalMesh + Animator entities chosen by this tick's prepare stage in
    // deterministic EntityId order (JobSystem::ParallelFor). A stage whose stage before it has not run since the last
    // prepare does nothing (the finish stage then only syncs SocketAttachment transforms).
    void RunStage(
        AnimationStage Stage,
        world::World& TargetWorld,
        asset::AssetManager& Assets,
        core::JobSystem& Jobs,
        f32 DeltaSec,
        bool WaitForAssets = false
    );

    // Every AnimationStage in order: a whole tick of animation, for tools and tests without a system scheduler.
    void Step(
        world::World& TargetWorld,
        asset::AssetManager& Assets,
        core::JobSystem& Jobs,
        f32 DeltaSec,
        bool WaitForAssets = false
    );

    // Transfers physics-driven ragdoll world limb poses onto the entity's evaluated skeleton so
    // GPU skinning, leaf bones, and subsequent Get-Up transitions stay continuous.
    void ApplyRagdollWorldPoses(
        world::World& TargetWorld,
        asset::AssetManager& Assets,
        world::EntityId Entity,
        std::span<const RagdollLimbWorldPose> LimbPoses,
        bool WaitForAssets = false
    );

    [[nodiscard]] std::span<const core::Mat4> FindSkinningPalette(world::EntityId Entity) const noexcept;
    [[nodiscard]] std::span<const core::Mat4> FindModelSpaceMatrices(world::EntityId Entity) const noexcept;
    [[nodiscard]] const asset::HumanoidAvatarData* FindEntityAvatar(world::EntityId Entity) const noexcept;

    [[nodiscard]] std::span<const ActiveMorphWeightEntry> FindActiveMorphWeights(world::EntityId Entity) const noexcept;
    [[nodiscard]] std::span<const ActiveMorphWeightEntry> FindPreviousMorphWeights(
        world::EntityId Entity
    ) const noexcept;

    // Consumes and clears the latest extracted Root Motion delta for an entity (AnimatorRuntimeComponent).
    [[nodiscard]] static RootMotionDelta ConsumeRootMotionDelta(
        world::World& TargetWorld,
        world::EntityId Entity
    ) noexcept;

    // Drains deterministically ordered animation notify events (e.g. FootstepLeft/Right).
    void DrainNotifyEvents(std::vector<AnimationNotifyEvent>& OutEvents);

    [[nodiscard]] nlohmann::json Inspect() const;
    [[nodiscard]] nlohmann::json InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const;

private:
    void PrepareStage(world::World& TargetWorld, asset::AssetManager& Assets, f32 DeltaSec, bool WaitForAssets);
    void FinishStage(world::World& TargetWorld, asset::AssetManager& Assets, bool Evaluated);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::anim
