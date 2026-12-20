#include "plana/anim/SpringBoneSolver.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <utility>

#include "plana/core/Json.h"

namespace plana::anim {

namespace {

constexpr f32 MinBoneLength = 1.0e-6f;
constexpr f32 MinRodContactParam = 0.1f;

[[nodiscard]] core::Vec3 TransformPoint(const core::Mat4& Matrix, const core::Vec3& Point) noexcept {
    return core::Vec3{Matrix * core::Vec4{Point, 1.0f}};
}

[[nodiscard]] core::Quat RotationBetween(const core::Vec3& From, const core::Vec3& To) noexcept {
    const f32 CosAngle = glm::dot(From, To);
    if (CosAngle >= 1.0f - 1.0e-7f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (CosAngle <= -1.0f + 1.0e-6f) {
        core::Vec3 Axis = glm::cross(core::Vec3{1.0f, 0.0f, 0.0f}, From);
        if (glm::dot(Axis, Axis) < 1.0e-6f) {
            Axis = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, From);
        }
        Axis = glm::normalize(Axis);
        return core::Quat{0.0f, Axis.x, Axis.y, Axis.z};
    }
    const core::Vec3 Axis = glm::cross(From, To);
    return glm::normalize(core::Quat{1.0f + CosAngle, Axis.x, Axis.y, Axis.z});
}

[[nodiscard]] core::Vec3 ConstrainLength(
    const core::Vec3& Tail,
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& FallbackDirection
) noexcept {
    const core::Vec3 Delta = Tail - JointPosition;
    const f32 LengthSquared = glm::dot(Delta, Delta);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1.0e-12f) {
        return JointPosition + FallbackDirection * Length;
    }
    return JointPosition + Delta * (Length / std::sqrt(LengthSquared));
}

f32 ClosestParamToSegment(
    const core::Vec3& P0,
    const core::Vec3& P1,
    const core::Vec3& Q0,
    const core::Vec3& Q1
) noexcept {
    const core::Vec3 D1 = P1 - P0;
    const core::Vec3 D2 = Q1 - Q0;
    const core::Vec3 R = P0 - Q0;
    const f32 A = glm::dot(D1, D1);
    const f32 E = glm::dot(D2, D2);
    if (A <= 1.0e-12f) {
        return 0.0f;
    }
    const f32 C = glm::dot(D1, R);
    if (E <= 1.0e-12f) {
        return std::clamp(-C / A, 0.0f, 1.0f);
    }
    const f32 B = glm::dot(D1, D2);
    const f32 F = glm::dot(D2, R);
    const f32 Denom = A * E - B * B;
    f32 S = Denom > 1.0e-12f ? std::clamp((B * F - C * E) / Denom, 0.0f, 1.0f) : 0.0f;
    const f32 T = (B * S + F) / E;
    if (T < 0.0f) {
        S = std::clamp(-C / A, 0.0f, 1.0f);
    } else if (T > 1.0f) {
        S = std::clamp((B - C) / A, 0.0f, 1.0f);
    }
    return S;
}

bool ResolveColliderOnBoneSphere(
    const SpringBoneModelCollider& Collider,
    f32 JointHitRadius,
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& FallbackDirection,
    bool AllowFlip,
    core::Vec3& InOutTail
) noexcept {
    core::Vec3 Closest = Collider.PointA;
    if (Collider.IsCapsule) {
        const core::Vec3 Segment = Collider.PointB - Collider.PointA;
        const f32 SegmentLengthSquared = glm::dot(Segment, Segment);
        if (SegmentLengthSquared > 1.0e-12f) {
            const f32 Param =
                std::clamp(glm::dot(InOutTail - Collider.PointA, Segment) / SegmentLengthSquared, 0.0f, 1.0f);
            Closest = Collider.PointA + Segment * Param;
        }
    }
    const f32 MinDistance = Collider.Radius + JointHitRadius;
    const core::Vec3 Delta = InOutTail - Closest;
    if (MinDistance <= 0.0f || glm::dot(Delta, Delta) >= MinDistance * MinDistance) {
        return false;
    }

    const core::Vec3 ToCollider = Closest - JointPosition;
    const f32 CenterDistance = glm::length(ToCollider);
    if (CenterDistance <= 1.0e-6f) {
        return false;
    }
    const core::Vec3 Axis = ToCollider / CenterDistance;
    const f32 CosLimit = (Length * Length + CenterDistance * CenterDistance - MinDistance * MinDistance) /
        (2.0f * Length * CenterDistance);
    if (CosLimit >= 1.0f) {
        return false;
    }
    if (CosLimit <= -1.0f) {
        if (!AllowFlip) {
            return false;
        }
        InOutTail = JointPosition - Axis * Length;
        return true;
    }
    const core::Vec3 TailDirection = (InOutTail - JointPosition) / Length;
    const f32 CosTail = glm::dot(TailDirection, Axis);
    core::Vec3 Perpendicular = TailDirection - Axis * CosTail;
    f32 PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
    if (PerpendicularLengthSquared <= 1.0e-10f) {
        Perpendicular = FallbackDirection - Axis * glm::dot(FallbackDirection, Axis);
        PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
        if (PerpendicularLengthSquared <= 1.0e-10f) {
            Perpendicular = glm::cross(Axis, core::Vec3{0.0f, 1.0f, 0.0f});
            PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
            if (PerpendicularLengthSquared <= 1.0e-10f) {
                Perpendicular = glm::cross(Axis, core::Vec3{1.0f, 0.0f, 0.0f});
                PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
            }
        }
    }
    Perpendicular /= std::sqrt(PerpendicularLengthSquared);
    const f32 SinLimit = std::sqrt(std::max(0.0f, 1.0f - CosLimit * CosLimit));
    InOutTail = JointPosition + (Axis * CosLimit + Perpendicular * SinLimit) * Length;
    return true;
}

bool ClampSwingAngle(
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& RestDirection,
    f32 MaxAngle,
    f32 CosMaxAngle,
    core::Vec3& InOutTail
) noexcept {
    const core::Vec3 TailDirection = (InOutTail - JointPosition) / Length;
    const f32 CosTail = glm::dot(TailDirection, RestDirection);
    if (CosTail >= CosMaxAngle) {
        return false;
    }
    core::Vec3 Perpendicular = TailDirection - RestDirection * CosTail;
    f32 PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
    if (PerpendicularLengthSquared <= 1.0e-10f) {
        Perpendicular = glm::cross(RestDirection, core::Vec3{0.0f, 1.0f, 0.0f});
        PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
        if (PerpendicularLengthSquared <= 1.0e-10f) {
            Perpendicular = glm::cross(RestDirection, core::Vec3{1.0f, 0.0f, 0.0f});
            PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
        }
    }
    Perpendicular /= std::sqrt(PerpendicularLengthSquared);
    InOutTail = JointPosition + (RestDirection * CosMaxAngle + Perpendicular * std::sin(MaxAngle)) * Length;
    return true;
}

}  // namespace

const core::TypeDescriptor& SpringBoneTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = SpringBoneTuningParams;
        using Wind = SpringBoneWindParams;
        core::TypeBuilder<Self> Builder(
            "SpringBoneTuningParams",
            "SpringBone secondary physics every character shares"
        );
        Builder.Field("Enabled", &Self::Enabled)
            .Describe("Simulate SpringBone chains at all")
            .Field("Substeps", &Self::Substeps)
            .Describe("Solver substeps per tick")
            .Range(1.0, 8.0)
            .Field("MaxCatchUpTicks", &Self::MaxCatchUpTicks)
            .Describe("Most skipped ticks a throttled character catches up in one step")
            .Range(1.0, 8.0)
            .Field("CollisionIterations", &Self::CollisionIterations)
            .Describe("Collider passes per substep")
            .Range(0.0, 8.0)
            .Field("MaxJointsPerEntity", &Self::MaxJointsPerEntity)
            .Describe("Most simulated joints per character; the rest only follow the animation")
            .Range(0.0, 4096.0)
            .Field("ReferenceRateHz", &Self::ReferenceRateHz)
            .Describe("Step rate the per-step joint values are authored for")
            .Range(1.0, 1000.0)
            .Field("StiffnessScale", &Self::StiffnessScale)
            .Describe("Scales every joint's stiffness")
            .Range(0.0, 10.0)
            .Field("GravityScale", &Self::GravityScale)
            .Describe("Scales every joint's gravity")
            .Range(-10.0, 10.0)
            .Field("DragScale", &Self::DragScale)
            .Describe("Scales every joint's drag")
            .Range(0.0, 10.0)
            .Field("HitRadiusScale", &Self::HitRadiusScale)
            .Describe("Scales every joint's collision radius")
            .Range(0.0, 10.0)
            .Field("SideShareFraction", &Self::SideShareFraction)
            .Describe("Share of the swing difference to side neighbors a linked strand closes per reference-rate step")
            .Range(0.0, 1.0)
            .Field("InertiaClampSpeedMps", &Self::InertiaClampSpeedMps)
            .Describe("Root motion faster than this is carried instead of turning into swing")
            .Range(0.0, 1.0e4)
            .Field("InertiaClampTurnRateDegPerSec", &Self::InertiaClampTurnRateDegPerSec)
            .Describe("Root turning faster than this is carried instead of turning into swing")
            .Range(0.0, 1.0e5)
            .Field("TeleportResetSpeedMps", &Self::TeleportResetSpeedMps)
            .Describe("Root motion faster than this snaps the chains back to the rest pose")
            .Range(0.0, 1.0e8)
            .Field("MaxTailSpeedMps", &Self::MaxTailSpeedMps)
            .Describe("Fastest a joint tail moves")
            .Range(0.01, 1000.0)
            .Field("AnchorInertiaScale", &Self::AnchorInertiaScale)
            .Describe("Share of a chain anchor's animated motion that turns into swing")
            .Range(0.0, 1.0)
            .Field("Wind.Direction", &Self::Wind, &Wind::Direction)
            .Describe("Wind direction")
            .Field("Wind.Strength", &Self::Wind, &Wind::Strength)
            .Describe("Steady wind force")
            .Range(-100.0, 100.0)
            .Field("Wind.GustStrength", &Self::Wind, &Wind::GustStrength)
            .Describe("Gust force on top of the steady wind")
            .Range(0.0, 100.0)
            .Field("Wind.GustFrequencyHz", &Self::Wind, &Wind::GustFrequencyHz)
            .Describe("Gusts per second")
            .Range(0.0, 100.0)
            .Field("Wind.SpatialPhasePerM", &Self::Wind, &Wind::SpatialPhasePerM)
            .Describe("Gust phase change per meter along the wind, so a gust travels")
            .Range(0.0, 1000.0);
        return Builder.Build();
    }();
    return Descriptor;
}

core::Vec3 EvaluateSpringBoneWind(
    const SpringBoneWindParams& Wind,
    f64 SimTimeSec,
    const core::DVec3& WorldPosition
) noexcept {
    const f32 DirectionLengthSquared = glm::dot(Wind.Direction, Wind.Direction);
    if (!std::isfinite(DirectionLengthSquared) || DirectionLengthSquared <= 1.0e-12f) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 Direction = Wind.Direction / std::sqrt(DirectionLengthSquared);
    f32 Gust = 0.0f;
    if (Wind.GustStrength != 0.0f) {
        constexpr f64 TwoPi = 2.0 * std::numbers::pi_v<f64>;
        const f64 Along = WorldPosition.x * static_cast<f64>(Direction.x) +
            WorldPosition.y * static_cast<f64>(Direction.y) + WorldPosition.z * static_cast<f64>(Direction.z);
        const f64 Phase = TwoPi * static_cast<f64>(Wind.GustFrequencyHz) * SimTimeSec -
            static_cast<f64>(Wind.SpatialPhasePerM) * Along;
        const f64 Wave = (std::sin(Phase) + 0.5 * std::sin(2.3 * Phase + 1.7)) / 1.5;
        Gust = std::isfinite(Wave) ? static_cast<f32>(Wave) : 0.0f;
    }
    return Direction * (Wind.Strength + Wind.GustStrength * Gust);
}

namespace {

// The description's cached joint index when it still names the same joint, else a lookup by name.
[[nodiscard]] i32 ResolveRigJoint(const asset::SkeletonAssetData& Skeleton, const std::string& Name, i32 CachedIndex) {
    if (IsValidJointIndex(CachedIndex, Skeleton.Joints.size()) &&
        (Name.empty() || Skeleton.Joints[static_cast<usize>(CachedIndex)].Name == Name)) {
        return CachedIndex;
    }
    return Name.empty() ? -1 : Skeleton.FindJointIndexByName(Name);
}

// Adds every usable collider to the rig; returns the rig index of each description collider (-1 when dropped).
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

// Appends the spring's colliders (from all its groups, each once) to OutRig.ColliderRefs.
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

// The spring's joints as skeleton indices, cut at the first joint that is missing, already simulated, or not a
// child of the previous one.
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

// Copies the joint's physical parameters, replacing non-finite or out-of-range values with safe defaults.
void CopySanitizedJointParams(const asset::SpringBoneJointDescription& Source, SpringBoneSimJoint& Destination) {
    Destination.HitRadius = std::isfinite(Source.HitRadius) ? std::max(0.0f, Source.HitRadius) : 0.0f;
    Destination.Stiffness = std::isfinite(Source.Stiffness) ? std::max(0.0f, Source.Stiffness) : 0.0f;
    Destination.GravityPower = std::isfinite(Source.GravityPower) ? Source.GravityPower : 0.0f;
    const f32 DirectionLengthSquared = glm::dot(Source.GravityDirection, Source.GravityDirection);
    Destination.GravityDirection = (std::isfinite(DirectionLengthSquared) && DirectionLengthSquared > 1.0e-12f)
        ? (Source.GravityDirection / std::sqrt(DirectionLengthSquared))
        : core::Vec3{0.0f, -1.0f, 0.0f};
    Destination.DragForce = std::isfinite(Source.DragForce) ? std::clamp(Source.DragForce, 0.0f, 1.0f) : 0.5f;
    Destination.MaxAngleRad =
        (std::isfinite(Source.MaxAngleRad) && Source.MaxAngleRad > 0.0f && Source.MaxAngleRad < std::numbers::pi_v<f32>)
        ? Source.MaxAngleRad
        : 0.0f;
    Destination.PosePull = std::isfinite(Source.PosePull) ? std::clamp(Source.PosePull, 0.0f, 1.0f) : 0.0f;
}

// Adds a simulated joint for each chain joint that swings (rigid joints ride along in the tail path of the joint
// above them); returns whether any joint of the spring is simulated.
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
    bool AnySimulated = false;
    for (usize Index = 0; Index < Count; ++Index) {
        const asset::SpringBoneJointDescription& Source = Spring.Joints[Index];
        const bool IsLast = (Index + 1u == Count);
        if (IsLast && !HasVirtualTail) {
            break;
        }
        const bool Locked = Source.Rigid && Index == 0u && RefCount > 0u &&
            std::all_of(Spring.Joints.begin(),
                        Spring.Joints.begin() + static_cast<std::ptrdiff_t>(Count - 1u),
                        [](const asset::SpringBoneJointDescription& Joint) {
                            return Joint.Rigid;
                        });
        if (Source.Rigid && !Locked) {
            continue;
        }
        if (OutRig.SimJoints.size() >= MaxJoints) {
            ++OutRig.JointsOverBudget;
            continue;
        }
        SpringBoneSimJoint Destination{};
        Destination.JointIndex = Chain[Index];
        usize TailIndex = Index;
        while (TailIndex + 1u < Count && (TailIndex == Index || Spring.Joints[TailIndex].Rigid)) {
            ++TailIndex;
        }
        const bool EndsInVirtualTail =
            HasVirtualTail && (TailIndex == Index || (TailIndex + 1u == Count && Spring.Joints[TailIndex].Rigid));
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

// Links each simulated joint to the simulated joints named as its side neighbours (skirt strands that share swing).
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

// Adds the simulated joints and everything below them to OutRig.Nodes, parents before children; returns which
// skeleton joints the spring bones move (1 = moved).
[[nodiscard]] std::vector<u8> AddRigNodes(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<i32>& SimIndexOfJoint,
    SpringBoneRig& OutRig
) {
    const usize JointCount = Skeleton.Joints.size();
    std::vector<u32> Depth(JointCount, 0u);
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        u32 Hops = 0;
        i32 Cursor = Skeleton.Joints[JIndex].ParentIndex;
        while (IsValidJointIndex(Cursor, JointCount) && Hops < JointCount) {
            ++Hops;
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        Depth[JIndex] = Hops;
    }
    std::vector<u32> Order(JointCount);
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        Order[JIndex] = static_cast<u32>(JIndex);
    }
    std::ranges::sort(Order, [&Depth](u32 Lhs, u32 Rhs) {
        return (Depth[Lhs] != Depth[Rhs]) ? (Depth[Lhs] < Depth[Rhs]) : (Lhs < Rhs);
    });
    std::vector<u8> Affected(JointCount, 0u);
    for (const u32 JIndex : Order) {
        const i32 Parent = Skeleton.Joints[JIndex].ParentIndex;
        const bool ParentAffected = IsValidJointIndex(Parent, JointCount) && Affected[static_cast<usize>(Parent)] != 0u;
        if (SimIndexOfJoint[JIndex] >= 0 || ParentAffected) {
            Affected[JIndex] = 1u;
            OutRig.Nodes.push_back(SpringBoneRigNode{.JointIndex = JIndex, .SimJointIndex = SimIndexOfJoint[JIndex]});
        }
    }
    return Affected;
}

// Gives each simulated joint the nearest unmoved ancestor (its anchor), whose motion it inherits.
void AssignAnchors(const asset::SkeletonAssetData& Skeleton, const std::vector<u8>& Affected, SpringBoneRig& OutRig) {
    const usize JointCount = Skeleton.Joints.size();
    std::vector<i32> AnchorOfJoint(JointCount, -1);
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        i32 Cursor = Skeleton.Joints[Joint.JointIndex].ParentIndex;
        for (usize Hops = 0;
             Hops < JointCount && IsValidJointIndex(Cursor, JointCount) && Affected[static_cast<usize>(Cursor)] != 0u;
             ++Hops) {
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        if (Cursor < 0 || !std::cmp_less(Cursor, JointCount)) {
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

// Finds, for each collider on a moved joint, the simulated joint that carries it and lists it under that joint;
// returns the carrying sim joint of each collider (-1 = rides an unmoved joint).
[[nodiscard]] std::vector<i32> AssignDrivenColliders(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<i32>& SimIndexOfJoint,
    const std::vector<u8>& Affected,
    SpringBoneRig& OutRig
) {
    const usize JointCount = Skeleton.Joints.size();
    std::vector<i32> DriverOfCollider(OutRig.Colliders.size(), -1);
    for (usize Index = 0; Index < OutRig.Colliders.size(); ++Index) {
        i32 Cursor = static_cast<i32>(OutRig.Colliders[Index].JointIndex);
        for (usize Hops = 0; Hops < JointCount && Cursor >= 0 && Affected[static_cast<usize>(Cursor)] != 0u; ++Hops) {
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

// The joint whose frame holds the joint's tail: the last joint of its tail path, or the joint itself.
[[nodiscard]] u32 TailFrameJoint(const SpringBoneRig& Rig, const SpringBoneSimJoint& Joint) {
    return Joint.TailPathCount > 0u ? Rig.TailPaths[Joint.TailPathBegin + Joint.TailPathCount - 1u] : Joint.JointIndex;
}

// Signed distance from Point to the collider's surface in the bind pose.
[[nodiscard]] f32 BindDistanceToCollider(
    const std::vector<core::Mat4>& BindModel,
    const SpringBoneRigCollider& Collider,
    const core::Vec3& Point
) {
    const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
    const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
    const core::Vec3 Segment = TransformPoint(ColliderMatrix, Collider.Tail) - PointA;
    const f32 SegmentLengthSquared = glm::dot(Segment, Segment);
    const f32 Param = SegmentLengthSquared > 1.0e-12f
        ? std::clamp(glm::dot(Point - PointA, Segment) / SegmentLengthSquared, 0.0f, 1.0f)
        : 0.0f;
    return glm::length(Point - (PointA + Segment * Param)) -
        Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]});
}

// Drops collider refs a joint can never touch: colliders carried by the joint itself or a joint solved after it, and
// colliders out of reach of its bind-pose tail.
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

// How far each joint already sits inside each of its colliders in the bind pose; the solver lets it stay that deep.
void ComputeColliderAllowances(const std::vector<core::Mat4>& BindModel, SpringBoneRig& OutRig) {
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        Joint.ColliderAllowanceBegin = static_cast<u32>(OutRig.ColliderAllowances.size());
        const core::Vec3 BindTail = TransformPoint(BindModel[TailFrameJoint(OutRig, Joint)], Joint.VirtualTailLocal);
        const core::Vec3 BindHead{BindModel[Joint.JointIndex][3]};
        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
            const SpringBoneRigCollider& Collider = OutRig.Colliders[OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref]];
            const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
            const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
            const core::Vec3 Segment = TransformPoint(ColliderMatrix, Collider.Tail) - PointA;
            const core::Vec3 Probe = Joint.Locked
                ? glm::mix(BindHead, BindTail, ClosestParamToSegment(BindHead, BindTail, PointA, PointA + Segment))
                : BindTail;
            const f32 SegmentLengthSquared = glm::dot(Segment, Segment);
            const f32 Param = SegmentLengthSquared > 1.0e-12f
                ? std::clamp(glm::dot(Probe - PointA, Segment) / SegmentLengthSquared, 0.0f, 1.0f)
                : 0.0f;
            const f32 Overlap = Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]}) + Joint.HitRadius -
                glm::length(Probe - (PointA + Segment * Param));
            OutRig.ColliderAllowances.push_back(std::isfinite(Overlap) ? std::max(0.0f, Overlap) : 0.0f);
        }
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
    const std::vector<u8> Affected = AddRigNodes(Skeleton, SimIndexOfJoint, OutRig);
    AssignAnchors(Skeleton, Affected, OutRig);

    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(Skeleton, BindModel);
    const std::vector<i32> DriverOfCollider = AssignDrivenColliders(Skeleton, SimIndexOfJoint, Affected, OutRig);
    DropUnreachableColliderRefs(Skeleton, BindModel, DriverOfCollider, OutRig);
    ComputeColliderAllowances(BindModel, OutRig);
}

void PrepareSpringBoneSimulation(const SpringBoneRig& Rig, SpringBoneSimState& Sim) {
    const usize JointCount = Rig.SimJoints.size();
    if (Sim.CurrentTails.size() == JointCount && Sim.PreviousTails.size() == JointCount &&
        Sim.PreviousJointHeads.size() == JointCount && Sim.PreviousRestTails.size() == JointCount &&
        Sim.ModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousAnchorPositions.size() == Rig.AnchorJoints.size() &&
        Sim.PreviousAnchorRotations.size() == Rig.AnchorJoints.size()) {
        return;
    }
    ResetSpringBoneSimulation(Sim);
    Sim.CurrentTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousJointHeads.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousRestTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.ModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PreviousModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PreviousAnchorPositions.assign(Rig.AnchorJoints.size(), core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousAnchorRotations.assign(Rig.AnchorJoints.size(), core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
}

void ResetSpringBoneSimulation(SpringBoneSimState& Sim) noexcept {
    if (Sim.SimInitialized) {
        ++Sim.ResetCount;
    }
    Sim.SimInitialized = false;
    Sim.LastSubsteps = 0;
}

namespace {

// How many substeps one StepSpringBones call runs and how long each is: whole fixed ticks (capped for catch-up), each
// split into Tuning.Substeps.
struct SpringStepTiming {
    u32 StepCount = 0;
    f32 SubstepDeltaSec = 0.0f;
    f32 SimulatedSec = 0.0f;
};

[[nodiscard]] SpringStepTiming ComputeSpringStepTiming(
    const SpringBoneTuningParams& Tuning,
    const SpringBoneStepInput& Input
) noexcept {
    const f32 DeltaSec = (std::isfinite(Input.DeltaSec) && Input.DeltaSec > 0.0f) ? Input.DeltaSec : 0.0f;
    const f32 TickDeltaSec = (std::isfinite(Input.TickSec) && Input.TickSec > 0.0f) ? Input.TickSec : DeltaSec;
    u32 TickCount = 0;
    if (DeltaSec > 0.0f) {
        const f32 RawTicks = std::round(DeltaSec / TickDeltaSec);
        const f32 MaxTicks = static_cast<f32>(std::max(1u, Tuning.MaxCatchUpTicks));
        TickCount = static_cast<u32>(std::clamp(RawTicks, 1.0f, MaxTicks));
    }
    SpringStepTiming Timing;
    Timing.StepCount = TickCount * std::max(1u, Tuning.Substeps);
    Timing.SubstepDeltaSec = (Timing.StepCount > 0u) ? (DeltaSec / static_cast<f32>(Timing.StepCount)) : 0.0f;
    Timing.SimulatedSec = static_cast<f32>(TickCount) * TickDeltaSec;
    return Timing;
}

[[nodiscard]] f32 SafeEntityScale(const SpringBoneStepInput& Input) noexcept {
    const f32 RawScale = std::abs(Input.EntityUniformScale);
    return (std::isfinite(RawScale) && RawScale > 1.0e-4f) ? RawScale : 1.0f;
}

// The entity's turn since the previous call, in model space, limited to MaxAngle.
[[nodiscard]] core::Quat ClampedModelSpaceTurn(
    const core::Quat& PreviousRotation,
    const core::Quat& EntityRotation,
    f32 MaxAngle
) noexcept {
    core::Quat RelativeRotation = glm::normalize(glm::conjugate(EntityRotation) * PreviousRotation);
    if (RelativeRotation.w < 0.0f) {
        RelativeRotation = -RelativeRotation;
    }
    const f32 Angle = 2.0f * std::acos(std::clamp(RelativeRotation.w, -1.0f, 1.0f));
    if (Angle > MaxAngle) {
        RelativeRotation = (Angle > 1.0e-6f)
            ? glm::normalize(glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, RelativeRotation, MaxAngle / Angle))
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (!std::isfinite(RelativeRotation.w) || !std::isfinite(RelativeRotation.x) ||
        !std::isfinite(RelativeRotation.y) || !std::isfinite(RelativeRotation.z)) {
        RelativeRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    return RelativeRotation;
}

// Carries the previous call's tails and colliders along with the entity's own move and turn, up to the inertia clamp
// limits, so a fast move swings the strands only by what exceeds them. A teleport resets the simulation instead.
void FollowEntityMotion(
    const SpringBoneTuningParams& Tuning,
    const SpringBoneStepInput& Input,
    f32 SimulatedSec,
    f32 InverseScale,
    SpringBoneSimState& Sim
) noexcept {
    const core::Quat EntityRotation = Input.EntityWorldRotation;
    const core::DVec3 RootDelta = Input.EntityWorldPosition.OffsetFrom(Sim.PreviousEntityWorldPosition);
    const f64 RootDistance = std::sqrt(glm::dot(RootDelta, RootDelta));
    if (!std::isfinite(RootDistance) ||
        RootDistance > static_cast<f64>(Tuning.TeleportResetSpeedMps) * static_cast<f64>(SimulatedSec)) {
        ResetSpringBoneSimulation(Sim);
        return;
    }
    core::Vec3 WorldShift{
        static_cast<f32>(-RootDelta.x),
        static_cast<f32>(-RootDelta.y),
        static_cast<f32>(-RootDelta.z),
    };
    const f32 RootDistanceF = static_cast<f32>(RootDistance);
    const f32 MaxDistance = Tuning.InertiaClampSpeedMps * SimulatedSec;
    if (RootDistanceF > MaxDistance) {
        WorldShift *= (RootDistanceF > 0.0f) ? (MaxDistance / RootDistanceF) : 0.0f;
    }
    const core::Vec3 ModelShift = (glm::conjugate(EntityRotation) * WorldShift) * InverseScale;

    core::Quat RelativeRotation{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Quat& PreviousRotation = Sim.PreviousEntityWorldRotation;
    const bool RotationChanged = PreviousRotation.w != EntityRotation.w || PreviousRotation.x != EntityRotation.x ||
        PreviousRotation.y != EntityRotation.y || PreviousRotation.z != EntityRotation.z;
    if (RotationChanged) {
        const f32 MaxAngle = glm::radians(Tuning.InertiaClampTurnRateDegPerSec) * SimulatedSec;
        RelativeRotation = ClampedModelSpaceTurn(PreviousRotation, EntityRotation, MaxAngle);
    }
    const bool HasShift = ModelShift.x != 0.0f || ModelShift.y != 0.0f || ModelShift.z != 0.0f;
    if (!RotationChanged && !HasShift) {
        return;
    }
    for (usize Index = 0; Index < Sim.CurrentTails.size(); ++Index) {
        Sim.CurrentTails[Index] = RelativeRotation * Sim.CurrentTails[Index] + ModelShift;
        Sim.PreviousTails[Index] = RelativeRotation * Sim.PreviousTails[Index] + ModelShift;
        Sim.PreviousJointHeads[Index] = RelativeRotation * Sim.PreviousJointHeads[Index] + ModelShift;
        Sim.PreviousRestTails[Index] = RelativeRotation * Sim.PreviousRestTails[Index] + ModelShift;
    }
    for (SpringBoneModelCollider& Collider : Sim.PreviousModelColliders) {
        Collider.PointA = RelativeRotation * Collider.PointA + ModelShift;
        Collider.PointB = RelativeRotation * Collider.PointB + ModelShift;
    }
}

// Places rig collider Index on BoneMatrix (model space); on the first call also as its previous place.
void PoseModelCollider(const SpringBoneRig& Rig, SpringBoneSimState& Sim, usize Index, const core::Mat4& BoneMatrix) {
    const SpringBoneRigCollider& Source = Rig.Colliders[Index];
    SpringBoneModelCollider& Destination = Sim.ModelColliders[Index];
    Destination.PointA = TransformPoint(BoneMatrix, Source.Offset);
    Destination.PointB = Source.IsCapsule ? TransformPoint(BoneMatrix, Source.Tail) : Destination.PointA;
    Destination.Radius = Source.Radius * glm::length(core::Vec3{BoneMatrix[0]});
    Destination.IsCapsule = Source.IsCapsule;
    if (!Sim.SimInitialized) {
        Sim.PreviousModelColliders[Index] = Destination;
    }
}

// Moves the colliders a simulated joint carries by its swing: from its rest matrix (still in ModelSpaceMatrices) to
// SolvedMatrix.
void PoseDrivenColliders(
    const SpringBoneRig& Rig,
    SpringBoneSimState& Sim,
    std::span<const core::Mat4> ModelSpaceMatrices,
    const SpringBoneSimJoint& Joint,
    usize JIndex,
    const core::Mat4& SolvedMatrix
) {
    if (Joint.DrivenColliderCount == 0u) {
        return;
    }
    const core::Mat4 Delta = SolvedMatrix * glm::inverse(ModelSpaceMatrices[JIndex]);
    for (u32 Ref = 0; Ref < Joint.DrivenColliderCount; ++Ref) {
        const u32 Index = Rig.DrivenColliders[Joint.DrivenColliderBegin + Ref];
        PoseModelCollider(Rig, Sim, Index, Delta * ModelSpaceMatrices[Rig.Colliders[Index].JointIndex]);
    }
}

// The joint's tail in its own frame: the virtual tail carried up its tail path of rigid joints.
[[nodiscard]] core::Vec3 RestTailLocal(
    const SpringBoneRig& Rig,
    const SpringBoneSimJoint& Joint,
    std::span<const JointLocalTransform> LocalPoses
) {
    core::Vec3 TailLocal = Joint.VirtualTailLocal;
    for (u32 Step = Joint.TailPathCount; Step > 0u; --Step) {
        const JointLocalTransform& PathLocal = LocalPoses[Rig.TailPaths[Joint.TailPathBegin + Step - 1u]];
        const bool IsTailJoint = Step == Joint.TailPathCount && Joint.VirtualTailLocal == core::Vec3{0.0f};
        TailLocal = IsTailJoint ? PathLocal.Translation : TransformPoint(PathLocal.ToMatrix(), TailLocal);
    }
    return TailLocal;
}

// Where the animation alone puts a joint this call, and where it put it on the previous call.
struct SpringJointRest {
    core::Vec3 Head{0.0f};
    core::Vec3 Tail{0.0f};
    core::Vec3 Direction{0.0f};
    f32 Length = 0.0f;
    core::Vec3 PreviousHead{0.0f};
    core::Vec3 PreviousTail{0.0f};
};

// One joint's per-call forces and limits, shared by all its substeps.
struct SpringJointStepParams {
    core::Vec3 ForceStep{0.0f};
    f32 StiffnessStep = 0.0f;
    f32 InverseStepCount = 0.0f;
    f32 Retention = 0.0f;
    f32 HitRadius = 0.0f;
    bool HasAngleLimit = false;
    f32 PullStep = 0.0f;
    f32 CosMaxAngle = -1.0f;
    bool Linked = false;
    core::Vec3 SideSwing{0.0f};
    f32 SideStep = 0.0f;
};

// The anchor joint's move over this call, which a joint partly inherits as it happens (AnchorInertiaScale < 1).
struct AnchorCarryPath {
    bool Active = false;
    core::Vec3 PositionStart{0.0f};
    core::Vec3 PositionEnd{0.0f};
    core::Quat RotationStart{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat RotationEnd{1.0f, 0.0f, 0.0f, 0.0f};
};

// One substep's head and rest direction, blended from the previous call's rest pose toward this one's.
struct SpringSubstep {
    bool LastStep = false;
    f32 Alpha = 0.0f;
    core::Vec3 Head{0.0f};
    core::Vec3 RestDirection{0.0f};
};

[[nodiscard]] core::Mat4 SwingJointMatrix(
    const core::Mat4& RestMatrix,
    const SpringJointRest& Rest,
    const core::Vec3& Tail
) noexcept {
    const core::Vec3 SwingDirection = (Tail - Rest.Head) / Rest.Length;
    const core::Quat Swing = RotationBetween(Rest.Direction, glm::normalize(SwingDirection));
    core::Mat4 NewMatrix = RestMatrix;
    NewMatrix[0] = core::Vec4{Swing * core::Vec3{RestMatrix[0]}, 0.0f};
    NewMatrix[1] = core::Vec4{Swing * core::Vec3{RestMatrix[1]}, 0.0f};
    NewMatrix[2] = core::Vec4{Swing * core::Vec3{RestMatrix[2]}, 0.0f};
    return NewMatrix;
}

// The tail solve of one StepSpringBones call: the call's constants and counters, and the per-joint steps.
class SpringBoneStepper {
public:
    SpringBoneStepper(
        const SpringBoneRig& InRig,
        SpringBoneSimState& InSim,
        const SpringBoneTuningParams& InTuning,
        const SpringBoneStepInput& InInput,
        const SpringStepTiming& Timing,
        std::span<const core::Mat4> InModelSpaceMatrices
    ) noexcept
        : Rig(InRig)
        , Sim(InSim)
        , Tuning(InTuning)
        , Input(InInput)
        , ModelSpaceMatrices(InModelSpaceMatrices) {
        const f32 SubstepDeltaSec = Timing.SubstepDeltaSec;
        const f32 InverseScale = 1.0f / EntityScale;
        const f32 RefHz = std::max(1.0f, Tuning.ReferenceRateHz);
        StepCount = Timing.StepCount;
        // Displacement gain so that one substep at the reference rate reproduces the VRM update exactly.
        ForceGain = SubstepDeltaSec * SubstepDeltaSec * RefHz * InverseScale;
        RetentionExponent = SubstepDeltaSec * RefHz;
        MaxInertia = std::max(0.0f, Tuning.MaxTailSpeedMps) * SubstepDeltaSec * InverseScale;
        InverseSubstepDeltaSec = (SubstepDeltaSec > 0.0f) ? (1.0f / SubstepDeltaSec) : 0.0f;
        AnchorCarry = 1.0f - std::clamp(Tuning.AnchorInertiaScale * Input.AnchorInertiaScale, 0.0f, 1.0f);
        AnchorCarryActive = WasInitialized && StepCount > 0u && AnchorCarry > 0.0f;
    }

    // Simulates the joint's tail, stores it in Sim when the call commits, and returns the joint's swung matrix.
    [[nodiscard]] core::Mat4 SolveJoint(
        usize SimIndex,
        const core::Mat4& RestMatrix,
        std::span<const JointLocalTransform> LocalPoses
    ) noexcept {
        const SpringBoneSimJoint& Joint = Rig.SimJoints[SimIndex];
        const core::Vec3 JointPosition{RestMatrix[3]};
        const core::Vec3 RestTail = TransformPoint(RestMatrix, RestTailLocal(Rig, Joint, LocalPoses));
        const core::Vec3 RestVector = RestTail - JointPosition;
        const f32 Length = glm::length(RestVector);
        if (!std::isfinite(Length) || Length <= MinBoneLength) {
            if (StepCount > 0u) {
                Sim.CurrentTails[SimIndex] = JointPosition;
                Sim.PreviousTails[SimIndex] = JointPosition;
                Sim.PreviousJointHeads[SimIndex] = JointPosition;
                Sim.PreviousRestTails[SimIndex] = RestTail;
            }
            return RestMatrix;
        }
        SpringJointRest Rest{
            .Head = JointPosition,
            .Tail = RestTail,
            .Direction = RestVector / Length,
            .Length = Length,
            .PreviousHead = Sim.PreviousJointHeads[SimIndex],
            .PreviousTail = Sim.PreviousRestTails[SimIndex],
        };
        if (!WasInitialized || !core::IsFiniteVec3(Rest.PreviousHead) || !core::IsFiniteVec3(Rest.PreviousTail)) {
            Rest.PreviousHead = JointPosition;
            Rest.PreviousTail = RestTail;
        }

        core::Vec3 Current = Sim.CurrentTails[SimIndex];
        core::Vec3 Previous = Sim.PreviousTails[SimIndex];
        if (!WasInitialized || !core::IsFiniteVec3(Current) || !core::IsFiniteVec3(Previous)) {
            Current = RestTail;
            Previous = RestTail;
        }
        if (StepCount > 0u) {
            SimulateSubsteps(Joint, Rest, Current, Previous);
        } else {
            const f32 HeldLength = glm::length(Current - JointPosition);
            if (!(std::abs(HeldLength - Length) <= Length * 1.0e-4f)) {
                Current = ConstrainLength(Current, JointPosition, Length, Rest.Direction);
            }
        }
        if (!core::IsFiniteVec3(Current)) {
            Current = RestTail;
            Previous = RestTail;
        }
        if (StepCount > 0u) {
            Sim.CurrentTails[SimIndex] = Current;
            Sim.PreviousTails[SimIndex] = Previous;
            Sim.PreviousJointHeads[SimIndex] = JointPosition;
            Sim.PreviousRestTails[SimIndex] = RestTail;
        }
        return SwingJointMatrix(RestMatrix, Rest, Current);
    }

    [[nodiscard]] u32 Penetrations() const noexcept {
        return PenetrationCount;
    }
    [[nodiscard]] u32 AngleClamps() const noexcept {
        return AngleClampCount;
    }
    [[nodiscard]] f32 MaxAngularSpeed() const noexcept {
        return MaxAngularSpeedRadPerSec;
    }

private:
    void SimulateSubsteps(
        const SpringBoneSimJoint& Joint,
        const SpringJointRest& Rest,
        core::Vec3& Current,
        core::Vec3& Previous
    ) noexcept {
        const SpringJointStepParams Params = MakeJointStepParams(Joint, Rest.Head);
        const AnchorCarryPath Carry = FindAnchorCarryPath(Joint);
        for (u32 Step = 0; Step < StepCount; ++Step) {
            const SpringSubstep Substep = MakeSubstep(Rest, Step, Params.InverseStepCount);
            if (Carry.Active) {
                CarryWithAnchor(
                    Carry,
                    static_cast<f32>(Step) * Params.InverseStepCount,
                    Substep.Alpha,
                    Current,
                    Previous
                );
            }
            core::Vec3 Next = PredictTail(Joint, Params, Substep, Rest.Length, Current, Previous);
            if (Params.Linked && Params.HasAngleLimit &&
                ClampSwingAngle(
                    Substep.Head,
                    Rest.Length,
                    Substep.RestDirection,
                    Joint.MaxAngleRad,
                    Params.CosMaxAngle,
                    Next
                )) {
                ++AngleClampCount;
            }
            if (Joint.ColliderRefCount > 0u) {
                ResolveColliders(Joint, Params, Substep, Rest.Length, Next);
            }
            // The MMD joint limit wins over colliders (applied last, like a hard joint stop), except on linked strands.
            if (Params.HasAngleLimit && !Joint.Locked && !Params.Linked &&
                ClampSwingAngle(
                    Substep.Head,
                    Rest.Length,
                    Substep.RestDirection,
                    Joint.MaxAngleRad,
                    Params.CosMaxAngle,
                    Next
                )) {
                ++AngleClampCount;
            }
            const f32 CosStep = std::clamp(
                glm::dot(Next - Substep.Head, Current - Substep.Head) / (Rest.Length * Rest.Length),
                -1.0f,
                1.0f
            );
            const f32 AngularSpeed = std::acos(CosStep) * InverseSubstepDeltaSec;
            if (std::isfinite(AngularSpeed)) {
                MaxAngularSpeedRadPerSec = std::max(MaxAngularSpeedRadPerSec, AngularSpeed);
            }
            Previous = Current;
            Current = Next;
        }
    }

    [[nodiscard]] SpringJointStepParams MakeJointStepParams(
        const SpringBoneSimJoint& Joint,
        const core::Vec3& JointPosition
    ) const noexcept {
        const f32 GravityMultiplier = Tuning.GravityScale * Input.GravityScale;
        core::Vec3 Force = InverseEntityRotation * (Joint.GravityDirection * (Joint.GravityPower * GravityMultiplier));
        const f32 WindMultiplier = Input.WindScale;
        const bool WindActive =
            WindMultiplier != 0.0f && (Tuning.Wind.Strength != 0.0f || Tuning.Wind.GustStrength != 0.0f);
        if (WindActive) {
            const core::DVec3 EntityPositionD = Input.EntityWorldPosition.ToDVec3();
            const core::Vec3 WorldOffset = EntityRotation * (JointPosition * EntityScale);
            const core::DVec3 JointWorld{
                EntityPositionD.x + static_cast<f64>(WorldOffset.x),
                EntityPositionD.y + static_cast<f64>(WorldOffset.y),
                EntityPositionD.z + static_cast<f64>(WorldOffset.z),
            };
            Force += InverseEntityRotation *
                (EvaluateSpringBoneWind(Tuning.Wind, Input.SimTimeSec, JointWorld) * WindMultiplier);
        }
        const f32 StiffnessMultiplier = Tuning.StiffnessScale * Input.StiffnessScale;
        const f32 DragMultiplier = Tuning.DragScale * Input.DragScale;
        SpringJointStepParams Params;
        Params.ForceStep = Force * ForceGain;
        Params.StiffnessStep = Joint.Stiffness * StiffnessMultiplier * ForceGain;
        Params.InverseStepCount = 1.0f / static_cast<f32>(StepCount);
        Params.Retention = std::pow(std::clamp(1.0f - Joint.DragForce * DragMultiplier, 0.0f, 1.0f), RetentionExponent);
        Params.HitRadius = Joint.HitRadius * Tuning.HitRadiusScale;
        Params.HasAngleLimit = Joint.MaxAngleRad > 0.0f;
        Params.PullStep = Joint.PosePull > 0.0f ? 1.0f - std::pow(1.0f - Joint.PosePull, RetentionExponent) : 0.0f;
        Params.CosMaxAngle = Params.HasAngleLimit ? std::cos(Joint.MaxAngleRad) : -1.0f;

        Params.Linked = Joint.SideCount > 0u;
        if (Params.Linked && WasInitialized) {
            for (u32 Side = 0; Side < Joint.SideCount; ++Side) {
                const usize SideIndex = Rig.SideJoints[Joint.SideBegin + Side];
                Params.SideSwing += Sim.CurrentTails[SideIndex] - Sim.PreviousRestTails[SideIndex];
            }
            Params.SideSwing /= static_cast<f32>(Joint.SideCount);
        }
        Params.SideStep = (Params.Linked && WasInitialized && core::IsFiniteVec3(Params.SideSwing))
            ? 1.0f - std::pow(1.0f - std::clamp(Tuning.SideShareFraction, 0.0f, 1.0f), RetentionExponent)
            : 0.0f;
        return Params;
    }

    [[nodiscard]] AnchorCarryPath FindAnchorCarryPath(const SpringBoneSimJoint& Joint) const noexcept {
        AnchorCarryPath Carry;
        if (!AnchorCarryActive || Joint.AnchorIndex < 0) {
            return Carry;
        }
        const auto AnchorIndex = static_cast<usize>(Joint.AnchorIndex);
        const core::Mat4& AnchorMatrix = ModelSpaceMatrices[Rig.AnchorJoints[AnchorIndex]];
        Carry.PositionStart = Sim.PreviousAnchorPositions[AnchorIndex];
        Carry.RotationStart = Sim.PreviousAnchorRotations[AnchorIndex];
        Carry.PositionEnd = core::Vec3{AnchorMatrix[3]};
        Carry.RotationEnd = core::ExtractRotation(AnchorMatrix);
        if (glm::dot(Carry.RotationStart, Carry.RotationEnd) < 0.0f) {
            Carry.RotationEnd = -Carry.RotationEnd;
        }
        Carry.Active = core::IsFiniteVec3(Carry.PositionStart) && core::IsFiniteVec3(Carry.PositionEnd) &&
            (Carry.PositionStart != Carry.PositionEnd || Carry.RotationStart != Carry.RotationEnd);
        return Carry;
    }

    [[nodiscard]] SpringSubstep MakeSubstep(
        const SpringJointRest& Rest,
        u32 Step,
        f32 InverseStepCount
    ) const noexcept {
        SpringSubstep Substep;
        Substep.LastStep = Step + 1u == StepCount;
        Substep.Alpha = Substep.LastStep ? 1.0f : static_cast<f32>(Step + 1u) * InverseStepCount;
        Substep.Head = Substep.LastStep ? Rest.Head : glm::mix(Rest.PreviousHead, Rest.Head, Substep.Alpha);
        Substep.RestDirection = Rest.Direction;
        if (!Substep.LastStep) {
            const core::Vec3 StepRestVector = glm::mix(Rest.PreviousTail, Rest.Tail, Substep.Alpha) - Substep.Head;
            const f32 StepRestLengthSquared = glm::dot(StepRestVector, StepRestVector);
            if (std::isfinite(StepRestLengthSquared) && StepRestLengthSquared > MinBoneLength * MinBoneLength) {
                Substep.RestDirection = StepRestVector / std::sqrt(StepRestLengthSquared);
            }
        }
        return Substep;
    }

    // Moves the tail with the anchor's motion between StartAlpha and EndAlpha of this call, scaled by AnchorCarry.
    void CarryWithAnchor(
        const AnchorCarryPath& Carry,
        f32 StartAlpha,
        f32 EndAlpha,
        core::Vec3& Current,
        core::Vec3& Previous
    ) const noexcept {
        const core::Vec3 PivotStart = glm::mix(Carry.PositionStart, Carry.PositionEnd, StartAlpha);
        const core::Vec3 PivotEnd = glm::mix(Carry.PositionStart, Carry.PositionEnd, EndAlpha);
        const core::Quat StepRotation = glm::normalize(
            glm::slerp(Carry.RotationStart, Carry.RotationEnd, EndAlpha) *
            glm::conjugate(glm::slerp(Carry.RotationStart, Carry.RotationEnd, StartAlpha))
        );
        const core::Quat CarryRotation =
            glm::normalize(glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, StepRotation, AnchorCarry));
        const core::Vec3 CarryShift = (PivotEnd - PivotStart) * AnchorCarry;
        Current = PivotStart + CarryRotation * (Current - PivotStart) + CarryShift;
        Previous = PivotStart + CarryRotation * (Previous - PivotStart) + CarryShift;
    }

    // The tail after inertia, forces, stiffness and pose pull (a locked joint only eases toward rest), before
    // colliders and the angle limit.
    [[nodiscard]] core::Vec3 PredictTail(
        const SpringBoneSimJoint& Joint,
        const SpringJointStepParams& Params,
        const SpringSubstep& Substep,
        f32 Length,
        const core::Vec3& Current,
        const core::Vec3& Previous
    ) const noexcept {
        const core::Vec3& Head = Substep.Head;
        const core::Vec3& StepRestDirection = Substep.RestDirection;
        core::Vec3 Next = Head + StepRestDirection * Length;
        if (Joint.Locked) {
            const core::Vec3 Toward = Next - Current;
            const f32 TowardLength = glm::length(Toward);
            if (TowardLength > MaxInertia) {
                Next = ConstrainLength(Current + Toward * (MaxInertia / TowardLength), Head, Length, StepRestDirection);
            }
        } else {
            core::Vec3 Inertia = (Current - Previous) * Params.Retention;
            const f32 InertiaLength = glm::length(Inertia);
            if (InertiaLength > MaxInertia) {
                Inertia *= (InertiaLength > 0.0f) ? (MaxInertia / InertiaLength) : 0.0f;
            }
            core::Vec3 Moved = Current + Inertia + Params.ForceStep + StepRestDirection * Params.StiffnessStep;
            Moved += (Head + StepRestDirection * Length - Moved) * Params.PullStep;
            Next = ConstrainLength(Moved, Head, Length, StepRestDirection);
        }
        if (Params.SideStep > 0.0f) {
            const core::Vec3 Swing = Next - (Head + StepRestDirection * Length);
            Next =
                ConstrainLength(Next + (Params.SideSwing - Swing) * Params.SideStep, Head, Length, StepRestDirection);
        }
        return Next;
    }

    void ResolveColliders(
        const SpringBoneSimJoint& Joint,
        const SpringJointStepParams& Params,
        const SpringSubstep& Substep,
        f32 Length,
        core::Vec3& Next
    ) noexcept {
        for (u32 Iteration = 0; Iteration < Tuning.CollisionIterations; ++Iteration) {
            for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
                const u32 ColliderIndex = Rig.ColliderRefs[Joint.ColliderRefBegin + Ref];
                SpringBoneModelCollider StepCollider = Sim.ModelColliders[ColliderIndex];
                if (!Substep.LastStep) {
                    const SpringBoneModelCollider& StartCollider = Sim.PreviousModelColliders[ColliderIndex];
                    const SpringBoneModelCollider& EndCollider = Sim.ModelColliders[ColliderIndex];
                    StepCollider.PointA = glm::mix(StartCollider.PointA, EndCollider.PointA, Substep.Alpha);
                    StepCollider.PointB = glm::mix(StartCollider.PointB, EndCollider.PointB, Substep.Alpha);
                    StepCollider.Radius = glm::mix(StartCollider.Radius, EndCollider.Radius, Substep.Alpha);
                }
                const f32 Allowance = Params.Linked ? 0.0f : Rig.ColliderAllowances[Joint.ColliderAllowanceBegin + Ref];
                const f32 StepHitRadius = std::max(0.0f, Params.HitRadius - Allowance);
                StepCollider.Radius =
                    std::max(0.0f, StepCollider.Radius - std::max(0.0f, Allowance - Params.HitRadius));
                if (PushOutOfCollider(Joint, StepCollider, StepHitRadius, Substep, Length, Next)) {
                    ++PenetrationCount;
                }
            }
        }
    }

    // Pushes the tail (a locked joint: the whole rod) out of the collider; returns whether it was inside.
    [[nodiscard]] static bool PushOutOfCollider(
        const SpringBoneSimJoint& Joint,
        const SpringBoneModelCollider& Collider,
        f32 HitRadius,
        const SpringSubstep& Substep,
        f32 Length,
        core::Vec3& Next
    ) noexcept {
        const core::Vec3& Head = Substep.Head;
        if (!Joint.Locked) {
            return ResolveColliderOnBoneSphere(Collider, HitRadius, Head, Length, Substep.RestDirection, true, Next);
        }
        const f32 Param = ClosestParamToSegment(Head, Next, Collider.PointA, Collider.PointB);
        const f32 ProbeLength = Length * Param;
        core::Vec3 Probe = Head + (Next - Head) * Param;
        if (Param > MinRodContactParam && ProbeLength > MinBoneLength &&
            ResolveColliderOnBoneSphere(Collider, HitRadius, Head, ProbeLength, Substep.RestDirection, false, Probe)) {
            Next = Head + (Probe - Head) * (Length / ProbeLength);
            return true;
        }
        return false;
    }

    const SpringBoneRig& Rig;
    SpringBoneSimState& Sim;
    const SpringBoneTuningParams& Tuning;
    const SpringBoneStepInput& Input;
    std::span<const core::Mat4> ModelSpaceMatrices;
    f32 EntityScale = SafeEntityScale(Input);
    core::Quat EntityRotation = Input.EntityWorldRotation;
    core::Quat InverseEntityRotation = glm::conjugate(EntityRotation);
    bool WasInitialized = Sim.SimInitialized;
    u32 StepCount = 0;
    f32 ForceGain = 0.0f;
    f32 RetentionExponent = 0.0f;
    f32 MaxInertia = 0.0f;
    f32 InverseSubstepDeltaSec = 0.0f;
    f32 AnchorCarry = 0.0f;
    bool AnchorCarryActive = false;
    u32 PenetrationCount = 0;
    u32 AngleClampCount = 0;
    f32 MaxAngularSpeedRadPerSec = 0.0f;
};

[[nodiscard]] bool SimStateFitsStep(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::span<const core::Mat4> ModelSpaceMatrices,
    std::span<const core::Mat4> SkinningMatrices,
    const SpringBoneRig& Rig,
    const SpringBoneSimState& Sim
) noexcept {
    const usize JointCount = Skeleton.Joints.size();
    return Rig.RigBuilt && !Rig.SimJoints.empty() && LocalPoses.size() == JointCount &&
        ModelSpaceMatrices.size() == JointCount && SkinningMatrices.size() == JointCount &&
        Sim.CurrentTails.size() == Rig.SimJoints.size() && Sim.PreviousTails.size() == Rig.SimJoints.size() &&
        Sim.PreviousJointHeads.size() == Rig.SimJoints.size() && Sim.PreviousRestTails.size() == Rig.SimJoints.size() &&
        Sim.ModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousAnchorPositions.size() == Rig.AnchorJoints.size() &&
        Sim.PreviousAnchorRotations.size() == Rig.AnchorJoints.size();
}

}  // namespace

void StepSpringBones(
    const asset::SkeletonAssetData& Skeleton,
    const SpringBoneTuningParams& Tuning,
    const SpringBoneStepInput& Input,
    std::span<const JointLocalTransform> LocalPoses,
    std::span<core::Mat4> ModelSpaceMatrices,
    std::span<core::Mat4> SkinningMatrices,
    const SpringBoneRig& Rig,
    SpringBoneSimState& Sim
) noexcept {
    if (!SimStateFitsStep(Skeleton, LocalPoses, ModelSpaceMatrices, SkinningMatrices, Rig, Sim)) {
        return;
    }
    const usize JointCount = Skeleton.Joints.size();
    const SpringStepTiming Timing = ComputeSpringStepTiming(Tuning, Input);
    if (Sim.SimInitialized && Timing.StepCount > 0u) {
        FollowEntityMotion(Tuning, Input, Timing.SimulatedSec, 1.0f / SafeEntityScale(Input), Sim);
    }
    const bool CommitState = Timing.StepCount > 0u;
    if (CommitState) {
        Sim.PreviousEntityWorldPosition = Input.EntityWorldPosition;
        Sim.PreviousEntityWorldRotation = Input.EntityWorldRotation;
    }
    for (usize Index = 0; Index < Rig.Colliders.size(); ++Index) {
        PoseModelCollider(Rig, Sim, Index, ModelSpaceMatrices[Rig.Colliders[Index].JointIndex]);
    }

    SpringBoneStepper Stepper(Rig, Sim, Tuning, Input, Timing, ModelSpaceMatrices);
    for (const SpringBoneRigNode& Node : Rig.Nodes) {
        const usize JIndex = Node.JointIndex;
        const i32 Parent = Skeleton.Joints[JIndex].ParentIndex;
        const core::Mat4 LocalMatrix = LocalPoses[JIndex].ToMatrix();
        const core::Mat4 RestMatrix = (IsValidJointIndex(Parent, JointCount))
            ? (ModelSpaceMatrices[static_cast<usize>(Parent)] * LocalMatrix)
            : LocalMatrix;
        core::Mat4 SolvedMatrix = RestMatrix;
        if (Node.SimJointIndex >= 0) {
            const auto SimIndex = static_cast<usize>(Node.SimJointIndex);
            SolvedMatrix = Stepper.SolveJoint(SimIndex, RestMatrix, LocalPoses);
            PoseDrivenColliders(Rig, Sim, ModelSpaceMatrices, Rig.SimJoints[SimIndex], JIndex, SolvedMatrix);
        }
        ModelSpaceMatrices[JIndex] = SolvedMatrix;
        SkinningMatrices[JIndex] = SolvedMatrix * Skeleton.Joints[JIndex].InverseBindMatrix;
    }

    if (CommitState) {
        std::ranges::copy(Sim.ModelColliders, Sim.PreviousModelColliders.begin());
        for (usize AnchorIndex = 0; AnchorIndex < Rig.AnchorJoints.size(); ++AnchorIndex) {
            const core::Mat4& AnchorMatrix = ModelSpaceMatrices[Rig.AnchorJoints[AnchorIndex]];
            Sim.PreviousAnchorPositions[AnchorIndex] = core::Vec3{AnchorMatrix[3]};
            Sim.PreviousAnchorRotations[AnchorIndex] = core::ExtractRotation(AnchorMatrix);
        }
        Sim.SimInitialized = true;
        Sim.LastPenetrations = Stepper.Penetrations();
        Sim.LastAngleClamps = Stepper.AngleClamps();
        Sim.LastMaxAngularSpeedRadPerSec = Stepper.MaxAngularSpeed();
    }
    Sim.LastSubsteps = Timing.StepCount;
}

}  // namespace plana::anim
