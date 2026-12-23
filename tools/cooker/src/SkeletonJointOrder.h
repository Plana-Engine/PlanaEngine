#pragma once

// The cooked skeleton's joint order, derived from glTF nodes: every joint comes after its parent, so readers build pose
// matrices in one pass over the joints. The glTF cooker writes skeletons in this order and the
// VMD cooker targets joints by index in it, so both must call BuildSkeletonJointOrder; a private copy of the rule
// in either cooker would let their indices disagree.

#include <span>
#include <unordered_map>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

inline constexpr usize MaxSkeletonJoints = asset::MaxSkeletonJoints;

struct SkeletonJointOrderInput {
    std::span<const i32> NodeParents;
    // Each glTF skin's joints list, in file order.
    std::span<const std::vector<usize>> SkinJoints;
    // Further nodes that must be joints (VRM humanoid bones); negative entries are ignored.
    std::span<const i32> ExtraJointNodes;
};

struct SkeletonJointOrder {
    std::vector<usize> JointNodes;
    std::unordered_map<usize, u32> JointOfNode;
    std::vector<u8> IsJointNode;
};

[[nodiscard]] SkeletonJointOrder BuildSkeletonJointOrder(const SkeletonJointOrderInput& Input);

[[nodiscard]] core::Result<void> CheckSkeletonJointLimit(const SkeletonJointOrder& Order);

}  // namespace plana::cooker
