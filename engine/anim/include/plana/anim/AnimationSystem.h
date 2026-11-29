#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <vector>

#include "plana/anim/AnimComponents.h"
#include "plana/anim/AnimTypes.h"
#include "plana/anim/TwoBoneIk.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::anim {

void SampleAnimationClip(const asset::SkeletonAssetData& Skeleton,
                         const asset::AnimationAssetData& Clip, f32 TimeSeconds, bool Looping,
                         std::vector<JointLocalTransform>& OutLocalPoses);

void BlendLocalPoses(std::span<const JointLocalTransform> PoseA,
                     std::span<const JointLocalTransform> PoseB, f32 Alpha,
                     std::vector<JointLocalTransform>& OutBlended);

// Instance-owned CPU skeletal animation evaluator shared across Window, Headless, and Dedicated
// Server modes (zero RHI/Vulkan dependency).
class AnimationSystem {
public:
    AnimationSystem();
    ~AnimationSystem();

    AnimationSystem(const AnimationSystem&) = delete;
    AnimationSystem& operator=(const AnimationSystem&) = delete;

    static void RegisterComponents(world::World& TargetWorld);

    void BindWorldLifecycle(world::World& TargetWorld);
    void ResetState();

    // Evaluates active SkeletalMesh + Animator entities in deterministic EntityId order using
    // JobSystem::ParallelFor during FrameStage::Anim.
    void Step(world::World& TargetWorld, asset::AssetManager& Assets, core::JobSystem& Jobs,
              f32 DeltaSeconds, bool WaitForAssets = false);

    [[nodiscard]] std::span<const core::Mat4> FindSkinningPalette(
        world::EntityId Entity) const noexcept;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::anim
