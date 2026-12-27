#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"

namespace plana::anim {

struct MmdSolveScratch {
    std::vector<core::Quat> BaseRotation;
    std::vector<core::Quat> AppendRotation;
    std::vector<core::Vec3> AppendTranslation;
    std::vector<i32> AppendOf;
    std::vector<i32> ChainOf;
    std::vector<core::Mat4> Model;
    std::vector<u8> ModelValid;
    std::vector<f32> PlaneAngle;
};

struct MmdSolveStats {
    u32 IkChainsSolved = 0;
    u32 IkChainsDisabled = 0;
    u32 AppendsApplied = 0;
    f32 MaxIkErrorM = 0.0f;
};

void SolveMmdRig(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const u8> IkEnabled,
    std::span<const u32> SkippedAppends,
    std::span<JointLocalTransform> Poses,
    MmdSolveScratch& Scratch,
    MmdSolveStats* OutStats = nullptr
);

// The appends on a joint above a humanoid bone: a retargeted pose already gives that bone its place in the model.
[[nodiscard]] std::vector<u32> FindAppendsAboveHumanoidBones(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar
);

void SampleMmdIkEnabled(
    const asset::MmdRigData& Rig,
    const asset::AnimationAssetData& Clip,
    f32 Time,
    std::vector<u8>& OutEnabled
);

}  // namespace plana::anim
