#include "SkeletonJointOrder.h"

#include <format>
#include <ranges>
#include <utility>

namespace plana::cooker {

SkeletonJointOrder BuildSkeletonJointOrder(const SkeletonJointOrderInput& Input) {
    const usize NodeCount = Input.NodeParents.size();
    SkeletonJointOrder Order{};
    Order.IsJointNode.assign(NodeCount, 0u);
    if (Input.SkinJoints.empty()) {
        return Order;
    }
    std::vector<u8>& IsJoint = Order.IsJointNode;
    for (const std::vector<usize>& Joints : Input.SkinJoints) {
        for (const usize Node : Joints) {
            if (Node < NodeCount) {
                IsJoint[Node] = 1u;
            }
        }
    }
    for (const i32 Node : Input.ExtraJointNodes) {
        if (Node >= 0 && std::cmp_less(Node, NodeCount)) {
            IsJoint[static_cast<usize>(Node)] = 1u;
        }
    }
    for (usize Node = 0; Node < NodeCount; ++Node) {
        if (IsJoint[Node] == 0u) {
            continue;
        }
        std::vector<usize> Chain;
        i32 Cursor = Input.NodeParents[Node];
        usize Hops = 0;
        while (Cursor >= 0 && std::cmp_less(Cursor, NodeCount) && Hops < NodeCount) {
            const auto CursorU = static_cast<usize>(Cursor);
            if (IsJoint[CursorU] != 0u) {
                for (const usize Mid : Chain) {
                    IsJoint[Mid] = 1u;
                }
                break;
            }
            Chain.push_back(CursorU);
            Cursor = Input.NodeParents[CursorU];
            ++Hops;
        }
    }

    std::vector<usize> Joints;
    for (usize Node = 0; Node < NodeCount; ++Node) {
        if (IsJoint[Node] != 0u) {
            Joints.push_back(Node);
        }
    }
    if (Input.SkinJoints.size() == 1u && Joints.size() == Input.SkinJoints[0].size()) {
        Joints = Input.SkinJoints[0];
    }
    std::vector<u8> Visited(NodeCount, 0u);
    std::vector<usize> UnvisitedChain;
    for (const usize Joint : Joints) {
        UnvisitedChain.clear();
        for (usize Node = Joint; Node < NodeCount && Visited[Node] == 0u;) {
            Visited[Node] = 1u;
            UnvisitedChain.push_back(Node);
            const i32 Parent = Input.NodeParents[Node];
            Node = Parent >= 0 ? static_cast<usize>(Parent) : NodeCount;
        }
        for (const usize Node : std::views::reverse(UnvisitedChain)) {
            if (IsJoint[Node] != 0u) {
                Order.JointOfNode[Node] = static_cast<u32>(Order.JointNodes.size());
                Order.JointNodes.push_back(Node);
            }
        }
    }
    return Order;
}

core::Result<void> CheckSkeletonJointLimit(const SkeletonJointOrder& Order) {
    if (Order.JointNodes.size() <= MaxSkeletonJoints) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Unsupported,
        std::format(
            "skeleton has {} joints, more than the cooked limit of {} (asset::MaxSkeletonJoints)",
            Order.JointNodes.size(),
            MaxSkeletonJoints
        )
    );
}

}  // namespace plana::cooker
