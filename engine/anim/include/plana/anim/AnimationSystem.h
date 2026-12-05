#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimationRuntimeComponent.h"
#include "plana/anim/AnimationTypes.h"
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
    // reads back lives in AnimationRuntimeComponent, so this never changes the animation result.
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

    // Evaluates active SkeletalMesh + Animator entities in deterministic EntityId order using
    // JobSystem::ParallelFor during FrameStage::Animation, and syncs SocketAttachment transforms.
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

    // Consumes and clears the latest extracted Root Motion delta for an entity (AnimationRuntimeComponent).
    [[nodiscard]] static RootMotionDelta ConsumeRootMotionDelta(
        world::World& TargetWorld,
        world::EntityId Entity
    ) noexcept;

    // Drains deterministically ordered animation notify events (e.g. FootstepLeft/Right).
    void DrainNotifyEvents(std::vector<AnimationNotifyEvent>& OutEvents);

    [[nodiscard]] nlohmann::json Inspect() const;
    [[nodiscard]] nlohmann::json InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::anim
