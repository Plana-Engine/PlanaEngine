#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimTypes.h"
#include "plana/asset/AssetTypes.h"

namespace plana::anim {

// MMD-compatible pose evaluation of a PMX-converted skeleton (M8 M3). Walks the rig's deform order once:
// - append ("付与") bones take Ratio x their source's rotation (slerp from identity) and / or translation delta
//   from bind, on top of their own pose;
// - IK bones pull their effector onto their own position with CCD over the chain links (per-iteration angle
//   limit, Euler XYZ link limits; single-axis links such as knees solve in their hinge plane).
// Deterministic: the same skeleton and input pose give bit-identical output.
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
    // Largest effector-to-goal distance left after solving (meters).
    f32 MaxIkErrorM = 0.0f;
};

// IkEnabled: one entry per Skeleton.MmdRig.IkChains (0 = chain off, as VMD IK keys switch it); empty = all on.
// Poses must hold Skeleton.Joints.size() entries.
void SolveMmdRig(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const u8> IkEnabled,
    std::span<JointLocalTransform> Poses,
    MmdSolveScratch& Scratch,
    MmdSolveStats* OutStats = nullptr
);

// Per-chain on / off flags from a clip's IkEnabled channels at Time (step sampling): chains without a channel stay
// on. OutEnabled is resized to the rig's chain count.
void SampleMmdIkEnabled(
    const asset::MmdRigData& Rig,
    const asset::AnimationAssetData& Clip,
    f32 Time,
    std::vector<u8>& OutEnabled
);

}  // namespace plana::anim
