#include "plana/anim/SpringBoneSolver.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <numbers>
#include <optional>
#include <utility>

#include "SpringBoneGeometry.h"
#include "plana/core/Json.h"

namespace plana::anim {

namespace {

constexpr f32 MinContactParam = 0.1f;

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

// The unit vector at a right angle to Axis that leans toward the first direction not parallel to it.
[[nodiscard]] core::Vec3 PerpendicularToward(
    const core::Vec3& Axis,
    std::initializer_list<core::Vec3> Directions
) noexcept {
    constexpr f32 MinLengthSquared = 1.0e-10f;
    for (const core::Vec3& Direction : Directions) {
        const core::Vec3 Perpendicular = Direction - Axis * glm::dot(Direction, Axis);
        if (const f32 LengthSquared = glm::dot(Perpendicular, Perpendicular); LengthSquared > MinLengthSquared) {
            return Perpendicular / std::sqrt(LengthSquared);
        }
    }
    const core::Vec3 AcrossUp = glm::cross(Axis, core::Axis::Up);
    const bool AxisIsUp = glm::dot(AcrossUp, AcrossUp) <= MinLengthSquared;
    return glm::normalize(AxisIsUp ? glm::cross(Axis, core::Axis::Right) : AcrossUp);
}

bool ResolveColliderOnBoneSphere(
    const SpringBoneModelCollider& Collider,
    f32 JointHitRadius,
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& FallbackDirection,
    core::Vec3& InOutTail
) noexcept {
    const core::Vec3 Closest =
        Collider.IsCapsule ? ClosestPointOnSegment(InOutTail, Collider.PointA, Collider.PointB) : Collider.PointA;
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
        return false;
    }
    const core::Vec3 TailDirection = (InOutTail - JointPosition) / Length;
    const core::Vec3 Perpendicular = PerpendicularToward(Axis, {TailDirection, FallbackDirection});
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
    const core::Vec3 Perpendicular = PerpendicularToward(RestDirection, {TailDirection});
    InOutTail = JointPosition + (RestDirection * CosMaxAngle + Perpendicular * std::sin(MaxAngle)) * Length;
    return true;
}

}  // namespace

const core::TypeDescriptor& SpringBoneTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = SpringBoneTuningParams;
        using Wind = SpringBoneWindParams;
        core::TypeBuilder<Self> Builder("SpringBone secondary physics every character shares");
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
            .Field("ContactAngleScale", &Self::ContactAngleScale)
            .Describe("How many times its swing limit a joint may turn while a collider pushes it")
            .Range(1.0, 10.0)
            .Field("SideShareFraction", &Self::SideShareFraction)
            .Describe("Share of the swing difference to side neighbors a linked strand closes per reference-rate step")
            .Range(0.0, 1.0)
            .Field("BodyFollowFraction", &Self::BodyFollowFraction)
            .Describe("Share of a nearby body part's outward motion that the rest pose of a strand follows")
            .Range(0.0, 1.0)
            .Field("InertiaClampSpeedMps", &Self::InertiaClampSpeedMps)
            .Describe("Root motion faster than this is carried instead of turning into swing")
            .Range(0.0, 1.0e4)
            .Field("InertiaClampTurnRateDegPerSec", &Self::InertiaClampTurnRateDegPerSec)
            .Describe("Root turning faster than this is carried instead of turning into swing")
            .Range(0.0, 1.0e5)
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

[[nodiscard]] bool SimFitsRig(const SpringBoneRig& Rig, const SpringBoneSimState& Sim) noexcept {
    const usize JointCount = Rig.SimJoints.size();
    return Sim.CurrentTails.size() == JointCount && Sim.PreviousTails.size() == JointCount &&
        Sim.PreviousJointHeads.size() == JointCount && Sim.PreviousRestTails.size() == JointCount &&
        Sim.ModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousAnchorPositions.size() == Rig.AnchorJoints.size() &&
        Sim.PreviousAnchorRotations.size() == Rig.AnchorJoints.size() && Sim.OwnBodyShifts.size() == JointCount &&
        Sim.BodyFollowShifts.size() == JointCount && Sim.BodyFollowTurns.size() == JointCount;
}

}  // namespace

void PrepareSpringBoneSimulation(const SpringBoneRig& Rig, SpringBoneSimState& Sim) {
    if (SimFitsRig(Rig, Sim)) {
        return;
    }
    const usize JointCount = Rig.SimJoints.size();
    ResetSpringBoneSimulation(Sim);
    Sim.CurrentTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousJointHeads.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousRestTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.ModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PreviousModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PreviousAnchorPositions.assign(Rig.AnchorJoints.size(), core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousAnchorRotations.assign(Rig.AnchorJoints.size(), core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    Sim.OwnBodyShifts.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.BodyFollowShifts.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.BodyFollowTurns.assign(JointCount, core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
}

void ResetSpringBoneSimulation(SpringBoneSimState& Sim) noexcept {
    if (Sim.SimInitialized) {
        ++Sim.ResetCount;
    }
    Sim.SimInitialized = false;
    Sim.LastSubsteps = 0;
}

namespace {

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

void FollowEntityMotion(
    const SpringBoneTuningParams& Tuning,
    const SpringBoneStepInput& Input,
    f32 SimulatedSec,
    f32 InverseScale,
    SpringBoneSimState& Sim
) noexcept {
    const core::Quat EntityRotation = Input.EntityWorldRotation;
    const core::DVec3 RootDelta = Input.EntityWorldPosition.OffsetFrom(Sim.PreviousEntityWorldPosition);
    core::Vec3 WorldShift{-RootDelta};
    const f32 RootDistance = glm::length(WorldShift);
    const f32 MaxDistance = Tuning.InertiaClampSpeedMps * SimulatedSec;
    if (RootDistance > MaxDistance) {
        WorldShift *= MaxDistance / RootDistance;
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

struct SpringJointRest {
    core::Vec3 Head{0.0f};
    core::Vec3 Tail{0.0f};
    core::Vec3 Direction{0.0f};
    f32 Length = 0.0f;
    core::Vec3 PreviousHead{0.0f};
    core::Vec3 PreviousTail{0.0f};
};

struct SpringJointStepParams {
    core::Vec3 ForceStep{0.0f};
    f32 StiffnessStep = 0.0f;
    f32 InverseStepCount = 0.0f;
    f32 Retention = 0.0f;
    f32 HitRadius = 0.0f;
    bool HasAngleLimit = false;
    f32 PullStep = 0.0f;
    f32 MaxContactAngleRad = 0.0f;
    bool Linked = false;
    core::Vec3 SideSwing{0.0f};
    f32 SideStep = 0.0f;
};

struct AnchorCarryPath {
    bool Active = false;
    core::Vec3 PositionStart{0.0f};
    core::Vec3 PositionEnd{0.0f};
    core::Quat RotationStart{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat RotationEnd{1.0f, 0.0f, 0.0f, 0.0f};
};

struct SpringSubstep {
    bool LastStep = false;
    f32 Alpha = 0.0f;
    core::Vec3 Head{0.0f};
    core::Vec3 RestDirection{0.0f};
};

[[nodiscard]] core::Mat4 TurnMatrix(const core::Mat4& Matrix, const core::Quat& Turn) noexcept {
    core::Mat4 Turned = Matrix;
    Turned[0] = core::Vec4{Turn * core::Vec3{Matrix[0]}, 0.0f};
    Turned[1] = core::Vec4{Turn * core::Vec3{Matrix[1]}, 0.0f};
    Turned[2] = core::Vec4{Turn * core::Vec3{Matrix[2]}, 0.0f};
    return Turned;
}

[[nodiscard]] core::Mat4 SwingJointMatrix(
    const core::Mat4& RestMatrix,
    const SpringJointRest& Rest,
    const core::Vec3& Tail
) noexcept {
    const core::Vec3 SwingDirection = (Tail - Rest.Head) / Rest.Length;
    return TurnMatrix(RestMatrix, core::ShortestArcRotation(Rest.Direction, glm::normalize(SwingDirection)));
}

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
        ForceGain = SubstepDeltaSec * SubstepDeltaSec * RefHz * InverseScale;
        RetentionExponent = SubstepDeltaSec * RefHz;
        MaxInertia = std::max(0.0f, Tuning.MaxTailSpeedMps) * SubstepDeltaSec * InverseScale;
        InverseSubstepDeltaSec = (SubstepDeltaSec > 0.0f) ? (1.0f / SubstepDeltaSec) : 0.0f;
        AnchorCarry = 1.0f - std::clamp(Tuning.AnchorInertiaScale * Input.AnchorInertiaScale, 0.0f, 1.0f);
        AnchorCarryActive = WasInitialized && StepCount > 0u && AnchorCarry > 0.0f;
    }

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

    // Measures how far the body pushes every strand from its animated place. Reads the animated matrices of all
    // strands, so call it before the first joint is solved.
    void MeasureBodyShifts() noexcept {
        for (usize SimIndex = 0; SimIndex < Rig.SimJoints.size(); ++SimIndex) {
            const SpringBoneSimJoint& Joint = Rig.SimJoints[SimIndex];
            Sim.OwnBodyShifts[SimIndex] = BodyShift(Joint, AnimatedTail(Joint));
        }
    }

    // RestMatrix turned so that the strand's rest pose moves along with the body parts beside it. Reads the joint's
    // animated matrix, so call it before that is overwritten.
    [[nodiscard]] core::Mat4 FollowBody(usize SimIndex, const core::Mat4& RestMatrix) noexcept {
        const SpringBoneSimJoint& Joint = Rig.SimJoints[SimIndex];
        core::Vec3 ParentShift{0.0f};
        core::Quat ParentTurn{1.0f, 0.0f, 0.0f, 0.0f};
        if (Joint.ParentSimIndex >= 0) {
            ParentShift = Sim.BodyFollowShifts[static_cast<usize>(Joint.ParentSimIndex)];
            ParentTurn = Sim.BodyFollowTurns[static_cast<usize>(Joint.ParentSimIndex)];
        }
        const core::Mat4& Animated = ModelSpaceMatrices[Joint.JointIndex];
        const core::Vec3 Tail = AnimatedTail(Joint);
        const core::Vec3 Shift = SharedBodyShift(SimIndex);
        const core::Vec3 Bone = Tail - core::Vec3{Animated[3]};
        const core::Vec3 MovedBone = Bone + Shift - ParentShift;
        const f32 Lengths = glm::length(Bone) * glm::length(MovedBone);
        const bool CanTurn = std::isfinite(Lengths) && Lengths > MinBoneLength * MinBoneLength;
        const core::Quat Turn =
            CanTurn ? core::ShortestArcRotation(glm::normalize(Bone), glm::normalize(MovedBone)) : ParentTurn;
        Sim.BodyFollowShifts[SimIndex] = CanTurn ? Shift : ParentShift;
        Sim.BodyFollowTurns[SimIndex] = Turn;
        if (Turn == ParentTurn) {
            return RestMatrix;
        }
        // The parent already swung by ParentSwing, so only the part of the turn that it does not have is added.
        const core::Quat ParentSwing =
            core::ExtractRotation(RestMatrix) * glm::conjugate(core::ExtractRotation(Animated));
        const core::Quat Added = ParentSwing * glm::conjugate(ParentTurn) * Turn * glm::conjugate(ParentSwing);
        return TurnMatrix(RestMatrix, glm::normalize(Added));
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
    [[nodiscard]] core::Vec3 AnimatedTail(const SpringBoneSimJoint& Joint) const noexcept {
        const usize TailJoint =
            Joint.TailPathCount > 0u ? Rig.TailPaths[Joint.TailPathBegin + Joint.TailPathCount - 1u] : Joint.JointIndex;
        return TransformPoint(ModelSpaceMatrices[TailJoint], Joint.VirtualTailLocal);
    }

    // The mean with the linked neighbors, so a strand that a body part pushes takes the cloth beside it along. It comes
    // from the animated pose alone, so it adds no momentum.
    [[nodiscard]] core::Vec3 SharedBodyShift(usize SimIndex) const noexcept {
        const SpringBoneSimJoint& Joint = Rig.SimJoints[SimIndex];
        core::Vec3 Sum = Sim.OwnBodyShifts[SimIndex];
        for (u32 Side = 0; Side < Joint.SideCount; ++Side) {
            Sum += Sim.OwnBodyShifts[Rig.SideJoints[Joint.SideBegin + Side]];
        }
        return Sum / static_cast<f32>(Joint.SideCount + 1u);
    }

    // How far the body parts beside the tail push it outward from its animated place.
    [[nodiscard]] core::Vec3 BodyShift(const SpringBoneSimJoint& Joint, const core::Vec3& Tail) const noexcept {
        core::Vec3 Shift{0.0f};
        f32 TotalWeight = 0.0f;
        for (u32 Index = 0; Index < Joint.NearBodyCount; ++Index) {
            const SpringBoneNearBody& Body = Rig.NearBodies[Joint.NearBodyBegin + Index];
            const core::Mat4& BodyMatrix = ModelSpaceMatrices[Rig.Colliders[Body.ColliderIndex].JointIndex];
            const SpringBoneModelCollider& Collider = Sim.ModelColliders[Body.ColliderIndex];
            const core::Vec3 Outward = glm::normalize(core::Vec3{BodyMatrix * core::Vec4{Body.Outward, 0.0f}});
            const f32 Carried = glm::dot(TransformPoint(BodyMatrix, Body.BindTail) - Tail, Outward);
            const f32 Gap =
                glm::length(Tail - ClosestPointOnSegment(Tail, Collider.PointA, Collider.PointB)) - Collider.Radius;
            Shift += Outward * (std::max(0.0f, std::min(Carried, Body.BindGap - Gap)) * Body.Weight);
            TotalWeight += Body.Weight;
        }
        return Shift * (std::clamp(Tuning.BodyFollowFraction, 0.0f, 1.0f) / std::max(1.0f, TotalWeight));
    }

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
            ApplyTailConstraints(Joint, Params, Substep, Rest.Length, Next);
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
        Force -= core::Axis::Forward * Input.Headwind;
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
        Params.PullStep =
            Joint.PullTowardPose > 0.0f ? 1.0f - std::pow(1.0f - Joint.PullTowardPose, RetentionExponent) : 0.0f;
        Params.MaxContactAngleRad =
            std::min(Joint.MaxAngleRad * std::max(1.0f, Tuning.ContactAngleScale), std::numbers::pi_v<f32>);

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

    void ApplyTailConstraints(
        const SpringBoneSimJoint& Joint,
        const SpringJointStepParams& Params,
        const SpringSubstep& Substep,
        f32 Length,
        core::Vec3& Next
    ) noexcept {
        const auto LimitSwing = [&](f32 MaxAngleRad) {
            if (Params.HasAngleLimit && !Joint.Locked &&
                ClampSwingAngle(
                    Substep.Head,
                    Length,
                    Substep.RestDirection,
                    MaxAngleRad,
                    std::cos(MaxAngleRad),
                    Next
                )) {
                ++AngleClampCount;
            }
        };
        LimitSwing(Joint.MaxAngleRad);
        if (Joint.ColliderRefCount > 0u) {
            ResolveColliders(Joint, Params, Substep, Length, Next);
            LimitSwing(Params.MaxContactAngleRad);
        }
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
                if (Joint.ParentSimIndex < 0) {
                    ShrinkBesideHead(StepHitRadius, Substep.Head, Next, StepCollider);
                }
                if (PushOutOfCollider(StepCollider, StepHitRadius, Substep, Length, Next)) {
                    ++PenetrationCount;
                }
            }
        }
    }

    // Nothing moves the top of a strand out of a collider. Trying to free the part beside it would throw the bone up,
    // so the collider shrinks there, the more the deeper the top is.
    static void ShrinkBesideHead(
        f32 HitRadius,
        const core::Vec3& Head,
        const core::Vec3& Tail,
        SpringBoneModelCollider& InOutCollider
    ) noexcept {
        const core::Vec3 Closest = ClosestPointOnSegment(Head, InOutCollider.PointA, InOutCollider.PointB);
        const f32 HeadGap = glm::length(Head - Closest) - InOutCollider.Radius - HitRadius;
        if (HeadGap < 0.0f) {
            constexpr f32 FadePerDepth = 2.0f;
            const f32 Param = ClosestParamToSegment(Head, Tail, InOutCollider.PointA, InOutCollider.PointB);
            InOutCollider.Radius = std::max(0.0f, InOutCollider.Radius + HeadGap * (1.0f - Param) * FadePerDepth);
        }
    }

    [[nodiscard]] static bool PushOutOfCollider(
        const SpringBoneModelCollider& Collider,
        f32 HitRadius,
        const SpringSubstep& Substep,
        f32 Length,
        core::Vec3& Next
    ) noexcept {
        const core::Vec3& Head = Substep.Head;
        const f32 Param = ClosestParamToSegment(Head, Next, Collider.PointA, Collider.PointB);
        const f32 ProbeLength = Length * Param;
        core::Vec3 Probe = Head + (Next - Head) * Param;
        if (Param > MinContactParam && ProbeLength > MinBoneLength &&
            ResolveColliderOnBoneSphere(Collider, HitRadius, Head, ProbeLength, Substep.RestDirection, Probe)) {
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
    const usize JointCount = Skeleton.Joints.size();
    const bool PoseFitsSkeleton = LocalPoses.size() == JointCount && ModelSpaceMatrices.size() == JointCount &&
        SkinningMatrices.size() == JointCount;
    if (!Rig.RigBuilt || Rig.SimJoints.empty() || !PoseFitsSkeleton || !SimFitsRig(Rig, Sim)) {
        return;
    }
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
    Stepper.MeasureBodyShifts();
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
            SolvedMatrix = Stepper.SolveJoint(SimIndex, Stepper.FollowBody(SimIndex, RestMatrix), LocalPoses);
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
