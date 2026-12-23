#include "SkeletonJointOrder.h"

#include <format>
#include <ranges>
#include <utility>

namespace plana::cooker {

core::Result<NodeTree> BuildNodeTree(std::span<const std::vector<usize>> NodeChildren) {
    const usize NodeCount = NodeChildren.size();
    NodeTree Tree{.Parents = std::vector<i32>(NodeCount, -1), .ParentsFirst = {}};
    for (usize Node = 0; Node < NodeCount; ++Node) {
        for (const usize Child : NodeChildren[Node]) {
            if (Child >= NodeCount) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("node {} has child {}, but there are only {} nodes", Node, Child, NodeCount)
                );
            }
            if (Tree.Parents[Child] >= 0) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("node {} is a child of both node {} and node {}", Child, Tree.Parents[Child], Node)
                );
            }
            Tree.Parents[Child] = static_cast<i32>(Node);
        }
    }

    Tree.ParentsFirst.reserve(NodeCount);
    for (usize Node = 0; Node < NodeCount; ++Node) {
        if (Tree.Parents[Node] < 0) {
            Tree.ParentsFirst.push_back(Node);
        }
    }
    for (usize Placed = 0; Placed < Tree.ParentsFirst.size(); ++Placed) {
        const std::vector<usize>& Children = NodeChildren[Tree.ParentsFirst[Placed]];
        Tree.ParentsFirst.insert(Tree.ParentsFirst.end(), Children.begin(), Children.end());
    }
    // With one parent per node, only the nodes of a loop cannot be reached from a root.
    if (Tree.ParentsFirst.size() != NodeCount) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} nodes are in or below a loop of parents", NodeCount - Tree.ParentsFirst.size())
        );
    }
    return Tree;
}

namespace {

// A node between two joints is a joint too, so a joint's parent joint is always its parent node.
void AddNodesBetweenJoints(const NodeTree& Tree, std::vector<u8>& IsJoint) {
    const usize NodeCount = Tree.Parents.size();
    std::vector<u8> HasJointAbove(NodeCount, 0u);
    for (const usize Node : Tree.ParentsFirst) {
        if (const i32 Parent = Tree.Parents[Node]; Parent >= 0) {
            const auto ParentNode = static_cast<usize>(Parent);
            HasJointAbove[Node] = IsJoint[ParentNode] | HasJointAbove[ParentNode];
        }
    }
    for (const usize Node : std::views::reverse(Tree.ParentsFirst)) {
        if (const i32 Parent = Tree.Parents[Node]; Parent >= 0 && IsJoint[Node] != 0u) {
            const auto ParentNode = static_cast<usize>(Parent);
            IsJoint[ParentNode] |= HasJointAbove[ParentNode];
        }
    }
}

}  // namespace

core::Result<SkeletonJointOrder> BuildSkeletonJointOrder(const SkeletonJointOrderInput& Input) {
    if (Input.SkinJoints.empty()) {
        return SkeletonJointOrder{};
    }
    const usize NodeCount = Input.Nodes.Parents.size();
    std::vector<u8> IsJoint(NodeCount, 0u);
    for (const std::vector<usize>& Joints : Input.SkinJoints) {
        for (const usize Node : Joints) {
            if (Node >= NodeCount) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("a skin names joint node {}, but there are only {} nodes", Node, NodeCount)
                );
            }
            IsJoint[Node] = 1u;
        }
    }
    for (const i32 Node : Input.ExtraJointNodes) {
        if (Node >= 0 && std::cmp_less(Node, NodeCount)) {
            IsJoint[static_cast<usize>(Node)] = 1u;
        }
    }
    AddNodesBetweenJoints(Input.Nodes, IsJoint);

    std::vector<usize> Joints;
    for (usize Node = 0; Node < NodeCount; ++Node) {
        if (IsJoint[Node] != 0u) {
            Joints.push_back(Node);
        }
    }
    // A model whose one skin lists every joint keeps the order of its file.
    if (Input.SkinJoints.size() == 1u && Joints.size() == Input.SkinJoints[0].size()) {
        Joints = Input.SkinJoints[0];
    }

    SkeletonJointOrder Order;
    std::vector<usize> UnplacedChain;
    for (const usize Joint : Joints) {
        UnplacedChain.clear();
        for (auto Node = static_cast<i32>(Joint); Node >= 0; Node = Input.Nodes.Parents[static_cast<usize>(Node)]) {
            const auto ChainNode = static_cast<usize>(Node);
            if (IsJoint[ChainNode] == 0u || Order.JointOfNode.contains(ChainNode)) {
                break;
            }
            UnplacedChain.push_back(ChainNode);
        }
        for (const usize Node : std::views::reverse(UnplacedChain)) {
            Order.JointOfNode[Node] = static_cast<u32>(Order.JointNodes.size());
            Order.JointNodes.push_back(Node);
        }
    }
    if (Order.JointNodes.size() > MaxSkeletonJoints) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format(
                "skeleton has {} joints, more than the cooked limit of {} (asset::MaxSkeletonJoints)",
                Order.JointNodes.size(),
                MaxSkeletonJoints
            )
        );
    }
    return Order;
}

}  // namespace plana::cooker
