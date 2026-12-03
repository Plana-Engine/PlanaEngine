#pragma once

// The cooked skeleton's joint order, derived from glTF nodes. The glTF cooker writes skeletons in this order and the
// VMD cooker targets joints by index in it, so both must call BuildSkeletonJointOrder; a private copy of the rule
// in either cooker would let their indices disagree.

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Types.h"

namespace plana::cooker {

inline constexpr usize MaxSkeletonJoints = asset::MaxSkeletonJoints;

struct SkeletonJointOrderInput {
    // Parent node per node, -1 for roots.
    std::span<const i32> NodeParents;
    // Each glTF skin's joints list, in file order.
    std::span<const std::vector<usize>> SkinJoints;
    // Further nodes that must be joints (VRM humanoid bones); negative entries are ignored.
    std::span<const i32> ExtraJointNodes;
};

struct SkeletonJointOrder {
    // Joint index -> node index.
    std::vector<usize> JointNodes;
    std::unordered_map<usize, u32> JointOfNode;
    // Per node: 1 when it is a joint (skin joints, extra joints and the nodes between two of them).
    std::vector<u8> IsJointNode;
};

// Single skin covering every joint: skins[0] order. Otherwise parents before children across all skins. Never
// truncated: a caller that gets more than MaxSkeletonJoints joints must fail the cook (SkeletonJointLimitError).
[[nodiscard]] SkeletonJointOrder BuildSkeletonJointOrder(const SkeletonJointOrderInput& Input);

// Empty when Order fits the cooked skeleton limit, otherwise the cook error to report. Dropping joints instead would
// leave skinned vertices bound to the wrong joints with no message.
[[nodiscard]] std::string SkeletonJointLimitError(const SkeletonJointOrder& Order);

}  // namespace plana::cooker
