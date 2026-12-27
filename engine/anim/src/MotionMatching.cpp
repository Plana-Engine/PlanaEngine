#include "plana/anim/MotionMatching.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include "plana/anim/Inertialization.h"
#include "plana/anim/TwoBoneIk.h"

namespace plana::anim {

namespace {

core::Vec3 MatrixPosition(const core::Mat4& Matrix) noexcept {
    return core::Vec3{Matrix[3]};
}

core::Vec3 ToRootFrame(const MotionRoot& Root, const core::Vec3& ModelVector) noexcept {
    const f32 Cos = std::cos(-Root.YawRad);
    const f32 Sin = std::sin(-Root.YawRad);
    return core::Vec3{
        Cos * ModelVector.x + Sin * ModelVector.z,
        ModelVector.y,
        -Sin * ModelVector.x + Cos * ModelVector.z,
    };
}

std::vector<MotionRoot> SmoothRoots(const std::vector<MotionRoot>& Roots, f32 SampleRateHz) {
    constexpr f32 PositionSigmaSec = 0.2f;
    constexpr f32 YawSigmaSec = 0.25f;
    const usize Count = Roots.size();
    if (Count < 3) {
        return Roots;
    }
    std::vector<f32> Yaws(Count);
    Yaws[0] = Roots[0].YawRad;
    for (usize Sample = 1; Sample < Count; ++Sample) {
        Yaws[Sample] = Yaws[Sample - 1] + core::WrapSignedRad(Roots[Sample].YawRad - Roots[Sample - 1].YawRad);
    }
    auto Kernel = [&](f32 SigmaSec) {
        const f32 SigmaSamples = std::max(0.5f, SigmaSec * SampleRateHz);
        const auto Radius = static_cast<i64>(std::ceil(SigmaSamples * 3.0f));
        std::vector<f32> Weights(static_cast<usize>(2 * Radius + 1));
        f32 Sum = 0.0f;
        for (i64 Offset = -Radius; Offset <= Radius; ++Offset) {
            const f32 Ratio = static_cast<f32>(Offset) / SigmaSamples;
            Weights[static_cast<usize>(Offset + Radius)] = std::exp(-0.5f * Ratio * Ratio);
            Sum += Weights[static_cast<usize>(Offset + Radius)];
        }
        for (f32& Weight : Weights) {
            Weight /= Sum;
        }
        return Weights;
    };
    const std::vector<f32> PositionKernel = Kernel(PositionSigmaSec);
    const std::vector<f32> YawKernel = Kernel(YawSigmaSec);
    // Past an end the movement goes on as it was, so that a cut clip keeps its speed there.
    const i64 Last = static_cast<i64>(Count) - 1;
    auto At = [&](i64 Index, const auto& ValueAt) {
        const i64 Inside = std::clamp<i64>(Index, 0, Last);
        const i64 Mirrored = std::clamp<i64>(2 * Inside - Index, 0, Last);
        return ValueAt(Inside) * 2.0f - ValueAt(Mirrored);
    };
    const auto PositionAt = [&](i64 Index) {
        return Roots[static_cast<usize>(Index)].PositionM;
    };
    const auto YawAt = [&](i64 Index) {
        return Yaws[static_cast<usize>(Index)];
    };
    std::vector<MotionRoot> Smoothed(Count);
    for (usize Sample = 0; Sample < Count; ++Sample) {
        const auto Center = static_cast<i64>(Sample);
        const i64 PositionRadius = static_cast<i64>(PositionKernel.size() / 2);
        core::Vec3 Position{0.0f, 0.0f, 0.0f};
        for (i64 Offset = -PositionRadius; Offset <= PositionRadius; ++Offset) {
            Position += At(Center + Offset, PositionAt) * PositionKernel[static_cast<usize>(Offset + PositionRadius)];
        }
        const i64 YawRadius = static_cast<i64>(YawKernel.size() / 2);
        f32 Yaw = 0.0f;
        for (i64 Offset = -YawRadius; Offset <= YawRadius; ++Offset) {
            Yaw += At(Center + Offset, YawAt) * YawKernel[static_cast<usize>(Offset + YawRadius)];
        }
        Smoothed[Sample] = MotionRoot{.PositionM = core::Vec3{Position.x, 0.0f, Position.z}, .YawRad = Yaw};
    }
    return Smoothed;
}

struct SampledClip {
    std::vector<core::Vec3> Hips;
    std::vector<core::Vec3> LeftFoot;
    std::vector<core::Vec3> RightFoot;
    std::vector<MotionRoot> Roots;
};

// The yaw square to the line between the shoulders. It leans less toward the move than the chest bone does.
f32 ShouldersYaw(const std::vector<core::Mat4>& Model, const MotionFeatureJoints& Joints) {
    const core::Vec3 ToRight = MatrixPosition(Model[static_cast<usize>(Joints.RightUpperArm)]) -
        MatrixPosition(Model[static_cast<usize>(Joints.LeftUpperArm)]);
    return core::YawRadOf(glm::cross(core::Axis::Up, ToRight));
}

SampledClip SampleClipTrack(
    const asset::SkeletonAssetData& Skeleton,
    const MotionFeatureJoints& Joints,
    u32 SourceIndex,
    f32 DurationSec,
    const MotionClipSampler& Sampler,
    f32 SampleRateHz,
    const core::Quat& HipsBind,
    bool Aims
) {
    SampledClip Track;
    const usize SampleCount = static_cast<usize>(std::floor(DurationSec * SampleRateHz)) + 1;
    std::vector<JointLocalTransform> Pose;
    std::vector<core::Mat4> Model;
    for (usize Sample = 0; Sample < SampleCount; ++Sample) {
        const f32 TimeSec = std::min(DurationSec, static_cast<f32>(Sample) / SampleRateHz);
        Sampler(SourceIndex, TimeSec, Pose);
        if (Pose.size() != Skeleton.Joints.size()) {
            return SampledClip{};
        }
        ComputeModelMatrices(Skeleton, Pose, Model);
        Track.Hips.push_back(MatrixPosition(Model[static_cast<usize>(Joints.Hips)]));
        Track.LeftFoot.push_back(MatrixPosition(Model[static_cast<usize>(Joints.LeftFoot)]));
        Track.RightFoot.push_back(MatrixPosition(Model[static_cast<usize>(Joints.RightFoot)]));
        MotionRoot Root = ComputeMotionRoot(Model[static_cast<usize>(Joints.Hips)], HipsBind);
        if (Aims) {
            Root.YawRad = ShouldersYaw(Model, Joints);
        }
        Track.Roots.push_back(Root);
    }
    Track.Roots = SmoothRoots(Track.Roots, SampleRateHz);
    return Track;
}

SampledClip ResampleTrack(const SampledClip& Source, f32 TimeScale) {
    const usize SourceCount = Source.Hips.size();
    if (SourceCount < 2 || TimeScale == 1.0f) {
        return Source;
    }
    SampledClip Track;
    const usize Count = static_cast<usize>(std::floor(static_cast<f32>(SourceCount - 1) / TimeScale)) + 1;
    for (usize Sample = 0; Sample < Count; ++Sample) {
        const f32 At = std::min(static_cast<f32>(SourceCount - 1), static_cast<f32>(Sample) * TimeScale);
        const usize Low = std::min(SourceCount - 2, static_cast<usize>(At));
        const f32 Alpha = At - static_cast<f32>(Low);
        auto Mix = [&](const std::vector<core::Vec3>& Positions) -> core::Vec3 {
            return glm::mix(Positions[Low], Positions[Low + 1], Alpha);
        };
        Track.Hips.push_back(Mix(Source.Hips));
        Track.LeftFoot.push_back(Mix(Source.LeftFoot));
        Track.RightFoot.push_back(Mix(Source.RightFoot));
        const MotionRoot& A = Source.Roots[Low];
        const MotionRoot& B = Source.Roots[Low + 1];
        f32 Turn = B.YawRad - A.YawRad;
        Turn -= 2.0f * std::numbers::pi_v<f32> * std::round(Turn / (2.0f * std::numbers::pi_v<f32>));
        Track.Roots.push_back(
            MotionRoot{.PositionM = glm::mix(A.PositionM, B.PositionM, Alpha), .YawRad = A.YawRad + Turn * Alpha}
        );
    }
    return Track;
}

std::vector<u8> LabelStanding(const std::vector<core::Vec3>& Foot, f32 SampleRateHz) {
    constexpr f32 ClearanceM = 0.05f;
    constexpr f32 MaxSpeedMps = 0.6f;
    f32 LowestM = std::numeric_limits<f32>::infinity();
    for (const core::Vec3& Position : Foot) {
        LowestM = std::min(LowestM, Position.y);
    }
    std::vector<u8> Standing(Foot.size(), 0);
    for (usize Sample = 0; Sample < Foot.size(); ++Sample) {
        const usize Before = Sample > 0 ? Sample - 1 : Sample;
        const usize After = std::min(Sample + 1, Foot.size() - 1);
        const core::Vec3 Moved = Foot[After] - Foot[Before];
        const f32 ElapsedSec = static_cast<f32>(std::max<usize>(After - Before, 1)) / SampleRateHz;
        const f32 SpeedMps = std::hypot(Moved.x, Moved.z) / ElapsedSec;
        Standing[Sample] = Foot[Sample].y <= LowestM + ClearanceM && SpeedMps <= MaxSpeedMps ? 1 : 0;
    }
    return Standing;
}

std::vector<u8> LabelRunning(const SampledClip& Track, f32 SampleRateHz) {
    const usize Count = Track.Hips.size();
    std::vector<u8> Running(Count, 0);
    if (Count == 0) {
        return Running;
    }
    auto Lowest = [](const std::vector<core::Vec3>& Positions) {
        f32 Value = std::numeric_limits<f32>::infinity();
        for (const core::Vec3& Position : Positions) {
            Value = std::min(Value, Position.y);
        }
        return Value;
    };
    constexpr f32 ClearanceM = 0.05f;
    const f32 LeftPlanted = Lowest(Track.LeftFoot) + ClearanceM;
    const f32 RightPlanted = Lowest(Track.RightFoot) + ClearanceM;
    std::vector<u8> Flight(Count, 0);
    for (usize Sample = 0; Sample < Count; ++Sample) {
        Flight[Sample] = (Track.LeftFoot[Sample].y > LeftPlanted && Track.RightFoot[Sample].y > RightPlanted) ? 1 : 0;
    }
    const auto Window = static_cast<usize>(std::lround(0.25f * SampleRateHz));
    for (usize Sample = 0; Sample < Count; ++Sample) {
        const usize Begin = Sample > Window ? Sample - Window : 0;
        const usize End = std::min(Count, Sample + Window + 1);
        Running[Sample] = std::any_of(
                              Flight.begin() + static_cast<std::ptrdiff_t>(Begin),
                              Flight.begin() + static_cast<std::ptrdiff_t>(End),
                              [](u8 Value) {
                                  return Value != 0;
                              }
                          )
            ? 1
            : 0;
    }
    return Running;
}

void WriteRawFeatures(const SampledClip& Track, usize Sample, f32 SampleRateHz, f32 StrideScale, f32* Out) noexcept {
    const MotionRoot& Root = Track.Roots[Sample];
    const usize Next = std::min(Sample + 1, Track.Hips.size() - 1);
    const usize Previous = (Next == Sample && Sample > 0) ? Sample - 1 : Sample;
    const f32 InverseStep = SampleRateHz / static_cast<f32>(std::max<usize>(1, Next - Previous));
    auto Velocity = [&](const std::vector<core::Vec3>& Positions) {
        const core::Vec3 Value = ToRootFrame(Root, (Positions[Next] - Positions[Previous]) * InverseStep);
        return core::Vec3{Value.x * StrideScale, Value.y, Value.z * StrideScale};
    };
    const core::Vec3 Left = ToRootFrame(Root, Track.LeftFoot[Sample] - Root.PositionM);
    const core::Vec3 Right = ToRootFrame(Root, Track.RightFoot[Sample] - Root.PositionM);
    const core::Vec3 LeftVelocity = Velocity(Track.LeftFoot);
    const core::Vec3 RightVelocity = Velocity(Track.RightFoot);
    const core::Vec3 HipsVelocity = Velocity(Track.Hips);
    const std::array<f32, MotionFeatureTrajectoryPositionOffset> Values{
        Left.x,
        Left.y,
        Left.z,
        Right.x,
        Right.y,
        Right.z,
        LeftVelocity.x,
        LeftVelocity.y,
        LeftVelocity.z,
        RightVelocity.x,
        RightVelocity.y,
        RightVelocity.z,
        HipsVelocity.x,
        HipsVelocity.y,
        HipsVelocity.z,
    };
    std::ranges::copy(Values, Out);
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const usize Future = std::min(
            Track.Roots.size() - 1,
            Sample + static_cast<usize>(std::lround(MotionTrajectoryTimesSec[Point] * SampleRateHz))
        );
        const core::Vec3 Offset = ToRootFrame(Root, Track.Roots[Future].PositionM - Root.PositionM);
        const f32 RelativeYaw = Track.Roots[Future].YawRad - Root.YawRad;
        Out[MotionFeatureTrajectoryPositionOffset + Point * 2 + 0] = Offset.x * StrideScale;
        Out[MotionFeatureTrajectoryPositionOffset + Point * 2 + 1] = Offset.z * StrideScale;
        const core::Vec2 Direction = core::YawForwardXz(RelativeYaw);
        Out[MotionFeatureTrajectoryDirectionOffset + Point * 2 + 0] = Direction.x;
        Out[MotionFeatureTrajectoryDirectionOffset + Point * 2 + 1] = Direction.y;
    }
    for (usize Point = 0; Point < MotionTrajectoryPastTimesSec.size(); ++Point) {
        const auto Back = static_cast<usize>(std::lround(MotionTrajectoryPastTimesSec[Point] * SampleRateHz));
        const usize Past = Sample > Back ? Sample - Back : 0;
        const core::Vec3 Offset = ToRootFrame(Root, Track.Roots[Past].PositionM - Root.PositionM);
        const f32 RelativeYaw = Track.Roots[Past].YawRad - Root.YawRad;
        Out[MotionFeaturePastPositionOffset + Point * 2 + 0] = Offset.x * StrideScale;
        Out[MotionFeaturePastPositionOffset + Point * 2 + 1] = Offset.z * StrideScale;
        const core::Vec2 Direction = core::YawForwardXz(RelativeYaw);
        Out[MotionFeaturePastDirectionOffset + Point * 2 + 0] = Direction.x;
        Out[MotionFeaturePastDirectionOffset + Point * 2 + 1] = Direction.y;
    }
}

void NormalizeFeatures(MotionDatabase& Database, const MotionFeatureWeights& Weights, std::span<const u8> AimClips) {
    const usize RowCount = Database.Frames.size();
    std::vector<usize> MeasuredRows;
    for (usize Row = 0; Row < RowCount; ++Row) {
        const u32 Source = Database.Clips[Database.Frames[Row].ClipIndex].SourceIndex;
        if (AimClips.empty() || AimClips[Source] == 0) {
            MeasuredRows.push_back(Row);
        }
    }
    const f64 MeasuredCount = static_cast<f64>(std::max<usize>(1, MeasuredRows.size()));
    std::array<f64, MotionFeatureCount> Mean{};
    for (const usize Row : MeasuredRows) {
        for (usize Column = 0; Column < MotionFeatureCount; ++Column) {
            Mean[Column] += Database.Features[Row * MotionFeatureCount + Column];
        }
    }
    for (f64& Value : Mean) {
        Value /= MeasuredCount;
    }
    std::array<f64, MotionFeatureCount> Variance{};
    for (const usize Row : MeasuredRows) {
        for (usize Column = 0; Column < MotionFeatureCount; ++Column) {
            const f64 Delta = Database.Features[Row * MotionFeatureCount + Column] - Mean[Column];
            Variance[Column] += Delta * Delta;
        }
    }
    struct Group {
        usize Begin;
        usize End;
        f32 Weight;
    };
    const std::array<Group, 7> Groups{
        Group{
            .Begin = MotionFeatureFootPositionOffset,
            .End = MotionFeatureFootVelocityOffset,
            .Weight = Weights.FootPositionWeight
        },
        Group{
            .Begin = MotionFeatureFootVelocityOffset,
            .End = MotionFeatureHipsVelocityOffset,
            .Weight = Weights.FootVelocityWeight
        },
        Group{
            .Begin = MotionFeatureHipsVelocityOffset,
            .End = MotionFeatureTrajectoryPositionOffset,
            .Weight = Weights.HipsVelocityWeight
        },
        Group{
            .Begin = MotionFeatureTrajectoryPositionOffset,
            .End = MotionFeatureTrajectoryDirectionOffset,
            .Weight = Weights.TrajectoryPositionWeight
        },
        Group{
            .Begin = MotionFeatureTrajectoryDirectionOffset,
            .End = MotionFeaturePastPositionOffset,
            .Weight = Weights.TrajectoryDirectionWeight
        },
        Group{
            .Begin = MotionFeaturePastPositionOffset,
            .End = MotionFeaturePastDirectionOffset,
            .Weight = Weights.PastTrajectoryWeight
        },
        Group{
            .Begin = MotionFeaturePastDirectionOffset,
            .End = MotionFeatureCount,
            .Weight = Weights.PastTrajectoryWeight
        },
    };
    for (const Group& Range : Groups) {
        f64 Deviation = 0.0;
        for (usize Column = Range.Begin; Column < Range.End; ++Column) {
            Deviation += std::sqrt(Variance[Column] / MeasuredCount);
        }
        Deviation /= static_cast<f64>(Range.End - Range.Begin);
        const f32 Scale = static_cast<f32>(std::max(Deviation, 1e-4)) / std::max(Range.Weight, 1e-4f);
        for (usize Column = Range.Begin; Column < Range.End; ++Column) {
            Database.Offset[Column] = static_cast<f32>(Mean[Column]);
            Database.Scale[Column] = Scale;
        }
    }
    for (usize Row = 0; Row < RowCount; ++Row) {
        for (usize Column = 0; Column < MotionFeatureCount; ++Column) {
            f32& Value = Database.Features[Row * MotionFeatureCount + Column];
            Value = (Value - Database.Offset[Column]) / Database.Scale[Column];
        }
    }
}

core::Vec2 SpringPosition(const core::Vec2& V0, const core::Vec2& Goal, f32 HalfLifeSec, f32 TimeSec) noexcept {
    const f32 HalfDamping = HalfLifeToDamping(HalfLifeSec) * 0.5f;
    const core::Vec2 J0 = V0 - Goal;
    const f32 Decay = std::exp(-HalfDamping * TimeSec);
    const f32 Y = HalfDamping;
    const f32 IntegralE = (1.0f - Decay) / Y;
    const f32 IntegralTE = (1.0f - Decay * (1.0f + Y * TimeSec)) / (Y * Y);
    return Goal * TimeSec + J0 * IntegralE + J0 * (Y * IntegralTE);
}

}  // namespace

core::Quat BindModelRotation(const asset::SkeletonAssetData& Skeleton, i32 Joint) noexcept {
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    while (IsValidJointIndex(Joint, Skeleton.Joints.size())) {
        Rotation = Skeleton.Joints[static_cast<usize>(Joint)].BindRotation * Rotation;
        Joint = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex;
    }
    return core::NormalizeOrIdentity(Rotation);
}

MotionRoot ComputeMotionRoot(const core::Mat4& HipsModelMatrix, const core::Quat& HipsBindModelRotation) noexcept {
    const core::Quat Facing = core::ExtractRotation(HipsModelMatrix) * glm::inverse(HipsBindModelRotation);
    const core::Vec3 Forward = Facing * core::Axis::Forward;
    const core::Vec3 Position = MatrixPosition(HipsModelMatrix);
    MotionRoot Root;
    Root.PositionM = core::Vec3{Position.x, 0.0f, Position.z};
    Root.YawRad = (std::abs(Forward.x) + std::abs(Forward.z) > 1e-5f) ? core::YawRadOf(Forward) : 0.0f;
    return Root;
}

namespace {

// Adds a frame for every sample whose whole future trajectory lies inside the clip.
void AppendClipFrames(
    const SampledClip& Track,
    u32 ClipIndex,
    const MotionPlaybackVariant& Variant,
    const MotionActivityRules& ActivityRules,
    usize HorizonSamples,
    MotionDatabase& Database
) {
    const std::vector<u8> Running = LabelRunning(Track, Database.SampleRateHz);
    const std::vector<u8> LeftStands = LabelStanding(Track.LeftFoot, Database.SampleRateHz);
    const std::vector<u8> RightStands = LabelStanding(Track.RightFoot, Database.SampleRateHz);
    const std::vector<MotionActivity> Phases = LabelMotionActivities(Track.Roots, Database.SampleRateHz, ActivityRules);
    const auto LastStretchStart = static_cast<usize>(
        std::lround(MotionTrajectoryTimesSec[MotionTrajectoryTimesSec.size() - 2] * Database.SampleRateHz)
    );
    const f32 LastStretchSec = static_cast<f32>(HorizonSamples - LastStretchStart) / Database.SampleRateHz;
    for (usize Sample = 0; Sample + HorizonSamples < Track.Hips.size(); ++Sample) {
        const core::Vec3 LastStretchM =
            Track.Roots[Sample + HorizonSamples].PositionM - Track.Roots[Sample + LastStretchStart].PositionM;
        Database.Frames.push_back(
            MotionDatabaseFrame{
                .ClipIndex = ClipIndex,
                .TimeSec = static_cast<f32>(Sample) * Variant.PlaybackScale / Database.SampleRateHz,
                .Running = Running[Sample] != 0,
                .FootStands = {LeftStands[Sample] != 0, RightStands[Sample] != 0},
                .EndSpeedMps = glm::length(core::Vec2{LastStretchM.x, LastStretchM.z}) * Variant.StrideScale() /
                    std::max(LastStretchSec, 1e-3f),
                .Phase = Phases[Sample],
            }
        );
        Database.Features.resize(Database.Features.size() + MotionFeatureCount);
        WriteRawFeatures(
            Track,
            Sample,
            Database.SampleRateHz,
            Variant.StrideScale(),
            Database.Features.data() + Database.Features.size() - MotionFeatureCount
        );
    }
}

}  // namespace

MotionDatabase BuildMotionDatabase(
    const asset::SkeletonAssetData& Skeleton,
    const MotionFeatureJoints& Joints,
    std::span<const std::string> ClipPaths,
    std::span<const f32> ClipDurationsSec,
    std::span<const MotionPlaybackVariant> Variants,
    const MotionClipSampler& Sampler,
    const MotionFeatureWeights& Weights,
    const MotionActivityRules& ActivityRules,
    std::span<const u8> AimClips,
    f32 SampleRateHz
) {
    MotionDatabase Database;
    Database.SampleRateHz = std::max(1.0f, SampleRateHz);
    const usize JointCount = Skeleton.Joints.size();
    const bool VariantsValid = std::ranges::all_of(Variants, [](const MotionPlaybackVariant& Variant) {
        return Variant.PlaybackScale > 0.0f && Variant.TravelSpeedScale > 0.0f;
    });
    if (!IsValidJointIndex(Joints.Hips, JointCount) || !IsValidJointIndex(Joints.LeftFoot, JointCount) ||
        !IsValidJointIndex(Joints.RightFoot, JointCount) || ClipPaths.size() != ClipDurationsSec.size() ||
        (!AimClips.empty() &&
         (AimClips.size() != ClipPaths.size() || !IsValidJointIndex(Joints.LeftUpperArm, JointCount) ||
          !IsValidJointIndex(Joints.RightUpperArm, JointCount))) ||
        !VariantsValid) {
        return Database;
    }
    const std::array<MotionPlaybackVariant, 1> PlainVariant{};
    const std::span<const MotionPlaybackVariant> UsedVariants =
        Variants.empty() ? std::span<const MotionPlaybackVariant>{PlainVariant} : Variants;
    Database.HipsBindModelRotation = BindModelRotation(Skeleton, Joints.Hips);
    Database.SourceClipPaths.assign(ClipPaths.begin(), ClipPaths.end());
    const auto HorizonSamples =
        static_cast<usize>(std::lround(MotionTrajectoryTimesSec.back() * Database.SampleRateHz));
    for (usize Clip = 0; Clip < ClipPaths.size(); ++Clip) {
        const SampledClip Source = SampleClipTrack(
            Skeleton,
            Joints,
            static_cast<u32>(Clip),
            ClipDurationsSec[Clip],
            Sampler,
            Database.SampleRateHz,
            Database.HipsBindModelRotation,
            !AimClips.empty() && AimClips[Clip] != 0
        );
        Database.SourceRoots.push_back(Source.Roots);
        for (const MotionPlaybackVariant& Variant : UsedVariants) {
            const auto DatabaseClip = static_cast<u32>(Database.Clips.size());
            Database.Clips.push_back(
                MotionDatabaseClip{
                    .SourceIndex = static_cast<u32>(Clip),
                    .Variant = Variant,
                }
            );
            const SampledClip Track = ResampleTrack(Source, Variant.PlaybackScale);
            if (Track.Hips.size() <= HorizonSamples + 1) {
                continue;
            }
            AppendClipFrames(Track, DatabaseClip, Variant, ActivityRules, HorizonSamples, Database);
        }
    }
    for (usize Index = Database.Frames.size(); Index-- > 1;) {
        MotionDatabaseFrame& Frame = Database.Frames[Index - 1];
        const MotionDatabaseFrame& Next = Database.Frames[Index];
        if (Next.ClipIndex == Frame.ClipIndex) {
            Frame.RemainingSec = Next.RemainingSec + (Next.TimeSec - Frame.TimeSec);
        }
    }
    NormalizeFeatures(Database, Weights, AimClips);
    return Database;
}

namespace {

[[nodiscard]] std::vector<bool> FindStandingSamples(
    std::span<const MotionRoot> Roots,
    f32 SampleRateHz,
    f32 StandingSpeedMps
) {
    std::vector<bool> Standing(Roots.size());
    for (usize Sample = 0; Sample < Roots.size(); ++Sample) {
        const usize Before = Sample > 0 ? Sample - 1 : 0;
        const usize After = std::min(Roots.size() - 1, Sample + 1);
        const core::Vec3 Travel = Roots[After].PositionM - Roots[Before].PositionM;
        const f32 SpeedMps = std::hypot(Travel.x, Travel.z) * SampleRateHz / static_cast<f32>(After - Before);
        Standing[Sample] = SpeedMps < StandingSpeedMps;
    }
    return Standing;
}

constexpr usize Never = std::numeric_limits<usize>::max();

// Per sample, how many samples ago it stood still. The order of Standing decides which way time runs.
[[nodiscard]] std::vector<usize> SamplesSinceStanding(const std::vector<bool>& Standing) {
    std::vector<usize> Since(Standing.size(), Never);
    usize Samples = Never;
    for (usize Sample = 0; Sample < Standing.size(); ++Sample) {
        if (Standing[Sample]) {
            Samples = 0;
        } else if (Samples != Never) {
            ++Samples;
        }
        Since[Sample] = Samples;
    }
    return Since;
}

}  // namespace

std::vector<MotionActivity> LabelMotionActivities(
    std::span<const MotionRoot> Roots,
    f32 SampleRateHz,
    const MotionActivityRules& Rules
) {
    const usize Count = Roots.size();
    std::vector<MotionActivity> Phases(Count, MotionActivity::Moving);
    if (Count < 2 || SampleRateHz <= 0.0f) {
        return Phases;
    }
    const std::vector<bool> Standing = FindStandingSamples(Roots, SampleRateHz, Rules.StandingSpeedMps);
    const std::vector<usize> SinceStanding = SamplesSinceStanding(Standing);
    std::vector<usize> UntilStanding = SamplesSinceStanding({Standing.rbegin(), Standing.rend()});
    std::ranges::reverse(UntilStanding);
    const auto Window = static_cast<usize>(std::lround(Rules.WindowSec * SampleRateHz));
    for (usize Sample = 0; Sample < Count; ++Sample) {
        if (Standing[Sample]) {
            Phases[Sample] = MotionActivity::Idle;
        } else if (UntilStanding[Sample] <= Window && UntilStanding[Sample] <= SinceStanding[Sample]) {
            Phases[Sample] = MotionActivity::Stopping;
        } else if (SinceStanding[Sample] <= Window) {
            Phases[Sample] = MotionActivity::Starting;
        }
    }
    return Phases;
}

std::optional<MotionActivity> WantedMotionActivity(
    const MotionTrajectoryQuery& Trajectory,
    const MotionActivityRules& Rules
) noexcept {
    constexpr usize Last = MotionTrajectoryTimesSec.size() - 1;
    const f32 FirstSpeedMps = glm::length(Trajectory.PositionsM[0]) / MotionTrajectoryTimesSec[0];
    const f32 LastSpeedMps = glm::length(Trajectory.PositionsM[Last] - Trajectory.PositionsM[Last - 1]) /
        (MotionTrajectoryTimesSec[Last] - MotionTrajectoryTimesSec[Last - 1]);
    if (LastSpeedMps < Rules.StandingSpeedMps) {
        return FirstSpeedMps < Rules.StandingSpeedMps ? MotionActivity::Idle : MotionActivity::Stopping;
    }
    if (FirstSpeedMps < Rules.StartingSpeedRatio * LastSpeedMps) {
        return MotionActivity::Starting;
    }
    return std::nullopt;
}

bool PredictsSteadyGait(
    const MotionTrajectoryQuery& Trajectory,
    f32 MaxTurnRad,
    const MotionActivityRules& Rules
) noexcept {
    constexpr usize Last = MotionTrajectoryTimesSec.size() - 1;
    const std::optional<MotionActivity> Phase = WantedMotionActivity(Trajectory, Rules);
    if (Phase.has_value()) {
        return *Phase == MotionActivity::Idle;
    }
    const f32 MinCos = std::cos(MaxTurnRad);
    for (const core::Vec2& Direction : Trajectory.Directions) {
        if (glm::dot(Direction, core::YawForwardXz(0.0f)) < MinCos * glm::length(Direction)) {
            return false;
        }
    }
    const core::Vec2 FirstM = Trajectory.PositionsM[0];
    const core::Vec2 LastM = Trajectory.PositionsM[Last] - Trajectory.PositionsM[Last - 1];
    return glm::dot(FirstM, LastM) >= MinCos * glm::length(FirstM) * glm::length(LastM);
}

MotionTrajectoryQuery PredictMotionTrajectory(
    const core::Vec2& CurrentVelocityMps,
    const core::Vec2& DesiredVelocityMps,
    f32 VelocityHalfLifeSec,
    f32 YawRateRadPerSec,
    f32 TurnHalfLifeSec
) {
    MotionTrajectoryQuery Query;
    const f32 TurnDecay = HalfLifeToDamping(TurnHalfLifeSec) * 0.5f;
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const f32 TimeSec = MotionTrajectoryTimesSec[Point];
        const f32 Decay = std::exp(-TurnDecay * TimeSec);
        const f32 IntegralE = (1.0f - Decay) / TurnDecay;
        const f32 IntegralTE = (1.0f - Decay * (1.0f + TurnDecay * TimeSec)) / (TurnDecay * TurnDecay);
        const f32 YawRad = YawRateRadPerSec * (IntegralE + TurnDecay * IntegralTE);
        Query.Directions[Point] = core::YawForwardXz(YawRad);
        Query.PositionsM[Point] = SpringPosition(CurrentVelocityMps, DesiredVelocityMps, VelocityHalfLifeSec, TimeSec);
    }
    return Query;
}

MotionTrajectoryQuery PredictGroundTrajectory(
    core::Vec2 Velocity,
    core::Vec2 Intent,
    std::optional<core::Radians> FacingYawRad,
    f32 GoalSpeedMps,
    const core::GroundMoveLimits& Limits
) {
    constexpr f32 PredictionRateHz = 60.0f;
    constexpr f32 StepSec = 1.0f / PredictionRateHz;
    MotionTrajectoryQuery Query;
    const f32 IntentLength = glm::length(Intent);
    const bool HasInput = IntentLength > 0.1f;
    const core::Vec2 Desired = HasInput ? Intent / IntentLength * GoalSpeedMps : core::Vec2{0.0f, 0.0f};
    const f32 MoveYawRad = HasInput ? core::YawRadOfXz(Intent) : 0.0f;
    const f32 TargetYawRad = FacingYawRad.value_or(core::Radians{MoveYawRad}).Value;
    core::Vec2 PositionM{0.0f, 0.0f};
    f32 YawRad = 0.0f;
    f32 TimeSec = 0.0f;
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size();) {
        Velocity = core::StepGroundVelocity(Velocity, Desired, core::YawForwardXz(YawRad), HasInput, Limits, StepSec);
        const f32 RemainingRad = std::atan2(std::sin(TargetYawRad - YawRad), std::cos(TargetYawRad - YawRad));
        YawRad += HasInput || FacingYawRad.has_value()
            ? core::FacingTurnStepRad(RemainingRad, Limits.TurnRateRadPerSec, StepSec)
            : 0.0f;
        PositionM += Velocity * StepSec;
        TimeSec += StepSec;
        if (TimeSec >= MotionTrajectoryTimesSec[Point] - 1e-4f) {
            Query.PositionsM[Point] = PositionM;
            Query.Directions[Point] = core::YawForwardXz(YawRad);
            ++Point;
        }
    }
    return Query;
}

void BuildMotionQuery(
    const MotionDatabase& Database,
    usize CurrentFrameIndex,
    const MotionShownPose* Shown,
    const MotionTrajectoryQuery& Trajectory,
    std::array<f32, MotionFeatureCount>& OutQuery
) {
    OutQuery.fill(0.0f);
    if (CurrentFrameIndex >= Database.Frames.size() && Shown != nullptr && Shown->DeltaSec > 0.0f) {
        MotionRoot Root = ComputeMotionRoot(Shown->HipsModel, Database.HipsBindModelRotation);
        Root.YawRad = Shown->FacingYawRad.value_or(Root.YawRad);
        const SampledClip Track{
            .Hips = {Shown->PreviousHipsM, MatrixPosition(Shown->HipsModel)},
            .LeftFoot = {Shown->PreviousLeftFootM, Shown->LeftFootM},
            .RightFoot = {Shown->PreviousRightFootM, Shown->RightFootM},
            .Roots = {Root, Root},
        };
        std::array<f32, MotionFeatureCount> Raw{};
        WriteRawFeatures(Track, 1, 1.0f / Shown->DeltaSec, 1.0f, Raw.data());
        for (usize Column = 0; Column < MotionFeatureTrajectoryPositionOffset; ++Column) {
            OutQuery[Column] = (Raw[Column] - Database.Offset[Column]) / Database.Scale[Column];
        }
    }
    if (CurrentFrameIndex < Database.Frames.size()) {
        const std::span<const f32> Row = Database.Row(CurrentFrameIndex);
        std::ranges::copy(Row.first(MotionFeatureTrajectoryPositionOffset), OutQuery.begin());
        if (!Trajectory.HasPast) {
            std::ranges::copy(
                Row.subspan(MotionFeaturePastPositionOffset),
                OutQuery.begin() + static_cast<std::ptrdiff_t>(MotionFeaturePastPositionOffset)
            );
        }
    }
    const auto WriteColumn = [&](usize Column, f32 Value) {
        OutQuery[Column] = (Value - Database.Offset[Column]) / Database.Scale[Column];
    };
    if (Trajectory.HasPast) {
        for (usize Point = 0; Point < MotionTrajectoryPastTimesSec.size(); ++Point) {
            WriteColumn(MotionFeaturePastPositionOffset + Point * 2, Trajectory.PastPositionsM[Point].x);
            WriteColumn(MotionFeaturePastPositionOffset + Point * 2 + 1, Trajectory.PastPositionsM[Point].y);
            WriteColumn(MotionFeaturePastDirectionOffset + Point * 2, Trajectory.PastDirections[Point].x);
            WriteColumn(MotionFeaturePastDirectionOffset + Point * 2 + 1, Trajectory.PastDirections[Point].y);
        }
    }
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        WriteColumn(MotionFeatureTrajectoryPositionOffset + Point * 2, Trajectory.PositionsM[Point].x);
        WriteColumn(MotionFeatureTrajectoryPositionOffset + Point * 2 + 1, Trajectory.PositionsM[Point].y);
        WriteColumn(MotionFeatureTrajectoryDirectionOffset + Point * 2, Trajectory.Directions[Point].x);
        WriteColumn(MotionFeatureTrajectoryDirectionOffset + Point * 2 + 1, Trajectory.Directions[Point].y);
    }
}

void RecordMotionRootHistory(
    MotionRootHistory& History,
    const core::DVec2& PositionM,
    f32 YawRad,
    f32 DeltaSec
) noexcept {
    constexpr f32 SpacingSec = 1.0f / MotionRootHistory::SampleRateHz;
    History.NowSec += std::max(0.0f, DeltaSec);
    if (History.Count > 1) {
        const usize Previous = (History.Newest + MotionRootHistory::Capacity - 1) % MotionRootHistory::Capacity;
        if (History.NowSec - History.Samples[Previous].TimeSec < SpacingSec) {
            History.Samples[History.Newest] =
                MotionRootHistory::Sample{.PositionM = PositionM, .YawRad = YawRad, .TimeSec = History.NowSec};
            return;
        }
    }
    if (History.Count > 0) {
        History.Newest = (History.Newest + 1) % MotionRootHistory::Capacity;
    }
    History.Samples[History.Newest] =
        MotionRootHistory::Sample{.PositionM = PositionM, .YawRad = YawRad, .TimeSec = History.NowSec};
    History.Count = std::min(History.Count + 1, MotionRootHistory::Capacity);
}

void ReadMotionRootHistory(const MotionRootHistory& History, MotionTrajectoryQuery& Query) noexcept {
    Query.HasPast = History.Count > 0;
    if (!Query.HasPast) {
        return;
    }
    const MotionRootHistory::Sample& Newest = History.Samples[History.Newest];
    auto At = [&](usize Age) -> const MotionRootHistory::Sample& {
        return History.Samples[(History.Newest + MotionRootHistory::Capacity - Age) % MotionRootHistory::Capacity];
    };
    const MotionRoot Root{.YawRad = Newest.YawRad};
    for (usize Point = 0; Point < MotionTrajectoryPastTimesSec.size(); ++Point) {
        const f32 WantedSec = Newest.TimeSec - MotionTrajectoryPastTimesSec[Point];
        MotionRootHistory::Sample Found = At(History.Count - 1);
        for (usize Age = 1; Age < History.Count; ++Age) {
            const MotionRootHistory::Sample& Older = At(Age);
            if (Older.TimeSec <= WantedSec) {
                const MotionRootHistory::Sample& Newer = At(Age - 1);
                const f32 Span = Newer.TimeSec - Older.TimeSec;
                const f32 Alpha = Span > 1e-6f ? std::clamp((WantedSec - Older.TimeSec) / Span, 0.0f, 1.0f) : 0.0f;
                Found.PositionM = glm::mix(Older.PositionM, Newer.PositionM, static_cast<f64>(Alpha));
                Found.YawRad = Older.YawRad + core::WrapSignedRad(Newer.YawRad - Older.YawRad) * Alpha;
                break;
            }
        }
        const core::DVec2 Back = Found.PositionM - Newest.PositionM;
        const core::Vec3 Offset =
            ToRootFrame(Root, core::Vec3{static_cast<f32>(Back.x), 0.0f, static_cast<f32>(Back.y)});
        const f32 RelativeYaw = Found.YawRad - Newest.YawRad;
        Query.PastPositionsM[Point] = core::Vec2{Offset.x, Offset.z};
        Query.PastDirections[Point] = core::YawForwardXz(RelativeYaw);
    }
}

std::optional<MotionArrival> FindMotionArrival(
    const MotionDatabase& Database,
    u32 ClipIndex,
    f32 TimeSec,
    const MotionGoal& Goal,
    const MotionArrivalRules& Rules
) noexcept {
    constexpr f32 FirstSec = 0.5f;
    constexpr f32 StepSec = 0.1f;
    constexpr i32 Steps = 20;
    constexpr f32 MeasuredSec = 0.3f;
    constexpr f32 StandingMps = 0.15f;
    constexpr f32 SteadyTurnRad = 0.25f;
    const MotionDatabaseClip& Clip = Database.Clips[ClipIndex];
    const f32 EndSec = static_cast<f32>(Database.SourceRoots[Clip.SourceIndex].size() - 1) / Database.SampleRateHz;
    const f32 StartYawRad = SampleMotionRoot(Database, Clip.SourceIndex, TimeSec).YawRad;
    const f32 MaxTurnErrorRad = glm::radians(Rules.MaxTurnErrorDeg);
    const bool Stands = Goal.SpeedMps <= 0.0f;
    for (i32 Step = 0; Step < Steps; ++Step) {
        const f32 AfterSec = FirstSec + static_cast<f32>(Step) * StepSec;
        const f32 FromSec = TimeSec + AfterSec * Clip.Variant.PlaybackScale;
        const f32 ToSec = FromSec + MeasuredSec * Clip.Variant.PlaybackScale;
        if (ToSec > EndSec) {
            return std::nullopt;
        }
        const MotionRoot From = SampleMotionRoot(Database, Clip.SourceIndex, FromSec);
        const MotionRoot To = SampleMotionRoot(Database, Clip.SourceIndex, ToSec);
        const core::Vec3 TravelM = To.PositionM - From.PositionM;
        const f32 SpeedMps = std::hypot(TravelM.x, TravelM.z) * Clip.Variant.StrideScale() / MeasuredSec;
        const bool Faces = std::abs(core::WrapSignedRad(Goal.TurnRad - (From.YawRad - StartYawRad))) < MaxTurnErrorRad;
        const f32 TurnLeftRad = core::WrapSignedRad(Goal.TurnRad - (To.YawRad - StartYawRad));
        const bool Moves = SpeedMps > Rules.MinSpeedRatio * Goal.SpeedMps &&
            SpeedMps < Rules.MaxSpeedRatio * Goal.SpeedMps &&
            std::abs(core::WrapSignedRad(To.YawRad - From.YawRad)) < SteadyTurnRad;
        f32 TravelLeftRad = 0.0f;
        if (Goal.TravelRad.has_value() && !Stands) {
            const f32 ClipTravelRad = core::YawRadOfXz(core::Vec2{TravelM.x, TravelM.z}) - To.YawRad;
            TravelLeftRad = core::WrapSignedRad(*Goal.TravelRad - Goal.TurnRad - ClipTravelRad);
        }
        const bool GoesThere = std::abs(TravelLeftRad) < MaxTurnErrorRad;
        if (Faces && GoesThere && (Stands ? SpeedMps < StandingMps : Moves)) {
            return MotionArrival{
                .AfterSec = AfterSec,
                .TurnLeftRad = Stands && !Goal.TravelRad.has_value() ? 0.0f : TurnLeftRad,
                .TravelLeftRad = TravelLeftRad,
            };
        }
    }
    return std::nullopt;
}

namespace {

f32 ClipChoiceCost(
    const MotionDatabase& Database,
    const MotionDatabaseFrame& Frame,
    const MotionGaitQuery& Gait
) noexcept {
    f32 Cost = Gait.SourceCosts.empty() ? 0.0f : Gait.SourceCosts[Database.Clips[Frame.ClipIndex].SourceIndex];
    if (Gait.Goal.has_value()) {
        const std::optional<MotionArrival> Arrival =
            FindMotionArrival(Database, Frame.ClipIndex, Frame.TimeSec, *Gait.Goal, Gait.Arrival);
        Cost += Arrival.has_value() ? Gait.Arrival.SteerCostPerDeg *
                glm::degrees(std::abs(Arrival->TurnLeftRad) + std::abs(Arrival->TravelLeftRad))
                                    : Gait.Arrival.MissCost;
    }
    return Cost;
}

f32 GaitCost(const MotionDatabaseFrame& Frame, const MotionGaitQuery& Gait) noexcept {
    f32 Cost = 0.0f;
    if (Gait.Running.has_value()) {
        const bool FrameRuns = Gait.RunSpeedMps > 0.0f
            ? Frame.EndSpeedMps > Gait.RunSpeedMps || (Gait.FlightAlsoRuns && Frame.Running)
            : Frame.Running;
        if (FrameRuns != *Gait.Running) {
            Cost += Gait.MismatchCost;
        }
    }
    if (Gait.Phase.has_value() && Frame.Phase != *Gait.Phase) {
        Cost += Gait.ActivityMismatchCost;
    }
    return Cost;
}

}  // namespace

f32 MotionFrameCost(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    usize FrameIndex,
    const MotionGaitQuery& Gait
) noexcept {
    if (FrameIndex >= Database.Frames.size() || Query.size() != MotionFeatureCount) {
        return std::numeric_limits<f32>::infinity();
    }
    const f32* Row = Database.Features.data() + FrameIndex * MotionFeatureCount;
    f32 Cost = GaitCost(Database.Frames[FrameIndex], Gait);
    for (usize Column = 0; Column < MotionFeatureCount; ++Column) {
        const f32 Delta = Query[Column] - Row[Column];
        Cost += Delta * Delta;
    }
    return Cost + ClipChoiceCost(Database, Database.Frames[FrameIndex], Gait);
}

MotionCostBreakdown MotionFrameCostBreakdown(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    usize FrameIndex,
    const MotionGaitQuery& Gait
) noexcept {
    if (FrameIndex >= Database.Frames.size() || Query.size() != MotionFeatureCount) {
        const f32 Infinite = std::numeric_limits<f32>::infinity();
        return MotionCostBreakdown{
            .FootPosition = Infinite,
            .FootVelocity = Infinite,
            .HipsVelocity = Infinite,
            .TrajectoryPosition = Infinite,
            .TrajectoryDirection = Infinite,
            .PastTrajectoryPosition = Infinite,
            .PastTrajectoryDirection = Infinite,
            .GaitMismatch = Infinite,
            .ClipChoice = Infinite,
        };
    }
    const f32* Row = Database.Features.data() + FrameIndex * MotionFeatureCount;
    const auto GroupCost = [&](usize Begin, usize End) {
        f32 Cost = 0.0f;
        for (usize Column = Begin; Column < End; ++Column) {
            const f32 Delta = Query[Column] - Row[Column];
            Cost += Delta * Delta;
        }
        return Cost;
    };
    return MotionCostBreakdown{
        .FootPosition = GroupCost(MotionFeatureFootPositionOffset, MotionFeatureFootVelocityOffset),
        .FootVelocity = GroupCost(MotionFeatureFootVelocityOffset, MotionFeatureHipsVelocityOffset),
        .HipsVelocity = GroupCost(MotionFeatureHipsVelocityOffset, MotionFeatureTrajectoryPositionOffset),
        .TrajectoryPosition = GroupCost(MotionFeatureTrajectoryPositionOffset, MotionFeatureTrajectoryDirectionOffset),
        .TrajectoryDirection = GroupCost(MotionFeatureTrajectoryDirectionOffset, MotionFeaturePastPositionOffset),
        .PastTrajectoryPosition = GroupCost(MotionFeaturePastPositionOffset, MotionFeaturePastDirectionOffset),
        .PastTrajectoryDirection = GroupCost(MotionFeaturePastDirectionOffset, MotionFeatureCount),
        .GaitMismatch = GaitCost(Database.Frames[FrameIndex], Gait),
        .ClipChoice = ClipChoiceCost(Database, Database.Frames[FrameIndex], Gait),
    };
}

MotionSearchResult SearchMotionDatabase(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    i64 ExcludeClipIndex,
    f32 ExcludeTimeSec,
    f32 ExcludeWindowSec,
    const MotionGaitQuery& Gait
) {
    constexpr f32 TieCostRatio = 1.0e-4f;
    MotionSearchResult Best{.FrameIndex = -1, .Cost = std::numeric_limits<f32>::infinity()};
    if (Query.size() != MotionFeatureCount) {
        return Best;
    }
    for (usize Frame = 0; Frame < Database.Frames.size(); ++Frame) {
        const MotionDatabaseFrame& Candidate = Database.Frames[Frame];
        if (std::cmp_equal(Candidate.ClipIndex, ExcludeClipIndex) &&
            std::abs(Candidate.TimeSec - ExcludeTimeSec) <= ExcludeWindowSec) {
            continue;
        }
        if (Gait.MinRemainingSec > 0.0f && Candidate.RemainingSec < Gait.MinRemainingSec) {
            continue;
        }
        if (!Gait.ExcludedSources.empty() &&
            Gait.ExcludedSources[Database.Clips[static_cast<usize>(Candidate.ClipIndex)].SourceIndex] != 0) {
            continue;
        }
        const f32* Row = Database.Features.data() + Frame * MotionFeatureCount;
        const f32 WinsBelow = Best.Cost * (1.0f - TieCostRatio);
        f32 Cost = GaitCost(Candidate, Gait);
        for (usize Column = 0; Column < MotionFeatureCount && Cost < WinsBelow; ++Column) {
            const f32 Delta = Query[Column] - Row[Column];
            Cost += Delta * Delta;
        }
        Cost += Cost < WinsBelow ? ClipChoiceCost(Database, Candidate, Gait) : 0.0f;
        if (Cost < WinsBelow) {
            Best = MotionSearchResult{.FrameIndex = static_cast<i64>(Frame), .Cost = Cost};
        }
    }
    return Best;
}

MotionRoot SampleMotionRoot(const MotionDatabase& Database, u32 SourceIndex, f32 TimeSec) noexcept {
    if (SourceIndex >= Database.SourceRoots.size() || Database.SourceRoots[SourceIndex].empty()) {
        return MotionRoot{};
    }
    const std::vector<MotionRoot>& Roots = Database.SourceRoots[SourceIndex];
    const f32 At = std::clamp(TimeSec * Database.SampleRateHz, 0.0f, static_cast<f32>(Roots.size() - 1));
    const usize Low = std::min(Roots.size() - 1, static_cast<usize>(At));
    const usize High = std::min(Roots.size() - 1, Low + 1);
    const f32 Alpha = At - static_cast<f32>(Low);
    return MotionRoot{
        .PositionM = glm::mix(Roots[Low].PositionM, Roots[High].PositionM, Alpha),
        .YawRad = Roots[Low].YawRad + core::WrapSignedRad(Roots[High].YawRad - Roots[Low].YawRad) * Alpha,
    };
}

i64 FindMotionFrame(const MotionDatabase& Database, u32 ClipIndex, f32 TimeSec) noexcept {
    i64 Best = -1;
    f32 BestDistance = std::numeric_limits<f32>::infinity();
    for (usize Frame = 0; Frame < Database.Frames.size(); ++Frame) {
        if (Database.Frames[Frame].ClipIndex != ClipIndex) {
            continue;
        }
        const f32 Distance = std::abs(Database.Frames[Frame].TimeSec - TimeSec);
        if (Distance < BestDistance) {
            BestDistance = Distance;
            Best = static_cast<i64>(Frame);
        }
    }
    return Best;
}

namespace {

void MoveHipsInModel(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJoint,
    const core::Quat& Turn,
    const core::Vec3& Move,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<JointLocalTransform>& InOutLocalPoses
) {
    const usize JointCount = std::min({Skeleton.Joints.size(), ModelMatrices.size(), InOutLocalPoses.size()});
    if (!IsValidJointIndex(HipsJoint, JointCount)) {
        return;
    }
    const core::Mat4& Hips = ModelMatrices[static_cast<usize>(HipsJoint)];
    const core::Vec3 NewPosition = Turn * MatrixPosition(Hips) + Move;
    const core::Quat NewRotation = Turn * core::ExtractRotation(Hips);
    const i32 Parent = Skeleton.Joints[static_cast<usize>(HipsJoint)].ParentIndex;
    core::Mat4 ParentModel{1.0f};
    if (IsValidJointIndex(Parent, JointCount)) {
        ParentModel = ModelMatrices[static_cast<usize>(Parent)];
    }
    const core::Mat4 InverseParent = glm::inverse(ParentModel);
    JointLocalTransform& Local = InOutLocalPoses[static_cast<usize>(HipsJoint)];
    Local.Translation = core::Vec3{InverseParent * core::Vec4{NewPosition, 1.0f}};
    Local.Rotation = core::NormalizeOrIdentity(glm::inverse(core::ExtractRotation(ParentModel)) * NewRotation);
}

}  // namespace

void RemoveMotionRoot(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJoint,
    const MotionRoot& Root,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<JointLocalTransform>& InOutLocalPoses
) {
    const core::Quat UndoYaw = glm::angleAxis(-Root.YawRad, core::Axis::Up);
    MoveHipsInModel(Skeleton, HipsJoint, UndoYaw, UndoYaw * -Root.PositionM, ModelMatrices, InOutLocalPoses);
}

void ApplyMotionRoot(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJoint,
    const MotionRoot& Root,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<JointLocalTransform>& InOutLocalPoses
) {
    const core::Quat Yaw = glm::angleAxis(Root.YawRad, core::Axis::Up);
    MoveHipsInModel(Skeleton, HipsJoint, Yaw, Root.PositionM, ModelMatrices, InOutLocalPoses);
}

}  // namespace plana::anim
