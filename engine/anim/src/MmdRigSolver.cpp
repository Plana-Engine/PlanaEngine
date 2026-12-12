#include "plana/anim/MmdRigSolver.h"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <span>

#include "plana/anim/ClipChannels.h"
#include "plana/core/Assert.h"

namespace plana::anim {

namespace {

constexpr core::Vec3 AxisX{1.0f, 0.0f, 0.0f};
constexpr core::Vec3 AxisY{0.0f, 1.0f, 0.0f};
constexpr core::Vec3 AxisZ{0.0f, 0.0f, 1.0f};
constexpr f32 IkConvergedM = 1e-5f;

// Euler XYZ (R = Rx(a) * Ry(b) * Rz(c)) of a rotation, and back.
[[nodiscard]] core::Vec3 ToEulerXyz(const core::Quat& Rotation) noexcept {
    const glm::mat3 M = glm::mat3_cast(Rotation);
    const f32 SinB = std::clamp(M[2][0], -1.0f, 1.0f);
    const f32 B = std::asin(SinB);
    if (std::abs(SinB) > 0.9999f) {
        return {std::atan2(M[1][2], M[1][1]), B, 0.0f};
    }
    return {std::atan2(-M[2][1], M[2][2]), B, std::atan2(-M[1][0], M[0][0])};
}

[[nodiscard]] core::Quat FromEulerXyz(const core::Vec3& Angles) noexcept {
    return glm::angleAxis(Angles.x, AxisX) * glm::angleAxis(Angles.y, AxisY) * glm::angleAxis(Angles.z, AxisZ);
}

// Slerp from identity by Ratio (negative ratios turn the other way).
[[nodiscard]] core::Quat ScaleRotation(const core::Quat& Rotation, f32 Ratio) noexcept {
    const core::Quat Source = (Ratio < 0.0f) ? glm::conjugate(Rotation) : Rotation;
    return glm::normalize(glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, Source, std::abs(Ratio)));
}

// The hinge axis of a link whose limit leaves exactly one Euler axis free (a knee); -1 otherwise.
[[nodiscard]] i32 HingeAxis(const asset::MmdIkLinkDescription& Link) noexcept {
    if (!Link.HasLimit) {
        return -1;
    }
    i32 Free = -1;
    for (glm::length_t Axis = 0; Axis < 3; ++Axis) {
        const bool Locked = Link.LimitMin[Axis] == 0.0f && Link.LimitMax[Axis] == 0.0f;
        if (!Locked) {
            if (Free >= 0) {
                return -1;
            }
            Free = static_cast<i32>(Axis);
        }
    }
    return Free;
}

class PoseEvaluator {
public:
    PoseEvaluator(
        const asset::SkeletonAssetData& InSkeleton,
        std::span<JointLocalTransform> InPoses,
        MmdSolveScratch& InScratch
    )
        : Skeleton(InSkeleton)
        , Poses(InPoses)
        , Scratch(InScratch) {
        Scratch.Model.resize(Poses.size());
        Scratch.ModelValid.assign(Poses.size(), 0u);
    }

    void Invalidate() noexcept {
        std::ranges::fill(Scratch.ModelValid, u8{0});
    }

    [[nodiscard]] const core::Mat4& Model(u32 Joint) {
        if (Scratch.ModelValid[Joint] != 0u) {
            return Scratch.Model[Joint];
        }
        // Walk up to the first valid ancestor (or the root), then compose downwards.
        Path.clear();
        i32 Cursor = static_cast<i32>(Joint);
        while (Cursor >= 0 && Scratch.ModelValid[static_cast<usize>(Cursor)] == 0u && Path.size() <= Poses.size()) {
            Path.push_back(static_cast<u32>(Cursor));
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        core::Mat4 Parent = (Cursor >= 0) ? Scratch.Model[static_cast<usize>(Cursor)] : core::Mat4{1.0f};
        for (const u32 Step : std::views::reverse(Path)) {
            Parent = Parent * Poses[Step].ToMatrix();
            Scratch.Model[Step] = Parent;
            Scratch.ModelValid[Step] = 1u;
        }
        return Scratch.Model[Joint];
    }

    [[nodiscard]] core::Vec3 Position(u32 Joint) {
        return {Model(Joint)[3]};
    }

private:
    const asset::SkeletonAssetData& Skeleton;
    std::span<JointLocalTransform> Poses;
    MmdSolveScratch& Scratch;
    std::vector<u32> Path;
};

void ApplyAppend(
    const asset::SkeletonAssetData& Skeleton,
    const asset::MmdAppendDescription& Append,
    std::span<JointLocalTransform> Poses,
    MmdSolveScratch& Scratch
) {
    const u32 Source = Append.Source;
    const bool SourceAppends = Scratch.AppendOf[Source] >= 0 && !Append.Local;
    if (Append.Rotation) {
        const core::Quat SourceRotation = SourceAppends ? Scratch.AppendRotation[Source] : Scratch.BaseRotation[Source];
        const core::Quat Added = ScaleRotation(SourceRotation, Append.Ratio);
        Scratch.AppendRotation[Append.Joint] = Added;
        Poses[Append.Joint].Rotation = glm::normalize(Poses[Append.Joint].Rotation * Added);
    }
    if (Append.Translation) {
        const core::Vec3 SourceMove = SourceAppends
            ? Scratch.AppendTranslation[Source]
            : (Poses[Source].Translation - Skeleton.Joints[Source].BindTranslation);
        const core::Vec3 Added = SourceMove * Append.Ratio;
        Scratch.AppendTranslation[Append.Joint] = Added;
        Poses[Append.Joint].Translation += Added;
    }
}

[[nodiscard]] f32 SolveIkChain(
    const asset::MmdIkChainDescription& Chain,
    std::span<JointLocalTransform> Poses,
    MmdSolveScratch& Scratch,
    PoseEvaluator& Evaluator
) {
    const core::Vec3 Goal = Evaluator.Position(Chain.IkJoint);
    for (const asset::MmdIkLinkDescription& Link : Chain.Links) {
        Scratch.PlaneAngle[Link.Joint] = 0.0f;
        if (HingeAxis(Link) >= 0) {
            Poses[Link.Joint].Rotation = Scratch.BaseRotation[Link.Joint];
        }
    }
    Evaluator.Invalidate();

    for (u32 Iteration = 0; Iteration < Chain.LoopCount; ++Iteration) {
        for (const asset::MmdIkLinkDescription& Link : Chain.Links) {
            if (Link.Joint == Chain.EffectorJoint) {
                continue;
            }
            const core::Mat4 Inverse = glm::inverse(Evaluator.Model(Link.Joint));
            const core::Vec3 ToEffector =
                core::Vec3(Inverse * core::Vec4(Evaluator.Position(Chain.EffectorJoint), 1.0f));
            const core::Vec3 ToGoal = core::Vec3(Inverse * core::Vec4(Goal, 1.0f));
            if (glm::dot(ToEffector, ToEffector) < 1e-12f || glm::dot(ToGoal, ToGoal) < 1e-12f) {
                continue;
            }
            const core::Vec3 Effector = glm::normalize(ToEffector);
            const core::Vec3 Target = glm::normalize(ToGoal);
            const f32 Angle =
                std::min(std::acos(std::clamp(glm::dot(Effector, Target), -1.0f, 1.0f)), Chain.LimitAngle);
            if (Angle < 1e-7f) {
                continue;
            }

            if (const i32 Hinge = HingeAxis(Link); Hinge >= 0) {
                const auto AxisIndex = static_cast<glm::length_t>(Hinge);
                core::Vec3 Axis{0.0f, 0.0f, 0.0f};
                Axis[AxisIndex] = 1.0f;
                // Turn whichever way brings the effector closer to the goal.
                const f32 Forward = glm::dot(glm::angleAxis(Angle, Axis) * Effector, Target);
                const f32 Backward = glm::dot(glm::angleAxis(-Angle, Axis) * Effector, Target);
                f32 NewAngle = Scratch.PlaneAngle[Link.Joint] + ((Forward > Backward) ? Angle : -Angle);
                const f32 Low = Link.LimitMin[AxisIndex];
                const f32 High = Link.LimitMax[AxisIndex];
                if (Iteration == 0u && (NewAngle < Low || NewAngle > High)) {
                    // First step outside the hinge range: bend the allowed way instead (a straight knee).
                    if (-NewAngle >= Low && -NewAngle <= High) {
                        NewAngle = -NewAngle;
                    } else {
                        const f32 Mid = 0.5f * (Low + High);
                        if (std::abs(Mid - NewAngle) > std::abs(Mid + NewAngle)) {
                            NewAngle = -NewAngle;
                        }
                    }
                }
                NewAngle = std::clamp(NewAngle, Low, High);
                Scratch.PlaneAngle[Link.Joint] = NewAngle;
                Poses[Link.Joint].Rotation =
                    glm::normalize(Scratch.BaseRotation[Link.Joint] * glm::angleAxis(NewAngle, Axis));
            } else {
                const core::Vec3 Cross = glm::cross(Effector, Target);
                if (glm::dot(Cross, Cross) < 1e-14f) {
                    continue;
                }
                core::Quat Rotation = Poses[Link.Joint].Rotation * glm::angleAxis(Angle, glm::normalize(Cross));
                if (Link.HasLimit) {
                    Rotation = FromEulerXyz(glm::clamp(ToEulerXyz(Rotation), Link.LimitMin, Link.LimitMax));
                }
                Poses[Link.Joint].Rotation = glm::normalize(Rotation);
            }
            Evaluator.Invalidate();
        }
        if (glm::distance(Evaluator.Position(Chain.EffectorJoint), Goal) < IkConvergedM) {
            break;
        }
    }
    // Links keep their solved rotation as the base later append bones read.
    for (const asset::MmdIkLinkDescription& Link : Chain.Links) {
        Scratch.BaseRotation[Link.Joint] = Poses[Link.Joint].Rotation;
    }
    return glm::distance(Evaluator.Position(Chain.EffectorJoint), Goal);
}

}  // namespace

void SolveMmdRig(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const u8> IkEnabled,
    std::span<JointLocalTransform> Poses,
    MmdSolveScratch& Scratch,
    MmdSolveStats* OutStats
) {
    MmdSolveStats Stats{};
    const asset::MmdRigData& Rig = Skeleton.MmdRig;
    const usize JointCount = Skeleton.Joints.size();
    if (Rig.IsEmpty() || Poses.size() != JointCount) {
        if (OutStats != nullptr) {
            *OutStats = Stats;
        }
        return;
    }

    PLANA_ASSERT(
        IkEnabled.size() == Rig.IkChains.size(),
        "SolveMmdRig needs one IK on / off entry per chain ({} given for {} chains)",
        IkEnabled.size(),
        Rig.IkChains.size()
    );
    Scratch.BaseRotation.resize(JointCount);
    Scratch.AppendRotation.assign(JointCount, core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    Scratch.AppendTranslation.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Scratch.AppendOf.assign(JointCount, -1);
    Scratch.ChainOf.assign(JointCount, -1);
    Scratch.PlaneAngle.assign(JointCount, 0.0f);
    for (usize Joint = 0; Joint < JointCount; ++Joint) {
        Scratch.BaseRotation[Joint] = Poses[Joint].Rotation;
    }
    for (usize Index = 0; Index < Rig.Appends.size(); ++Index) {
        Scratch.AppendOf[Rig.Appends[Index].Joint] = static_cast<i32>(Index);
    }
    for (usize Index = 0; Index < Rig.IkChains.size(); ++Index) {
        Scratch.ChainOf[Rig.IkChains[Index].IkJoint] = static_cast<i32>(Index);
    }

    PoseEvaluator Evaluator(Skeleton, Poses, Scratch);
    for (const u32 Joint : Rig.EvaluationOrder) {
        if (const i32 AppendIndex = Scratch.AppendOf[Joint]; AppendIndex >= 0) {
            ApplyAppend(Skeleton, Rig.Appends[static_cast<usize>(AppendIndex)], Poses, Scratch);
            Evaluator.Invalidate();
            ++Stats.AppendsApplied;
        }
        if (const i32 ChainIndex = Scratch.ChainOf[Joint]; ChainIndex >= 0) {
            const auto ChainU = static_cast<usize>(ChainIndex);
            if (IkEnabled[ChainU] == 0u) {
                ++Stats.IkChainsDisabled;
                continue;
            }
            const f32 Error = SolveIkChain(Rig.IkChains[ChainU], Poses, Scratch, Evaluator);
            Stats.MaxIkErrorM = std::max(Stats.MaxIkErrorM, Error);
            ++Stats.IkChainsSolved;
        }
    }
    if (OutStats != nullptr) {
        *OutStats = Stats;
    }
}

void SampleMmdIkEnabled(
    const asset::MmdRigData& Rig,
    const asset::AnimationAssetData& Clip,
    f32 Time,
    std::vector<u8>& OutEnabled
) {
    OutEnabled.assign(Rig.IkChains.size(), 1u);
    for (const asset::AnimationChannelBinaryDescription& Channel : Clip.Channels) {
        if (Channel.TargetProperty != asset::AnimationTargetProperty::IkEnabled || Channel.SampleCount == 0u ||
            Channel.ValueArity != 1u ||
            static_cast<u64>(Channel.FirstTimeIndex) + Channel.SampleCount > Clip.KeyframeTimes.size() ||
            static_cast<u64>(Channel.FirstValueIndex) + Channel.SampleCount > Clip.KeyframeValues.size()) {
            continue;
        }
        // Step sampling (on / off never blends).
        const std::span<const f32> Times(Clip.KeyframeTimes.data() + Channel.FirstTimeIndex, Channel.SampleCount);
        const u32 Key = FindClipKeySegment(Times, Time, asset::AnimationInterpolation::Step).Frame0;
        const bool On = Clip.KeyframeValues[Channel.FirstValueIndex + Key] >= 0.5f;
        for (usize Index = 0; Index < Rig.IkChains.size(); ++Index) {
            if (Rig.IkChains[Index].IkJoint == Channel.TargetJointIndex) {
                OutEnabled[Index] = On ? 1u : 0u;
            }
        }
    }
}

}  // namespace plana::anim
