#pragma once

#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"

namespace plana::anim {

struct BlendSpaceSample2D {
    std::string ClipPath;
    core::Vec2 VelocityLocal{0.0f, 0.0f};  // [RightMps (+X), ForwardMps (+Z)]
    f32 PlaybackScale = 1.0f;
};

struct AnimationNotifyTriggerDescription {
    std::string EventName;
    f32 NormalizedPhase = 0.0f;
    f32 MinSpeedMps = 0.25f;
};

struct AnimationStateClipDescription {
    std::string ClipPath;
    bool Looping = false;
    bool ExtractRootMotion = false;
    std::string OnFinishState;
};

struct AnimationUpperLayerDescription {
    std::string Name;
    std::string ClipPath;
    bool Additive = false;
    bool Looping = true;
    f32 SpineFeatherWeight = 0.45f;
    f32 ChestFeatherWeight = 0.85f;
};

struct AnimationGraphProfile {
    std::string Name = "default";
    std::vector<BlendSpaceSample2D> LocomotionSamples2D;
    std::vector<AnimationNotifyTriggerDescription> LocomotionNotifies;
    std::unordered_map<std::string, AnimationStateClipDescription> StateClips;
    std::unordered_map<std::string, AnimationUpperLayerDescription> UpperBodyLayers;
};

// Declarative Live-Tuned Animation Graph store (.animgraph.json) supporting hot-reload & Agent RPC.
class AnimationGraphStore {
public:
    AnimationGraphStore();

    [[nodiscard]] bool LoadFromFile(const platform::VirtualFileSystem& Vfs, std::string_view LogicalPath);
    [[nodiscard]] bool LoadFromJsonString(std::string_view JsonText);
    [[nodiscard]] bool SaveToFile(platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) const;

    [[nodiscard]] bool PatchFromJson(const nlohmann::json& Patch, std::string& OutError);

    [[nodiscard]] const AnimationGraphProfile* FindProfile(std::string_view ProfileName) const noexcept;
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::string DefaultProfileName = "default";
    std::unordered_map<std::string, AnimationGraphProfile> Profiles;
    u64 Revision = 1;
};

// Evaluates 2D Gradient Band Interpolation weights (partition of unity >= 0, exact 1.0 at sample).
void EvaluateBlendSpace2DWeights(
    std::span<const BlendSpaceSample2D> Samples,
    const core::Vec2& QueryVelocityLocal,
    std::vector<f32>& OutWeights
);

// Builds a per-joint upper-body feather mask [0..1] from Spine/Chest upwards using Avatar mapping.
void BuildUpperBodyBoneMask(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* OptionalAvatar,
    f32 SpineFeather,
    f32 ChestFeather,
    std::vector<f32>& OutMask
);

// Applies an Override or Additive upper-body pose onto BasePose weighted by BoneMask * LayerWeight.
void ApplyUpperBodyLayerBlend(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LayerPose,
    std::span<const f32> BoneMask,
    f32 LayerWeight,
    bool Additive,
    std::vector<JointLocalTransform>& InOutBasePose,
    std::span<const JointLocalTransform> OptionalAdditiveRefPose = {}
);

[[nodiscard]] const char* LocomotionAnimationStateToKey(LocomotionAnimationState State) noexcept;

}  // namespace plana::anim
