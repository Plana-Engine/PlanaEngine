#pragma once

#include <array>
#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"

namespace plana::anim {

struct JointSphere {
    usize Joint = 0;
    core::Vec3 CenterM{0.0f, 0.0f, 0.0f};
    f32 RadiusM = 0.0f;
};

struct ArmClearanceRig {
    struct Arm {
        usize Shoulder = 0;
        std::vector<JointSphere> Spheres;
    };

    usize Hips = 0;
    std::vector<JointCapsule> Body;
    std::array<Arm, 2> Arms;
};

// Empty for an avatar without body shapes.
[[nodiscard]] ArmClearanceRig BuildArmClearanceRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar
);

// Swings each arm at the shoulder until the forearm and the hand leave the body. A clip made for a character with other
// proportions puts them inside it. The scratch holds the pose in model space.
void KeepArmsOutOfBody(
    const ArmClearanceRig& Rig,
    AnimationWorkerScratch& Scratch,
    std::span<JointLocalTransform> InOutLocalPoses
);

}  // namespace plana::anim
