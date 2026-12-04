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

bool IsValidJoint(i32 Index, usize Count) noexcept {
    return Index >= 0 && std::cmp_less(Index, Count);
}

core::Quat MatrixRotation(const core::Mat4& Matrix) noexcept {
    const core::Vec3 X = glm::normalize(core::Vec3{Matrix[0]});
    const core::Vec3 Y = glm::normalize(core::Vec3{Matrix[1]});
    const core::Vec3 Z = glm::normalize(core::Vec3{Matrix[2]});
    return core::SafeNormalizeQuat(glm::quat_cast(glm::mat3{X, Y, Z}));
}

core::Vec3 MatrixPosition(const core::Mat4& Matrix) noexcept {
    return core::Vec3{Matrix[3]};
}

// Model-space vector -> character frame of Root (yaw only).
core::Vec3 ToRootFrame(const MotionRoot& Root, const core::Vec3& ModelVector) noexcept {
    const f32 Cos = std::cos(-Root.YawRad);
    const f32 Sin = std::sin(-Root.YawRad);
    return core::Vec3{
        Cos * ModelVector.x + Sin * ModelVector.z,
        ModelVector.y,
        -Sin * ModelVector.x + Cos * ModelVector.z,
    };
}

// Model-space joint positions and roots of one clip at the database rate (plus one trailing sample for velocity).
struct SampledClip {
    std::vector<core::Vec3> Hips;
    std::vector<core::Vec3> LeftFoot;
    std::vector<core::Vec3> RightFoot;
    std::vector<MotionRoot> Roots;
};

SampledClip SampleClipTrack(
    const asset::SkeletonAssetData& Skeleton,
    const MotionFeatureJoints& Joints,
    u32 ClipIndex,
    f32 DurationSec,
    const MotionClipSampler& Sampler,
    f32 SampleRateHz,
    const core::Quat& HipsBind
) {
    SampledClip Track;
    const usize SampleCount = static_cast<usize>(std::floor(DurationSec * SampleRateHz)) + 1;
    std::vector<JointLocalTransform> Pose;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skinning;
    std::vector<u8> Visit;
    for (usize Sample = 0; Sample < SampleCount; ++Sample) {
        const f32 TimeSec = std::min(DurationSec, static_cast<f32>(Sample) / SampleRateHz);
        Sampler(ClipIndex, TimeSec, Pose);
        if (Pose.size() != Skeleton.Joints.size()) {
            return SampledClip{};
        }
        ComputeModelAndSkinningMatrices(Skeleton, Pose, Model, Skinning, Visit);
        Track.Hips.push_back(MatrixPosition(Model[static_cast<usize>(Joints.Hips)]));
        Track.LeftFoot.push_back(MatrixPosition(Model[static_cast<usize>(Joints.LeftFoot)]));
        Track.RightFoot.push_back(MatrixPosition(Model[static_cast<usize>(Joints.RightFoot)]));
        Track.Roots.push_back(ComputeMotionRoot(Model[static_cast<usize>(Joints.Hips)], HipsBind));
    }
    return Track;
}

// Track resampled for a variant: sample k sits at source sample k * TimeScale (positions and facing interpolated).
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

// Raw feature row of one sample. StrideScale stretches the horizontal travel (feet and hips velocities, future
// positions) the way stride warping will when the variant plays.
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
        Out[MotionFeatureTrajectoryDirectionOffset + Point * 2 + 0] = std::sin(RelativeYaw);
        Out[MotionFeatureTrajectoryDirectionOffset + Point * 2 + 1] = std::cos(RelativeYaw);
    }
}

// Each feature group shares one scale (its average standard deviation) so no single axis dominates, then the
// group weight divides it: a heavier group counts more in the distance.
void NormalizeFeatures(MotionDatabase& Database, const MotionFeatureWeights& Weights) {
    const usize RowCount = Database.Frames.size();
    std::array<f64, MotionFeatureCount> Mean{};
    for (usize Row = 0; Row < RowCount; ++Row) {
        for (usize Column = 0; Column < MotionFeatureCount; ++Column) {
            Mean[Column] += Database.Features[Row * MotionFeatureCount + Column];
        }
    }
    for (f64& Value : Mean) {
        Value /= static_cast<f64>(std::max<usize>(1, RowCount));
    }
    std::array<f64, MotionFeatureCount> Variance{};
    for (usize Row = 0; Row < RowCount; ++Row) {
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
    const std::array<Group, 5> Groups{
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
            .End = MotionFeatureCount,
            .Weight = Weights.TrajectoryDirectionWeight
        },
    };
    for (const Group& Range : Groups) {
        f64 Deviation = 0.0;
        for (usize Column = Range.Begin; Column < Range.End; ++Column) {
            Deviation += std::sqrt(Variance[Column] / static_cast<f64>(std::max<usize>(1, RowCount)));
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

// Position after Time of a point whose velocity springs from V0 to Goal (critically damped, exact).
core::Vec2 SpringPosition(const core::Vec2& V0, const core::Vec2& Goal, f32 HalfLifeSec, f32 TimeSec) noexcept {
    const f32 HalfDamping = HalfLifeToDamping(HalfLifeSec) * 0.5f;
    const core::Vec2 J0 = V0 - Goal;
    const f32 Decay = std::exp(-HalfDamping * TimeSec);
    // Integral of Goal + (J0 + J0 * y * t) e^{-y t} from 0 to t.
    const f32 Y = HalfDamping;
    const f32 IntegralE = (1.0f - Decay) / Y;
    const f32 IntegralTE = (1.0f - Decay * (1.0f + Y * TimeSec)) / (Y * Y);
    return Goal * TimeSec + J0 * IntegralE + J0 * (Y * IntegralTE);
}

}  // namespace

core::Quat BindModelRotation(const asset::SkeletonAssetData& Skeleton, i32 Joint) noexcept {
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    usize Hops = 0;
    while (IsValidJoint(Joint, Skeleton.Joints.size()) && Hops < Skeleton.Joints.size()) {
        Rotation = Skeleton.Joints[static_cast<usize>(Joint)].BindRotation * Rotation;
        Joint = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex;
        ++Hops;
    }
    return core::SafeNormalizeQuat(Rotation);
}

MotionRoot ComputeMotionRoot(const core::Mat4& HipsModelMatrix, const core::Quat& HipsBindModelRotation) noexcept {
    const core::Quat Facing = MatrixRotation(HipsModelMatrix) * glm::inverse(HipsBindModelRotation);
    const core::Vec3 Forward = Facing * core::Vec3{0.0f, 0.0f, 1.0f};
    const core::Vec3 Position = MatrixPosition(HipsModelMatrix);
    MotionRoot Root;
    Root.PositionM = core::Vec3{Position.x, 0.0f, Position.z};
    Root.YawRad = (std::abs(Forward.x) + std::abs(Forward.z) > 1e-5f) ? std::atan2(Forward.x, Forward.z) : 0.0f;
    return Root;
}

MotionDatabase BuildMotionDatabase(
    const asset::SkeletonAssetData& Skeleton,
    const MotionFeatureJoints& Joints,
    std::span<const std::string> ClipPaths,
    std::span<const f32> ClipDurationsSec,
    std::span<const MotionPlaybackVariant> Variants,
    const MotionClipSampler& Sampler,
    const MotionFeatureWeights& Weights,
    f32 SampleRateHz
) {
    MotionDatabase Database;
    Database.SampleRateHz = std::max(1.0f, SampleRateHz);
    const usize JointCount = Skeleton.Joints.size();
    const bool VariantsValid = std::ranges::all_of(Variants, [](const MotionPlaybackVariant& Variant) {
        return std::isfinite(Variant.TimeScale) && std::isfinite(Variant.SpeedScale) && Variant.TimeScale > 0.0f &&
            Variant.SpeedScale > 0.0f;
    });
    if (!IsValidJoint(Joints.Hips, JointCount) || !IsValidJoint(Joints.LeftFoot, JointCount) ||
        !IsValidJoint(Joints.RightFoot, JointCount) || ClipPaths.size() != ClipDurationsSec.size() || !VariantsValid) {
        return Database;
    }
    const std::array<MotionPlaybackVariant, 1> PlainVariant{};
    const std::span<const MotionPlaybackVariant> UsedVariants =
        Variants.empty() ? std::span<const MotionPlaybackVariant>{PlainVariant} : Variants;
    Database.HipsBindModelRotation = BindModelRotation(Skeleton, Joints.Hips);
    Database.ClipPaths.assign(ClipPaths.begin(), ClipPaths.end());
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
            Database.HipsBindModelRotation
        );
        for (const MotionPlaybackVariant& Variant : UsedVariants) {
            const auto DatabaseClip = static_cast<u32>(Database.Clips.size());
            Database.Clips.push_back(
                MotionDatabaseClip{
                    .SourceIndex = static_cast<u32>(Clip),
                    .DurationSec = ClipDurationsSec[Clip],
                    .Variant = Variant,
                }
            );
            const SampledClip Track = ResampleTrack(Source, Variant.TimeScale);
            if (Track.Hips.size() <= HorizonSamples + 1) {
                continue;
            }
            for (usize Sample = 0; Sample + HorizonSamples < Track.Hips.size(); ++Sample) {
                Database.Frames.push_back(
                    MotionDatabaseFrame{
                        .ClipIndex = DatabaseClip,
                        .TimeSec = static_cast<f32>(Sample) * Variant.TimeScale / Database.SampleRateHz,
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
    }
    NormalizeFeatures(Database, Weights);
    return Database;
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
        // Yaw rate decays to zero with a critically damped spring; integrate its angle.
        const f32 Decay = std::exp(-TurnDecay * TimeSec);
        const f32 IntegralE = (1.0f - Decay) / TurnDecay;
        const f32 IntegralTE = (1.0f - Decay * (1.0f + TurnDecay * TimeSec)) / (TurnDecay * TurnDecay);
        const f32 YawRad = YawRateRadPerSec * (IntegralE + TurnDecay * IntegralTE);
        Query.Directions[Point] = core::Vec2{std::sin(YawRad), std::cos(YawRad)};
        Query.PositionsM[Point] = SpringPosition(CurrentVelocityMps, DesiredVelocityMps, VelocityHalfLifeSec, TimeSec);
    }
    return Query;
}

void BuildMotionQuery(
    const MotionDatabase& Database,
    usize CurrentFrameIndex,
    const MotionTrajectoryQuery& Trajectory,
    std::array<f32, MotionFeatureCount>& OutQuery
) {
    OutQuery.fill(0.0f);
    if (CurrentFrameIndex < Database.Frames.size()) {
        const std::span<const f32> Row = Database.Row(CurrentFrameIndex);
        std::ranges::copy(Row.first(MotionFeatureTrajectoryPositionOffset), OutQuery.begin());
    }
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const std::array<f32, 4> Raw{
            Trajectory.PositionsM[Point].x,
            Trajectory.PositionsM[Point].y,
            Trajectory.Directions[Point].x,
            Trajectory.Directions[Point].y,
        };
        const std::array<usize, 4> Columns{
            MotionFeatureTrajectoryPositionOffset + Point * 2,
            MotionFeatureTrajectoryPositionOffset + Point * 2 + 1,
            MotionFeatureTrajectoryDirectionOffset + Point * 2,
            MotionFeatureTrajectoryDirectionOffset + Point * 2 + 1,
        };
        for (usize Item = 0; Item < 4; ++Item) {
            const usize Column = Columns[Item];
            OutQuery[Column] = (Raw[Item] - Database.Offset[Column]) / Database.Scale[Column];
        }
    }
}

f32 MotionFrameCost(const MotionDatabase& Database, std::span<const f32> Query, usize FrameIndex) noexcept {
    if (FrameIndex >= Database.Frames.size() || Query.size() != MotionFeatureCount) {
        return std::numeric_limits<f32>::infinity();
    }
    const f32* Row = Database.Features.data() + FrameIndex * MotionFeatureCount;
    f32 Cost = 0.0f;
    for (usize Column = 0; Column < MotionFeatureCount; ++Column) {
        const f32 Delta = Query[Column] - Row[Column];
        Cost += Delta * Delta;
    }
    return Cost;
}

MotionSearchResult SearchMotionDatabase(
    const MotionDatabase& Database,
    std::span<const f32> Query,
    i64 ExcludeClipIndex,
    f32 ExcludeTimeSec,
    f32 ExcludeWindowSec
) {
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
        // Stop summing once this frame cannot win (the result is the same; most frames end early).
        const f32* Row = Database.Features.data() + Frame * MotionFeatureCount;
        f32 Cost = 0.0f;
        for (usize Column = 0; Column < MotionFeatureCount && Cost < Best.Cost; ++Column) {
            const f32 Delta = Query[Column] - Row[Column];
            Cost += Delta * Delta;
        }
        if (Cost < Best.Cost) {
            Best = MotionSearchResult{.FrameIndex = static_cast<i64>(Frame), .Cost = Cost};
        }
    }
    return Best;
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

void RemoveMotionRoot(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJoint,
    const MotionRoot& Root,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<JointLocalTransform>& InOutLocalPoses
) {
    const usize JointCount = std::min({Skeleton.Joints.size(), ModelMatrices.size(), InOutLocalPoses.size()});
    if (!IsValidJoint(HipsJoint, JointCount)) {
        return;
    }
    const core::Quat UndoYaw = glm::angleAxis(-Root.YawRad, core::Vec3{0.0f, 1.0f, 0.0f});
    const core::Mat4& Hips = ModelMatrices[static_cast<usize>(HipsJoint)];
    const core::Vec3 NewPosition = UndoYaw * (MatrixPosition(Hips) - Root.PositionM);
    const core::Quat NewRotation = UndoYaw * MatrixRotation(Hips);
    const i32 Parent = Skeleton.Joints[static_cast<usize>(HipsJoint)].ParentIndex;
    core::Mat4 ParentModel{1.0f};
    if (IsValidJoint(Parent, JointCount)) {
        ParentModel = ModelMatrices[static_cast<usize>(Parent)];
    }
    const core::Mat4 InverseParent = glm::inverse(ParentModel);
    JointLocalTransform& Local = InOutLocalPoses[static_cast<usize>(HipsJoint)];
    Local.Translation = core::Vec3{InverseParent * core::Vec4{NewPosition, 1.0f}};
    Local.Rotation = core::SafeNormalizeQuat(glm::inverse(MatrixRotation(ParentModel)) * NewRotation);
}

}  // namespace plana::anim
