#include "plana/anim/AnimationGraph.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::anim {

namespace {

void ReadNonNegative(core::JsonObjectReader& Reader, std::string_view Key, f32& InOutValue) {
    Reader.Read(Key, InOutValue);
    if (InOutValue < 0.0f) {
        Reader.Fail(Key, "must be >= 0");
    }
}

void ReadPositive(core::JsonObjectReader& Reader, std::string_view Key, f32& InOutValue) {
    Reader.Read(Key, InOutValue);
    if (InOutValue <= 0.0f) {
        Reader.Fail(Key, "must be > 0");
    }
}

void ReadFraction(core::JsonObjectReader& Reader, std::string_view Key, f32& InOutValue) {
    Reader.Read(Key, InOutValue);
    if (InOutValue < 0.0f || InOutValue > 1.0f) {
        Reader.Fail(Key, "must be from 0 to 1");
    }
}

void ReadPlaybackVariant(core::JsonObjectReader& Reader, MotionPlaybackVariant& Out) {
    ReadPositive(Reader, "PlaybackScale", Out.PlaybackScale);
    ReadPositive(Reader, "TravelSpeedScale", Out.TravelSpeedScale);
}

void ReadClipCosts(core::JsonObjectReader& Reader, MotionMatchingDescription& Out) {
    Reader.ReadObject("ClipCosts", [&Out](core::JsonObjectReader& Costs) {
        Out.ClipCosts.assign(Out.Clips.size(), 0.0f);
        for (const std::string& Clip : Costs.Keys()) {
            f32 Cost = 0.0f;
            ReadNonNegative(Costs, Clip, Cost);
            const auto Found = std::ranges::find(Out.Clips, Clip);
            if (Found == Out.Clips.end()) {
                Costs.Fail(Clip, "must also be in clips");
                return;
            }
            Out.ClipCosts[static_cast<usize>(Found - Out.Clips.begin())] = Cost;
        }
    });
}

void ReadAimClips(core::JsonObjectReader& Reader, MotionMatchingDescription& Out) {
    std::vector<std::string> AimClips;
    Reader.Read("AimClips", AimClips);
    if (AimClips.empty()) {
        return;
    }
    Out.AimClips.assign(Out.Clips.size(), 0);
    for (const std::string& Clip : AimClips) {
        const auto Found = std::ranges::find(Out.Clips, Clip);
        if (Found == Out.Clips.end()) {
            Reader.Fail("AimClips", "every clip must also be in clips");
            return;
        }
        Out.AimClips[static_cast<usize>(Found - Out.Clips.begin())] = 1;
    }
    if (!std::ranges::contains(Out.AimClips, 0)) {
        Reader.Fail("AimClips", "clips needs one that is not an aim clip");
    }
}

void ReadMotionMatching(core::JsonObjectReader& Reader, MotionMatchingDescription& Out) {
    Reader.Read("Clips", Out.Clips);
    Reader.Read("TurnClips", Out.TurnClips);
    if (!std::ranges::all_of(Out.TurnClips, [&Out](const std::string& Clip) {
            return std::ranges::contains(Out.Clips, Clip);
        })) {
        Reader.Fail("TurnClips", "every clip must also be in clips");
    }
    ReadClipCosts(Reader, Out);
    ReadAimClips(Reader, Out);
    Reader.Read("ClipMovesCapsule", Out.ClipMovesCapsule);
    ReadPositive(Reader, "MinSteerSec", Out.MinSteerSec);
    ReadFraction(Reader, "MaxSpeedChangeRatio", Out.MaxSpeedChangeRatio);
    Reader.ReadArray("Variants", Out.Variants, ReadPlaybackVariant);
    Reader.Read("PredictFromIntent", Out.PredictFromIntent);
    Reader.Read("SteadyGaitBlend", Out.SteadyGaitBlend);
    Reader.Read("GaitFromSpeed", Out.GaitFromSpeed);
    Reader.Read("GaitFlightAlsoRuns", Out.GaitFlightAlsoRuns);
    MotionFeatureWeights& Weights = Out.Weights;
    const std::array<std::pair<std::string_view, f32*>, 42> NonNegativeValues{{
        {"SearchIntervalSec", &Out.SearchIntervalSec},
        {"MinCostImprovement", &Out.MinCostImprovement},
        {"UpperBodyPoseJumpHalfLifeSec", &Out.UpperBodyPoseJumpHalfLifeSec},
        {"VelocityHalfLifeSec", &Out.VelocityHalfLifeSec},
        {"TurnHalfLifeSec", &Out.TurnHalfLifeSec},
        {"AccelerationLookaheadSec", &Out.AccelerationLookaheadSec},
        {"RootFollowHalfLifeSec", &Out.RootFollowHalfLifeSec},
        {"RootYawFollowHalfLifeSec", &Out.RootYawFollowHalfLifeSec},
        {"MaxRootOffsetM", &Out.MaxRootOffsetM},
        {"MaxRootYawOffsetDeg", &Out.MaxRootYawOffsetDeg},
        {"TorsoLeadRatio", &Out.TorsoLeadRatio},
        {"MaxTorsoLeadDeg", &Out.MaxTorsoLeadDeg},
        {"RootPullRatio", &Out.RootPullRatio},
        {"IdlePullSpeedMps", &Out.IdlePullSpeedMps},
        {"IdleYawPullDegPerSec", &Out.IdleYawPullDegPerSec},
        {"RunSpeedMps", &Out.RunSpeedMps},
        {"GaitMismatchCost", &Out.GaitMismatchCost},
        {"ActivityMismatchCost", &Out.ActivityMismatchCost},
        {"MinRemainingSec", &Out.MinRemainingSec},
        {"TurnClipMinDeg", &Out.TurnClipMinDeg},
        {"SteadyGaitHoldSec", &Out.SteadyGaitHoldSec},
        {"SteadyGaitMaxTurnDeg", &Out.SteadyGaitMaxTurnDeg},
        {"SteadyGaitMaxRootOffsetM", &Out.SteadyGaitMaxRootOffsetM},
        {"FootPositionWeight", &Weights.FootPositionWeight},
        {"FootVelocityWeight", &Weights.FootVelocityWeight},
        {"HipsVelocityWeight", &Weights.HipsVelocityWeight},
        {"TrajectoryPositionWeight", &Weights.TrajectoryPositionWeight},
        {"TrajectoryDirectionWeight", &Weights.TrajectoryDirectionWeight},
        {"PastTrajectoryWeight", &Weights.PastTrajectoryWeight},
        {"StandingSpeedMps", &Out.Activities.StandingSpeedMps},
        {"ActivityWindowSec", &Out.Activities.WindowSec},
        {"StartingSpeedRatio", &Out.Activities.StartingSpeedRatio},
        {"RestingTravelM", &Out.RestingTravelM},
        {"FootstepMarginM", &Out.FootstepMarginM},
        {"SteerDegPerSec", &Out.SteerDegPerSec},
        {"StandingSteerRatio", &Out.StandingSteerRatio},
        {"MissGoalCost", &Out.Arrival.MissCost},
        {"SteerCostPerDeg", &Out.Arrival.SteerCostPerDeg},
        {"LeaveArrivingClipCost", &Out.Arrival.LeaveCost},
        {"MaxGoalTurnErrorDeg", &Out.Arrival.MaxTurnErrorDeg},
        {"MinGoalSpeedRatio", &Out.Arrival.MinSpeedRatio},
        {"MaxGoalSpeedRatio", &Out.Arrival.MaxSpeedRatio},
    }};
    for (const auto& [Key, Value] : NonNegativeValues) {
        ReadNonNegative(Reader, Key, *Value);
    }
}

void ReadTurnAround(core::JsonObjectReader& Reader, TurnAroundDescription& Out) {
    Reader.Read("Clips", Out.Clips);
    Reader.Read("RunClips", Out.RunClips);
    Reader.Read("RunSpeedMps", Out.RunSpeedMps);
    Reader.Read("DurationSec", Out.DurationSec);
    if (Out.DurationSec < 0.05f) {
        Reader.Fail("DurationSec", "must be >= 0.05");
    }
    ReadNonNegative(Reader, "MinSpeedMps", Out.MinSpeedMps);
    ReadPositive(Reader, "MinAngleDeg", Out.MinAngleDeg.Value);
    ReadNonNegative(Reader, "BlendHalfLifeSec", Out.BlendHalfLifeSec);
    ReadPositive(Reader, "EntryWindowSec", Out.EntryWindowSec);
    ReadPositive(Reader, "CancelAngleDeg", Out.CancelAngleDeg.Value);
    ReadPositive(Reader, "ContactSpeedMps", Out.ContactSpeedMps);
    ReadPositive(Reader, "ContactHeightM", Out.ContactHeightM);
    ReadPositive(Reader, "StrideReturnSec", Out.StrideReturnSec);
}

void ReadBlendSample(core::JsonObjectReader& Reader, BlendSpaceSample2D& Out) {
    Reader.ReadRequired("Clip", Out.ClipPath);
    Reader.Read("Velocity", Out.VelocityLocal);
    Reader.Read("PlaybackScale", Out.PlaybackScale);
}

void ReadNotify(core::JsonObjectReader& Reader, AnimationNotifyTriggerDescription& Out) {
    Reader.ReadRequired("Event", Out.EventName);
    ReadFraction(Reader, "Phase", Out.NormalizedPhase);
    ReadNonNegative(Reader, "MinSpeedMps", Out.MinSpeedMps);
    std::string Foot;
    Reader.Read("Foot", Foot);
    if (Foot == "left") {
        Out.Foot = AnimationNotifyFoot::Left;
    } else if (Foot == "right") {
        Out.Foot = AnimationNotifyFoot::Right;
    } else if (!Foot.empty()) {
        Reader.Fail("Foot", "must be left or right");
    }
}

void ReadState(core::JsonObjectReader& Reader, AnimationStateClipDescription& Out) {
    Reader.ReadRequired("Clip", Out.ClipPath);
    Reader.Read("Looping", Out.Looping);
    Reader.Read("ExtractRootMotion", Out.ExtractRootMotion);
    Reader.Read("OnFinish", Out.OnFinishState);
    ReadNonNegative(Reader, "EnterHalfLifeSec", Out.EnterHalfLifeSec);
    Reader.Read("MovingClips", Out.MovingClips);
    Reader.Read("MovingSpeedMps", Out.MovingSpeedMps);
    ReadNonNegative(Reader, "FallStartSec", Out.FallStartSec);

    Reader.Read("AirClip", Out.AirClipPath);
    Reader.Read("MovingAirClips", Out.MovingAirClips);
    ReadNonNegative(Reader, "AirStartSec", Out.AirStartSec);
    ReadPositive(Reader, "AirBlendSec", Out.AirBlendSec);
    Reader.Read("AirRiseSpeedMps", Out.AirRiseSpeedMps);
    Reader.Read("AirFallSpeedMps", Out.AirFallSpeedMps);
    if (Out.AirRiseSpeedMps <= 0.0f || Out.AirFallSpeedMps <= 0.0f) {
        Reader.Fail("AirRiseSpeedMps", "AirRiseSpeedMps and AirFallSpeedMps must be > 0");
    }
    const usize MovingCount = Out.MovingClips.size();
    if (!Out.MovingAirClips.empty() && (!Out.AirClipPath.IsSet() || Out.MovingAirClips.size() != MovingCount)) {
        Reader.Fail("MovingAirClips", "needs AirClip and one entry for each of MovingClips");
    }

    Reader.Read("LandClip", Out.LandClipPath);
    Reader.Read("MovingLandClips", Out.MovingLandClips);
    ReadNonNegative(Reader, "LandContactSec", Out.LandContactSec);
    ReadPositive(Reader, "LandBlendOutSec", Out.LandBlendOutSec);
    if (!Out.MovingLandClips.empty() && (!Out.LandClipPath.IsSet() || Out.MovingLandClips.size() != MovingCount)) {
        Reader.Fail("MovingLandClips", "needs LandClip and one entry for each of MovingClips");
    }
}

void ReadUpperBodyLayer(core::JsonObjectReader& Reader, AnimationUpperLayerDescription& Out) {
    Reader.ReadRequired("Clip", Out.ClipPath);
    Reader.Read("Additive", Out.Additive);
    Reader.Read("Looping", Out.Looping);
    ReadFraction(Reader, "SpineFeather", Out.SpineFeatherWeight);
    ReadFraction(Reader, "ChestFeather", Out.ChestFeatherWeight);
}

}  // namespace

core::Result<AnimationGraph> ParseAnimationGraph(const core::Json& Root) {
    core::JsonObjectReader Reader(Root, "");
    AnimationGraph Parsed{};
    i64 SchemaVersion = 1;
    Reader.Read("SchemaVersion", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("SchemaVersion", "must be 1");
    }
    ReadNonNegative(Reader, "BlendWeightHalfLifeSec", Parsed.BlendWeightHalfLifeSec);
    ReadNonNegative(Reader, "FirstStepTurnDeg", Parsed.FirstStepTurnDeg.Value);
    Reader.ReadArray("LocomotionBlendSpace2d", Parsed.LocomotionSamples2D, ReadBlendSample);
    Reader.ReadArray("LocomotionNotifies", Parsed.LocomotionNotifies, ReadNotify);
    Reader.ReadObject("States", [&Parsed](core::JsonObjectReader& States) {
        for (const std::string& Name : States.Keys()) {
            AnimationStateClipDescription& State = Parsed.StateClips[core::StringId::FromText(Name)];
            States.ReadObject(Name, [&State, &States](core::JsonObjectReader& StateReader) {
                ReadState(StateReader, State);
                if (!State.OnFinishState.IsEmpty() && !States.Has(State.OnFinishState.GetText())) {
                    StateReader.Fail("OnFinish", "must be a state of this graph (leave it out to end the action)");
                }
            });
        }
    });
    Reader.ReadObject("UpperBodyLayers", [&Parsed](core::JsonObjectReader& Layers) {
        for (const std::string& Name : Layers.Keys()) {
            AnimationUpperLayerDescription& Layer = Parsed.UpperBodyLayers[core::StringId::FromText(Name)];
            Layer.Name = core::StringId::FromText(Name);
            Layers.ReadObject(Name, [&Layer](core::JsonObjectReader& LayerReader) {
                ReadUpperBodyLayer(LayerReader, Layer);
            });
        }
    });
    Reader.ReadObject("MotionMatching", [&Parsed](core::JsonObjectReader& MotionMatching) {
        ReadMotionMatching(MotionMatching, Parsed.MotionMatching);
    });
    Reader.ReadObject("TurnAround", [&Parsed](core::JsonObjectReader& TurnAround) {
        ReadTurnAround(TurnAround, Parsed.TurnAround);
    });
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Parsed;
}

core::Result<AnimationGraph> AnimationGraphFormat::Parse(const core::Json& Root, std::string_view Path) {
    core::Result<AnimationGraph> Graph = ParseAnimationGraph(Root);
    if (!Graph) {
        return core::Fail(Graph.error().WithContext(Path));
    }
    return Graph;
}

void AnimationGraphFormat::Inspect(const Document& Graph, core::Json& Out) {
    const auto SortedNames = [](const auto& NamedMap) {
        std::vector<std::string_view> Names;
        Names.reserve(NamedMap.size());
        for (const auto& [Key, Description] : NamedMap) {
            Names.push_back(Key.GetText());
        }
        std::ranges::sort(Names);
        core::Json Array = core::Json::MakeArray();
        for (const std::string_view Text : Names) {
            Array.PushBack(std::string(Text));
        }
        return Array;
    };
    core::Json States = SortedNames(Graph.StateClips);
    core::Json Layers = SortedNames(Graph.UpperBodyLayers);
    Out["Locomotion"] = Graph.MotionMatching.IsEnabled() ? "motion_matching" : "blend_space";
    Out["States"] = std::move(States);
    Out["UpperBodyLayers"] = std::move(Layers);
}

void EvaluateBlendSpace2DWeights(
    std::span<const BlendSpaceSample2D> Samples,
    const core::Vec2& QueryVelocityLocal,
    std::vector<f32>& OutWeights
) {
    const usize Count = Samples.size();
    OutWeights.assign(Count, 0.0f);
    if (Count == 0) {
        return;
    }
    if (Count == 1) {
        OutWeights[0] = 1.0f;
        return;
    }

    f32 WeightSum = 0.0f;
    for (usize IndexI = 0; IndexI < Count; ++IndexI) {
        const core::Vec2 Pi = Samples[IndexI].VelocityLocal;
        const core::Vec2 Qi = QueryVelocityLocal - Pi;
        f32 MinInfluence = 1.0f;
        for (usize IndexJ = 0; IndexJ < Count; ++IndexJ) {
            if (IndexI == IndexJ) {
                continue;
            }
            const core::Vec2 Edge = Samples[IndexJ].VelocityLocal - Pi;
            const f32 EdgeLengthSquared = glm::dot(Edge, Edge);
            if (EdgeLengthSquared <= 1e-6f) {
                continue;
            }
            const f32 Influence = 1.0f - (glm::dot(Qi, Edge) / EdgeLengthSquared);
            MinInfluence = std::min(MinInfluence, Influence);
            if (MinInfluence <= 0.0f) {
                MinInfluence = 0.0f;
                break;
            }
        }
        OutWeights[IndexI] = std::max(0.0f, MinInfluence);
        WeightSum += OutWeights[IndexI];
    }

    if (WeightSum > 1e-6f) {
        const f32 InverseSum = 1.0f / WeightSum;
        for (f32& Value : OutWeights) {
            Value *= InverseSum;
        }
    } else {
        usize BestIndex = 0;
        f32 BestDistanceSquared = 1e30f;
        for (usize Index = 0; Index < Count; ++Index) {
            const core::Vec2 Diff = QueryVelocityLocal - Samples[Index].VelocityLocal;
            const f32 DistanceSquared = glm::dot(Diff, Diff);
            if (DistanceSquared < BestDistanceSquared) {
                BestDistanceSquared = DistanceSquared;
                BestIndex = Index;
            }
        }
        OutWeights[BestIndex] = 1.0f;
    }
}

void BuildUpperBodyBoneMask(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* OptionalAvatar,
    f32 SpineFeather,
    f32 ChestFeather,
    std::vector<f32>& OutMask
) {
    const usize JointCount = Skeleton.Joints.size();
    OutMask.assign(JointCount, 0.0f);
    if (JointCount == 0) {
        return;
    }

    const f32 SpineWeight = std::clamp(SpineFeather, 0.0f, 1.0f);
    const f32 ChestWeight = std::clamp(ChestFeather, 0.0f, 1.0f);
    const auto WeightOfBone = [SpineWeight, ChestWeight](asset::HumanoidBoneId Bone) {
        if (Bone == asset::HumanoidBoneId::Spine) {
            return SpineWeight;
        }
        if (Bone == asset::HumanoidBoneId::Chest) {
            return ChestWeight;
        }
        return asset::IsUpperBodyHumanoidBone(Bone) ? 1.0f : 0.0f;
    };
    i32 SpineByName = Skeleton.FindJointIndexByName("Spine");
    if (SpineByName < 0) {
        SpineByName = Skeleton.FindJointIndexByName("spine");
    }

    // A joint that is no humanoid bone itself takes the weight of the nearest one above it.
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        i32 Cursor = static_cast<i32>(JIndex);
        while (IsValidJointIndex(Cursor, JointCount)) {
            const asset::HumanoidBoneId Bone = OptionalAvatar != nullptr
                ? OptionalAvatar->FindBoneByJointIndex(static_cast<u32>(Cursor))
                : asset::HumanoidBoneId::Invalid;
            if (Bone != asset::HumanoidBoneId::Invalid) {
                OutMask[JIndex] = WeightOfBone(Bone);
                break;
            }
            if (Cursor == SpineByName) {
                OutMask[JIndex] = std::cmp_equal(Cursor, JIndex) ? SpineWeight : 1.0f;
                break;
            }
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
    }
}

void ApplyUpperBodyLayerBlend(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LayerPose,
    std::span<const f32> BoneMask,
    f32 LayerWeight,
    bool Additive,
    std::vector<JointLocalTransform>& InOutBasePose,
    std::span<const JointLocalTransform> OptionalAdditiveRefPose
) {
    const f32 GlobalW = std::clamp(LayerWeight, 0.0f, 1.0f);
    if (GlobalW <= 1e-4f) {
        return;
    }
    const usize Count = std::min({Skeleton.Joints.size(), LayerPose.size(), BoneMask.size(), InOutBasePose.size()});
    const core::Quat IdentityQ{1.0f, 0.0f, 0.0f, 0.0f};

    for (usize JIndex = 0; JIndex < Count; ++JIndex) {
        const f32 JointW = std::clamp(BoneMask[JIndex] * GlobalW, 0.0f, 1.0f);
        if (JointW <= 1e-4f) {
            continue;
        }
        if (Additive) {
            const bool HasRef = JIndex < OptionalAdditiveRefPose.size();
            const core::Vec3 RefT =
                HasRef ? OptionalAdditiveRefPose[JIndex].Translation : Skeleton.Joints[JIndex].BindTranslation;
            const core::Quat RefR =
                HasRef ? OptionalAdditiveRefPose[JIndex].Rotation : Skeleton.Joints[JIndex].BindRotation;
            const core::Vec3 DeltaT = (LayerPose[JIndex].Translation - RefT) * JointW;
            const core::Quat RawDeltaR = glm::normalize(glm::inverse(RefR) * LayerPose[JIndex].Rotation);
            const core::Quat WeightedDeltaR = core::SlerpShortest(IdentityQ, RawDeltaR, JointW);
            InOutBasePose[JIndex].Translation += DeltaT;
            InOutBasePose[JIndex].Rotation = glm::normalize(InOutBasePose[JIndex].Rotation * WeightedDeltaR);
        } else {
            InOutBasePose[JIndex].Translation =
                glm::mix(InOutBasePose[JIndex].Translation, LayerPose[JIndex].Translation, JointW);
            InOutBasePose[JIndex].Rotation =
                core::SlerpShortest(InOutBasePose[JIndex].Rotation, LayerPose[JIndex].Rotation, JointW);
            InOutBasePose[JIndex].Scale = glm::mix(InOutBasePose[JIndex].Scale, LayerPose[JIndex].Scale, JointW);
        }
    }
}

}  // namespace plana::anim
