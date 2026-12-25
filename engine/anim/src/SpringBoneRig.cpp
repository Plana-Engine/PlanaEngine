#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "SpringBoneGeometry.h"
#include "plana/anim/SpringBoneSolver.h"

namespace plana::anim {

namespace {

[[nodiscard]] i32 ResolveRigJoint(const asset::SkeletonAssetData& Skeleton, const std::string& Name, i32 CachedIndex) {
    if (IsValidJointIndex(CachedIndex, Skeleton.Joints.size()) &&
        (Name.empty() || Skeleton.Joints[static_cast<usize>(CachedIndex)].Name == Name)) {
        return CachedIndex;
    }
    return Name.empty() ? -1 : Skeleton.FindJointIndexByName(Name);
}

[[nodiscard]] std::vector<i32> AddRigColliders(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& Description,
    SpringBoneRig& OutRig
) {
    std::vector<i32> ColliderRemap(Description.Colliders.size(), -1);
    for (usize Index = 0; Index < Description.Colliders.size(); ++Index) {
        const asset::SpringBoneColliderDescription& Source = Description.Colliders[Index];
        const i32 JointIndex = ResolveRigJoint(Skeleton, Source.JointName, Source.JointIndex);
        if (JointIndex < 0 || !std::isfinite(Source.Radius) || !core::IsFiniteVec3(Source.Offset) ||
            !core::IsFiniteVec3(Source.Tail)) {
            continue;
        }
        SpringBoneRigCollider Destination{};
        Destination.JointIndex = static_cast<u32>(JointIndex);
        Destination.IsCapsule = (Source.Shape == asset::SpringBoneColliderShape::Capsule);
        Destination.Offset = Source.Offset;
        Destination.Tail = Destination.IsCapsule ? Source.Tail : Source.Offset;
        Destination.Radius = std::max(0.0f, Source.Radius);
        ColliderRemap[Index] = static_cast<i32>(OutRig.Colliders.size());
        OutRig.Colliders.push_back(Destination);
    }
    return ColliderRemap;
}

void AddSpringColliderRefs(
    const asset::SpringBoneSetDescription& Description,
    const asset::SpringBoneSpringDescription& Spring,
    const std::vector<i32>& ColliderRemap,
    SpringBoneRig& OutRig
) {
    const usize RefBegin = OutRig.ColliderRefs.size();
    for (const u32 GroupIndex : Spring.ColliderGroupIndices) {
        if (GroupIndex >= Description.ColliderGroups.size()) {
            continue;
        }
        for (const u32 RawCollider : Description.ColliderGroups[GroupIndex].ColliderIndices) {
            if (RawCollider >= ColliderRemap.size() || ColliderRemap[RawCollider] < 0) {
                continue;
            }
            const auto Mapped = static_cast<u32>(ColliderRemap[RawCollider]);
            const auto RangeBegin = OutRig.ColliderRefs.begin() + static_cast<std::ptrdiff_t>(RefBegin);
            if (std::find(RangeBegin, OutRig.ColliderRefs.end(), Mapped) == OutRig.ColliderRefs.end()) {
                OutRig.ColliderRefs.push_back(Mapped);
            }
        }
    }
}

void ResolveSpringChain(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSpringDescription& Spring,
    const std::vector<i32>& SimIndexOfJoint,
    std::vector<u32>& Chain
) {
    Chain.clear();
    for (const asset::SpringBoneJointDescription& Source : Spring.Joints) {
        const i32 JointIndex = ResolveRigJoint(Skeleton, Source.JointName, Source.JointIndex);
        if (JointIndex < 0 || SimIndexOfJoint[static_cast<usize>(JointIndex)] >= 0 ||
            (!Chain.empty() &&
             std::cmp_not_equal(Skeleton.Joints[static_cast<usize>(JointIndex)].ParentIndex, Chain.back()))) {
            break;
        }
        Chain.push_back(static_cast<u32>(JointIndex));
    }
}

void CopySanitizedJointParams(const asset::SpringBoneJointDescription& Source, SpringBoneSimJoint& Destination) {
    Destination.HitRadius = std::isfinite(Source.HitRadius) ? std::max(0.0f, Source.HitRadius) : 0.0f;
    Destination.Stiffness = std::isfinite(Source.Stiffness) ? std::max(0.0f, Source.Stiffness) : 0.0f;
    Destination.GravityPower = std::isfinite(Source.GravityPower) ? Source.GravityPower : 0.0f;
    const f32 DirectionLengthSquared = glm::dot(Source.GravityDirection, Source.GravityDirection);
    Destination.GravityDirection = (std::isfinite(DirectionLengthSquared) && DirectionLengthSquared > 1.0e-12f)
        ? (Source.GravityDirection / std::sqrt(DirectionLengthSquared))
        : -core::Axis::Up;
    Destination.DragForce = std::isfinite(Source.DragForce) ? std::clamp(Source.DragForce, 0.0f, 1.0f) : 0.5f;
    Destination.MaxAngleRad =
        (std::isfinite(Source.MaxAngleRad) && Source.MaxAngleRad > 0.0f && Source.MaxAngleRad < std::numbers::pi_v<f32>)
        ? Source.MaxAngleRad
        : 0.0f;
    Destination.PullTowardPose =
        std::isfinite(Source.PullTowardPose) ? std::clamp(Source.PullTowardPose, 0.0f, 1.0f) : 0.0f;
}

[[nodiscard]] bool AddSpringSimJoints(
    const asset::SpringBoneSpringDescription& Spring,
    const std::vector<u32>& Chain,
    u32 RefBegin,
    u32 RefCount,
    u32 MaxJoints,
    std::vector<i32>& SimIndexOfJoint,
    SpringBoneRig& OutRig
) {
    const usize Count = Chain.size();
    const bool HasVirtualTail = Count == Spring.Joints.size() && core::IsFiniteVec3(Spring.EndTailLocalOffset) &&
        glm::dot(Spring.EndTailLocalOffset, Spring.EndTailLocalOffset) > MinBoneLength * MinBoneLength;
    // A chain of rigid joints only turns as one piece at its first joint, and only when it can hit something.
    const bool TurnsAsOnePiece = RefCount > 0u && Count > 0u &&
        std::ranges::all_of(std::span(Spring.Joints).first(Count - 1u),
                            &asset::SpringBoneJointDescription::TurnsWithParent);
    bool AnySimulated = false;
    for (usize Index = 0; Index < Count; ++Index) {
        const asset::SpringBoneJointDescription& Source = Spring.Joints[Index];
        const bool IsLast = (Index + 1u == Count);
        if (IsLast && !HasVirtualTail) {
            break;
        }
        const bool Locked = Source.TurnsWithParent && Index == 0u && TurnsAsOnePiece;
        if (Source.TurnsWithParent && !Locked) {
            continue;
        }
        if (OutRig.SimJoints.size() >= MaxJoints) {
            ++OutRig.JointsOverBudget;
            continue;
        }
        SpringBoneSimJoint Destination{};
        Destination.JointIndex = Chain[Index];
        usize TailIndex = Index;
        while (TailIndex + 1u < Count && (TailIndex == Index || Spring.Joints[TailIndex].TurnsWithParent)) {
            ++TailIndex;
        }
        const bool EndsInVirtualTail = HasVirtualTail &&
            (TailIndex == Index || (TailIndex + 1u == Count && Spring.Joints[TailIndex].TurnsWithParent));
        Destination.TailPathBegin = static_cast<u32>(OutRig.TailPaths.size());
        Destination.TailPathCount = static_cast<u32>(TailIndex - Index);
        OutRig.TailPaths.insert(
            OutRig.TailPaths.end(),
            Chain.begin() + static_cast<std::ptrdiff_t>(Index + 1u),
            Chain.begin() + static_cast<std::ptrdiff_t>(TailIndex + 1u)
        );
        Destination.Locked = Locked;
        Destination.VirtualTailLocal = EndsInVirtualTail ? Spring.EndTailLocalOffset : core::Vec3{0.0f, 0.0f, 0.0f};
        CopySanitizedJointParams(Source, Destination);
        Destination.ColliderRefBegin = RefBegin;
        Destination.ColliderRefCount = RefCount;
        SimIndexOfJoint[Chain[Index]] = static_cast<i32>(OutRig.SimJoints.size());
        OutRig.SimJoints.push_back(Destination);
        AnySimulated = true;
    }
    return AnySimulated;
}

void LinkSideJoints(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& Description,
    const std::vector<i32>& SimIndexOfJoint,
    SpringBoneRig& OutRig
) {
    for (const asset::SpringBoneSpringDescription& Spring : Description.Springs) {
        for (const asset::SpringBoneJointDescription& Source : Spring.Joints) {
            const i32 JointIndex =
                Source.SideJointNames.empty() ? -1 : ResolveRigJoint(Skeleton, Source.JointName, Source.JointIndex);
            const i32 SimIndex = JointIndex >= 0 ? SimIndexOfJoint[static_cast<usize>(JointIndex)] : -1;
            if (SimIndex < 0 || OutRig.SimJoints[static_cast<usize>(SimIndex)].Locked) {
                continue;
            }
            SpringBoneSimJoint& Joint = OutRig.SimJoints[static_cast<usize>(SimIndex)];
            Joint.SideBegin = static_cast<u32>(OutRig.SideJoints.size());
            for (const std::string& SideName : Source.SideJointNames) {
                const i32 SideJoint = ResolveRigJoint(Skeleton, SideName, -1);
                const i32 SideSim = SideJoint >= 0 ? SimIndexOfJoint[static_cast<usize>(SideJoint)] : -1;
                if (SideSim >= 0 && SideSim != SimIndex) {
                    OutRig.SideJoints.push_back(static_cast<u32>(SideSim));
                }
            }
            Joint.SideCount = static_cast<u32>(OutRig.SideJoints.size()) - Joint.SideBegin;
        }
    }
}

[[nodiscard]] std::vector<u8> AddRigNodes(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<i32>& SimIndexOfJoint,
    SpringBoneRig& OutRig
) {
    const usize JointCount = Skeleton.Joints.size();
    std::vector<u32> Depth(JointCount, 0u);
    std::vector<u32> ShallowestFirst(JointCount);
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        const i32 Parent = Skeleton.Joints[JIndex].ParentIndex;
        Depth[JIndex] = IsValidJointIndex(Parent, JointCount) ? Depth[static_cast<usize>(Parent)] + 1u : 0u;
        ShallowestFirst[JIndex] = static_cast<u32>(JIndex);
    }
    std::ranges::stable_sort(ShallowestFirst, {}, [&Depth](u32 JIndex) {
        return Depth[JIndex];
    });
    std::vector<u8> Affected(JointCount, 0u);
    for (const u32 JIndex : ShallowestFirst) {
        const i32 Parent = Skeleton.Joints[JIndex].ParentIndex;
        const bool ParentAffected = IsValidJointIndex(Parent, JointCount) && Affected[static_cast<usize>(Parent)] != 0u;
        if (SimIndexOfJoint[JIndex] >= 0 || ParentAffected) {
            Affected[JIndex] = 1u;
            OutRig.Nodes.push_back(SpringBoneRigNode{.JointIndex = JIndex, .SimJointIndex = SimIndexOfJoint[JIndex]});
        }
    }
    return Affected;
}

void AssignAnchors(const asset::SkeletonAssetData& Skeleton, const std::vector<u8>& Affected, SpringBoneRig& OutRig) {
    const usize JointCount = Skeleton.Joints.size();
    std::vector<i32> AnchorOfJoint(JointCount, -1);
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        i32 Cursor = Skeleton.Joints[Joint.JointIndex].ParentIndex;
        while (IsValidJointIndex(Cursor, JointCount) && Affected[static_cast<usize>(Cursor)] != 0u) {
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        if (!IsValidJointIndex(Cursor, JointCount)) {
            continue;
        }
        i32& Anchor = AnchorOfJoint[static_cast<usize>(Cursor)];
        if (Anchor < 0) {
            Anchor = static_cast<i32>(OutRig.AnchorJoints.size());
            OutRig.AnchorJoints.push_back(static_cast<u32>(Cursor));
        }
        Joint.AnchorIndex = Anchor;
    }
}

[[nodiscard]] std::vector<i32> AssignDrivenColliders(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<i32>& SimIndexOfJoint,
    const std::vector<u8>& Affected,
    SpringBoneRig& OutRig
) {
    std::vector<i32> DriverOfCollider(OutRig.Colliders.size(), -1);
    for (usize Index = 0; Index < OutRig.Colliders.size(); ++Index) {
        i32 Cursor = static_cast<i32>(OutRig.Colliders[Index].JointIndex);
        while (Cursor >= 0 && Affected[static_cast<usize>(Cursor)] != 0u) {
            if (SimIndexOfJoint[static_cast<usize>(Cursor)] >= 0) {
                DriverOfCollider[Index] = SimIndexOfJoint[static_cast<usize>(Cursor)];
                break;
            }
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
    }
    for (usize SimIndex = 0; SimIndex < OutRig.SimJoints.size(); ++SimIndex) {
        SpringBoneSimJoint& Joint = OutRig.SimJoints[SimIndex];
        Joint.DrivenColliderBegin = static_cast<u32>(OutRig.DrivenColliders.size());
        for (usize Index = 0; Index < OutRig.Colliders.size(); ++Index) {
            if (std::cmp_equal(DriverOfCollider[Index], SimIndex)) {
                OutRig.DrivenColliders.push_back(static_cast<u32>(Index));
            }
        }
        Joint.DrivenColliderCount = static_cast<u32>(OutRig.DrivenColliders.size()) - Joint.DrivenColliderBegin;
    }
    return DriverOfCollider;
}

[[nodiscard]] u32 TailFrameJoint(const SpringBoneRig& Rig, const SpringBoneSimJoint& Joint) {
    return Joint.TailPathCount > 0u ? Rig.TailPaths[Joint.TailPathBegin + Joint.TailPathCount - 1u] : Joint.JointIndex;
}

[[nodiscard]] f32 BindDistanceToCollider(
    const std::vector<core::Mat4>& BindModel,
    const SpringBoneRigCollider& Collider,
    const core::Vec3& Point
) {
    const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
    const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
    const core::Vec3 PointB = TransformPoint(ColliderMatrix, Collider.Tail);
    return glm::length(Point - ClosestPointOnSegment(Point, PointA, PointB)) -
        Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]});
}

void DropUnreachableColliderRefs(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<core::Mat4>& BindModel,
    const std::vector<i32>& DriverOfCollider,
    SpringBoneRig& OutRig
) {
    std::vector<i32> NodeRank(Skeleton.Joints.size(), -1);
    for (usize Rank = 0; Rank < OutRig.Nodes.size(); ++Rank) {
        NodeRank[OutRig.Nodes[Rank].JointIndex] = static_cast<i32>(Rank);
    }
    std::vector<u32> JointRefs;
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        const auto Begin = static_cast<u32>(JointRefs.size());
        const core::Vec3 BindHead{BindModel[Joint.JointIndex][3]};
        const core::Vec3 BindTail = TransformPoint(BindModel[TailFrameJoint(OutRig, Joint)], Joint.VirtualTailLocal);
        const f32 Reach = glm::length(BindTail - BindHead) + Joint.HitRadius;
        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
            const u32 ColliderIndex = OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref];
            const SpringBoneRigCollider& Collider = OutRig.Colliders[ColliderIndex];
            const i32 Driver = DriverOfCollider[ColliderIndex];
            if (Driver >= 0 &&
                (NodeRank[OutRig.SimJoints[static_cast<usize>(Driver)].JointIndex] >= NodeRank[Joint.JointIndex] ||
                 BindDistanceToCollider(BindModel, Collider, BindTail) > Reach)) {
                continue;
            }
            JointRefs.push_back(ColliderIndex);
        }
        Joint.ColliderRefBegin = Begin;
        Joint.ColliderRefCount = static_cast<u32>(JointRefs.size()) - Begin;
    }
    OutRig.ColliderRefs = std::move(JointRefs);
}

// The body has the last word over other cloth when both push a joint.
void ResolveBodyLast(const std::vector<i32>& DriverOfCollider, SpringBoneRig& OutRig) {
    for (const SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        std::ranges::stable_partition(
            std::span(OutRig.ColliderRefs).subspan(Joint.ColliderRefBegin, Joint.ColliderRefCount),
            [&](u32 ColliderIndex) {
                return DriverOfCollider[ColliderIndex] >= 0;
            }
        );
    }
}

void ComputeColliderAllowances(const std::vector<core::Mat4>& BindModel, SpringBoneRig& OutRig) {
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        Joint.ColliderAllowanceBegin = static_cast<u32>(OutRig.ColliderAllowances.size());
        const core::Vec3 BindTail = TransformPoint(BindModel[TailFrameJoint(OutRig, Joint)], Joint.VirtualTailLocal);
        const core::Vec3 BindHead{BindModel[Joint.JointIndex][3]};
        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
            const SpringBoneRigCollider& Collider = OutRig.Colliders[OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref]];
            const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
            const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
            const core::Vec3 PointB = TransformPoint(ColliderMatrix, Collider.Tail);
            const core::Vec3 Probe =
                glm::mix(BindHead, BindTail, ClosestParamToSegment(BindHead, BindTail, PointA, PointB));
            const f32 Overlap = Joint.HitRadius - BindDistanceToCollider(BindModel, Collider, Probe);
            OutRig.ColliderAllowances.push_back(std::isfinite(Overlap) ? std::max(0.0f, Overlap) : 0.0f);
        }
    }
}

void LinkParentJoints(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<i32>& SimIndexOfJoint,
    SpringBoneRig& OutRig
) {
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        i32 Cursor = Skeleton.Joints[Joint.JointIndex].ParentIndex;
        while (IsValidJointIndex(Cursor, Skeleton.Joints.size()) && SimIndexOfJoint[static_cast<usize>(Cursor)] < 0) {
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        Joint.ParentSimIndex =
            IsValidJointIndex(Cursor, Skeleton.Joints.size()) ? SimIndexOfJoint[static_cast<usize>(Cursor)] : -1;
    }
}

[[nodiscard]] bool CarriesJoint(const asset::SkeletonAssetData& Skeleton, u32 Carrier, i32 JointIndex) {
    while (IsValidJointIndex(JointIndex, Skeleton.Joints.size())) {
        if (std::cmp_equal(JointIndex, Carrier)) {
            return true;
        }
        JointIndex = Skeleton.Joints[static_cast<usize>(JointIndex)].ParentIndex;
    }
    return false;
}

// Weighs each body collider from 1 at its surface to 0 one radius away. A body part that carries the strand is left
// out: the strand already moves with it.
void FindNearBodies(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<core::Mat4>& BindModel,
    const std::vector<i32>& DriverOfCollider,
    SpringBoneRig& OutRig
) {
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        Joint.NearBodyBegin = static_cast<u32>(OutRig.NearBodies.size());
        const i32 AnchorJoint =
            Joint.AnchorIndex >= 0 ? static_cast<i32>(OutRig.AnchorJoints[static_cast<usize>(Joint.AnchorIndex)]) : -1;
        const core::Vec3 BindTail = TransformPoint(BindModel[TailFrameJoint(OutRig, Joint)], Joint.VirtualTailLocal);
        for (u32 Ref = 0; Ref < Joint.ColliderRefCount && !Joint.Locked; ++Ref) {
            const u32 ColliderIndex = OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref];
            const SpringBoneRigCollider& Collider = OutRig.Colliders[ColliderIndex];
            if (DriverOfCollider[ColliderIndex] >= 0 || CarriesJoint(Skeleton, Collider.JointIndex, AnchorJoint)) {
                continue;
            }
            const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
            const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
            const core::Vec3 PointB = TransformPoint(ColliderMatrix, Collider.Tail);
            const core::Vec3 Outward = BindTail - ClosestPointOnSegment(BindTail, PointA, PointB);
            const f32 Distance = glm::length(Outward);
            const f32 Radius = Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]});
            if (!(Distance > MinBoneLength) || !(Distance < 2.0f * Radius)) {
                continue;
            }
            const core::Mat4 ToCollider = glm::inverse(ColliderMatrix);
            OutRig.NearBodies.push_back(
                SpringBoneNearBody{
                    .ColliderIndex = ColliderIndex,
                    .Weight = std::min(1.0f, 2.0f - Distance / Radius),
                    .BindGap = Distance - Radius,
                    .BindTail = TransformPoint(ToCollider, BindTail),
                    .Outward = core::Vec3{ToCollider * core::Vec4{Outward, 0.0f}},
                }
            );
        }
        Joint.NearBodyCount = static_cast<u32>(OutRig.NearBodies.size()) - Joint.NearBodyBegin;
    }
}

}  // namespace

void BuildSpringBoneRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& Description,
    u32 MaxJoints,
    SpringBoneRig& OutRig
) {
    OutRig = SpringBoneRig{};
    OutRig.RigBuilt = true;
    const usize JointCount = Skeleton.Joints.size();
    if (JointCount == 0 || Description.Springs.empty()) {
        return;
    }

    const std::vector<i32> ColliderRemap = AddRigColliders(Skeleton, Description, OutRig);
    std::vector<i32> SimIndexOfJoint(JointCount, -1);
    std::vector<u32> Chain;
    for (const asset::SpringBoneSpringDescription& Spring : Description.Springs) {
        const auto RefBegin = static_cast<u32>(OutRig.ColliderRefs.size());
        AddSpringColliderRefs(Description, Spring, ColliderRemap, OutRig);
        const u32 RefCount = static_cast<u32>(OutRig.ColliderRefs.size()) - RefBegin;
        ResolveSpringChain(Skeleton, Spring, SimIndexOfJoint, Chain);
        if (AddSpringSimJoints(Spring, Chain, RefBegin, RefCount, MaxJoints, SimIndexOfJoint, OutRig)) {
            ++OutRig.ChainCount;
        }
    }

    if (OutRig.SimJoints.empty()) {
        OutRig.TailPaths.clear();
        OutRig.Colliders.clear();
        OutRig.ColliderRefs.clear();
        return;
    }

    LinkSideJoints(Skeleton, Description, SimIndexOfJoint, OutRig);
    LinkParentJoints(Skeleton, SimIndexOfJoint, OutRig);
    const std::vector<u8> Affected = AddRigNodes(Skeleton, SimIndexOfJoint, OutRig);
    AssignAnchors(Skeleton, Affected, OutRig);

    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(Skeleton, BindModel);
    const std::vector<i32> DriverOfCollider = AssignDrivenColliders(Skeleton, SimIndexOfJoint, Affected, OutRig);
    DropUnreachableColliderRefs(Skeleton, BindModel, DriverOfCollider, OutRig);
    ResolveBodyLast(DriverOfCollider, OutRig);
    ComputeColliderAllowances(BindModel, OutRig);
    FindNearBodies(Skeleton, BindModel, DriverOfCollider, OutRig);
}

}  // namespace plana::anim
