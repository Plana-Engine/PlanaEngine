#include "SkeletonJointOrder.h"

#include <format>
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
    // Nodes between two joints become joints too, so the hierarchy stays intact.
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

    const auto Emit = [&](usize Node) {
        Order.JointOfNode[Node] = static_cast<u32>(Order.JointNodes.size());
        Order.JointNodes.push_back(Node);
    };
    bool KeepSkin0Order = Input.SkinJoints.size() == 1u;
    if (KeepSkin0Order) {
        usize Marked = 0;
        for (const u8 Flag : IsJoint) {
            Marked += (Flag != 0u) ? 1u : 0u;
        }
        KeepSkin0Order = Marked == Input.SkinJoints[0].size();
    }
    if (KeepSkin0Order) {
        for (const usize Node : Input.SkinJoints[0]) {
            if (Node < NodeCount && !Order.JointOfNode.contains(Node)) {
                Emit(Node);
            }
        }
        return Order;
    }
    std::vector<u8> Visited(NodeCount, 0u);
    const auto EmitWithJointAncestors = [&](auto&& Self, usize Node) -> void {
        if (Node >= NodeCount || Visited[Node] != 0u) {
            return;
        }
        Visited[Node] = 1u;
        const i32 Parent = Input.NodeParents[Node];
        if (Parent >= 0 && std::cmp_less(Parent, NodeCount)) {
            Self(Self, static_cast<usize>(Parent));
        }
        if (IsJoint[Node] != 0u) {
            Emit(Node);
        }
    };
    for (usize Node = 0; Node < NodeCount; ++Node) {
        if (IsJoint[Node] != 0u) {
            EmitWithJointAncestors(EmitWithJointAncestors, Node);
        }
    }
    return Order;
}

std::string SkeletonJointLimitError(const SkeletonJointOrder& Order) {
    if (Order.JointNodes.size() <= MaxSkeletonJoints) {
        return {};
    }
    return std::format(
        "skeleton has {} joints, more than the cooked limit of {} (asset::MaxSkeletonJoints)",
        Order.JointNodes.size(),
        MaxSkeletonJoints
    );
}

}  // namespace plana::cooker
