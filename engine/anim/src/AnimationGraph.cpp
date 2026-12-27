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
    ReadPositive(Reader, "playback_scale", Out.PlaybackScale);
    ReadPositive(Reader, "travel_speed_scale", Out.TravelSpeedScale);
}

void ReadClipCosts(core::JsonObjectReader& Reader, MotionMatchingDescription& Out) {
    Reader.ReadObject("clip_costs", [&Out](core::JsonObjectReader& Costs) {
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
    Reader.Read("aim_clips", AimClips);
    if (AimClips.empty()) {
        return;
    }
    Out.AimClips.assign(Out.Clips.size(), 0);
    for (const std::string& Clip : AimClips) {
        const auto Found = std::ranges::find(Out.Clips, Clip);
        if (Found == Out.Clips.end()) {
            Reader.Fail("aim_clips", "every clip must also be in clips");
            return;
        }
        Out.AimClips[static_cast<usize>(Found - Out.Clips.begin())] = 1;
    }
    if (!std::ranges::contains(Out.AimClips, 0)) {
        Reader.Fail("aim_clips", "clips needs one that is not an aim clip");
    }
}

void ReadMotionMatching(core::JsonObjectReader& Reader, MotionMatchingDescription& Out) {
    Reader.Read("clips", Out.Clips);
    Reader.Read("turn_clips", Out.TurnClips);
    if (!std::ranges::all_of(Out.TurnClips, [&Out](const std::string& Clip) {
            return std::ranges::contains(Out.Clips, Clip);
        })) {
        Reader.Fail("turn_clips", "every clip must also be in clips");
    }
    ReadClipCosts(Reader, Out);
    ReadAimClips(Reader, Out);
    Reader.Read("clip_moves_capsule", Out.ClipMovesCapsule);
    ReadPositive(Reader, "min_steer_sec", Out.MinSteerSec);
    ReadFraction(Reader, "max_speed_change_ratio", Out.MaxSpeedChangeRatio);
    Reader.ReadArray("variants", Out.Variants, ReadPlaybackVariant);
    Reader.Read("predict_from_intent", Out.PredictFromIntent);
    Reader.Read("steady_gait_blend", Out.SteadyGaitBlend);
    Reader.Read("gait_from_speed", Out.GaitFromSpeed);
    Reader.Read("gait_flight_also_runs", Out.GaitFlightAlsoRuns);
    MotionFeatureWeights& Weights = Out.Weights;
    const std::array<std::pair<std::string_view, f32*>, 42> NonNegativeValues{{
        {"search_interval_sec", &Out.SearchIntervalSec},
        {"min_cost_improvement", &Out.MinCostImprovement},
        {"upper_body_pose_jump_half_life_sec", &Out.UpperBodyPoseJumpHalfLifeSec},
        {"velocity_half_life_sec", &Out.VelocityHalfLifeSec},
        {"turn_half_life_sec", &Out.TurnHalfLifeSec},
        {"acceleration_lookahead_sec", &Out.AccelerationLookaheadSec},
        {"root_follow_half_life_sec", &Out.RootFollowHalfLifeSec},
        {"root_yaw_follow_half_life_sec", &Out.RootYawFollowHalfLifeSec},
        {"max_root_offset_m", &Out.MaxRootOffsetM},
        {"max_root_yaw_offset_deg", &Out.MaxRootYawOffsetDeg},
        {"torso_lead_ratio", &Out.TorsoLeadRatio},
        {"max_torso_lead_deg", &Out.MaxTorsoLeadDeg},
        {"root_pull_ratio", &Out.RootPullRatio},
        {"idle_pull_speed_mps", &Out.IdlePullSpeedMps},
        {"idle_yaw_pull_deg_per_sec", &Out.IdleYawPullDegPerSec},
        {"run_speed_mps", &Out.RunSpeedMps},
        {"gait_mismatch_cost", &Out.GaitMismatchCost},
        {"activity_mismatch_cost", &Out.ActivityMismatchCost},
        {"min_remaining_sec", &Out.MinRemainingSec},
        {"turn_clip_min_deg", &Out.TurnClipMinDeg},
        {"steady_gait_hold_sec", &Out.SteadyGaitHoldSec},
        {"steady_gait_max_turn_deg", &Out.SteadyGaitMaxTurnDeg},
        {"steady_gait_max_root_offset_m", &Out.SteadyGaitMaxRootOffsetM},
        {"foot_position_weight", &Weights.FootPositionWeight},
        {"foot_velocity_weight", &Weights.FootVelocityWeight},
        {"hips_velocity_weight", &Weights.HipsVelocityWeight},
        {"trajectory_position_weight", &Weights.TrajectoryPositionWeight},
        {"trajectory_direction_weight", &Weights.TrajectoryDirectionWeight},
        {"past_trajectory_weight", &Weights.PastTrajectoryWeight},
        {"standing_speed_mps", &Out.Activities.StandingSpeedMps},
        {"activity_window_sec", &Out.Activities.WindowSec},
        {"starting_speed_ratio", &Out.Activities.StartingSpeedRatio},
        {"resting_travel_m", &Out.RestingTravelM},
        {"footstep_margin_m", &Out.FootstepMarginM},
        {"steer_deg_per_sec", &Out.SteerDegPerSec},
        {"standing_steer_ratio", &Out.StandingSteerRatio},
        {"miss_goal_cost", &Out.Arrival.MissCost},
        {"steer_cost_per_deg", &Out.Arrival.SteerCostPerDeg},
        {"leave_arriving_clip_cost", &Out.Arrival.LeaveCost},
        {"max_goal_turn_error_deg", &Out.Arrival.MaxTurnErrorDeg},
        {"min_goal_speed_ratio", &Out.Arrival.MinSpeedRatio},
        {"max_goal_speed_ratio", &Out.Arrival.MaxSpeedRatio},
    }};
    for (const auto& [Key, Value] : NonNegativeValues) {
        ReadNonNegative(Reader, Key, *Value);
    }
}

void ReadTurnAround(core::JsonObjectReader& Reader, TurnAroundDescription& Out) {
    Reader.Read("clips", Out.Clips);
    Reader.Read("run_clips", Out.RunClips);
    Reader.Read("run_speed_mps", Out.RunSpeedMps);
    Reader.Read("duration_sec", Out.DurationSec);
    if (Out.DurationSec < 0.05f) {
        Reader.Fail("duration_sec", "must be >= 0.05");
    }
    ReadNonNegative(Reader, "min_speed_mps", Out.MinSpeedMps);
    ReadPositive(Reader, "min_angle_deg", Out.MinAngleDeg.Value);
    ReadNonNegative(Reader, "blend_half_life_sec", Out.BlendHalfLifeSec);
    ReadPositive(Reader, "entry_window_sec", Out.EntryWindowSec);
    ReadPositive(Reader, "cancel_angle_deg", Out.CancelAngleDeg.Value);
    ReadPositive(Reader, "contact_speed_mps", Out.ContactSpeedMps);
    ReadPositive(Reader, "contact_height_m", Out.ContactHeightM);
    ReadPositive(Reader, "stride_return_sec", Out.StrideReturnSec);
}

void ReadBlendSample(core::JsonObjectReader& Reader, BlendSpaceSample2D& Out) {
    Reader.ReadRequired("clip", Out.ClipPath);
    Reader.Read("velocity", Out.VelocityLocal);
    Reader.Read("playback_scale", Out.PlaybackScale);
}

void ReadNotify(core::JsonObjectReader& Reader, AnimationNotifyTriggerDescription& Out) {
    Reader.ReadRequired("event", Out.EventName);
    ReadFraction(Reader, "phase", Out.NormalizedPhase);
    ReadNonNegative(Reader, "min_speed_mps", Out.MinSpeedMps);
    std::string Foot;
    Reader.Read("foot", Foot);
    if (Foot == "left") {
        Out.Foot = AnimationNotifyFoot::Left;
    } else if (Foot == "right") {
        Out.Foot = AnimationNotifyFoot::Right;
    } else if (!Foot.empty()) {
        Reader.Fail("foot", "must be left or right");
    }
}

void ReadState(core::JsonObjectReader& Reader, AnimationStateClipDescription& Out) {
    Reader.ReadRequired("clip", Out.ClipPath);
    Reader.Read("looping", Out.Looping);
    Reader.Read("extract_root_motion", Out.ExtractRootMotion);
    Reader.Read("on_finish", Out.OnFinishState);
    ReadNonNegative(Reader, "enter_half_life_sec", Out.EnterHalfLifeSec);
    Reader.Read("moving_clips", Out.MovingClips);
    Reader.Read("moving_speed_mps", Out.MovingSpeedMps);
    ReadNonNegative(Reader, "fall_start_sec", Out.FallStartSec);

    Reader.Read("air_clip", Out.AirClipPath);
    Reader.Read("moving_air_clips", Out.MovingAirClips);
    ReadNonNegative(Reader, "air_start_sec", Out.AirStartSec);
    ReadPositive(Reader, "air_blend_sec", Out.AirBlendSec);
    Reader.Read("air_rise_speed_mps", Out.AirRiseSpeedMps);
    Reader.Read("air_fall_speed_mps", Out.AirFallSpeedMps);
    if (Out.AirRiseSpeedMps <= 0.0f || Out.AirFallSpeedMps <= 0.0f) {
        Reader.Fail("air_rise_speed_mps", "air_rise_speed_mps and air_fall_speed_mps must be > 0");
    }
    const usize MovingCount = Out.MovingClips.size();
    if (!Out.MovingAirClips.empty() && (!Out.AirClipPath.IsSet() || Out.MovingAirClips.size() != MovingCount)) {
        Reader.Fail("moving_air_clips", "needs air_clip and one entry for each of moving_clips");
    }

    Reader.Read("land_clip", Out.LandClipPath);
    Reader.Read("moving_land_clips", Out.MovingLandClips);
    ReadNonNegative(Reader, "land_contact_sec", Out.LandContactSec);
    ReadPositive(Reader, "land_blend_out_sec", Out.LandBlendOutSec);
    if (!Out.MovingLandClips.empty() && (!Out.LandClipPath.IsSet() || Out.MovingLandClips.size() != MovingCount)) {
        Reader.Fail("moving_land_clips", "needs land_clip and one entry for each of moving_clips");
    }
}

void ReadUpperBodyLayer(core::JsonObjectReader& Reader, AnimationUpperLayerDescription& Out) {
    Reader.ReadRequired("clip", Out.ClipPath);
    Reader.Read("additive", Out.Additive);
    Reader.Read("looping", Out.Looping);
    ReadFraction(Reader, "spine_feather", Out.SpineFeatherWeight);
    ReadFraction(Reader, "chest_feather", Out.ChestFeatherWeight);
}

}  // namespace

core::Result<AnimationGraph> ParseAnimationGraph(const core::Json& Root) {
    core::JsonObjectReader Reader(Root, "");
    AnimationGraph Parsed{};
    i64 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    ReadNonNegative(Reader, "blend_weight_half_life_sec", Parsed.BlendWeightHalfLifeSec);
    ReadNonNegative(Reader, "first_step_turn_deg", Parsed.FirstStepTurnDeg.Value);
    Reader.ReadArray("locomotion_blend_space_2d", Parsed.LocomotionSamples2D, ReadBlendSample);
    Reader.ReadArray("locomotion_notifies", Parsed.LocomotionNotifies, ReadNotify);
    Reader.ReadObject("states", [&Parsed](core::JsonObjectReader& States) {
        for (const std::string& Name : States.Keys()) {
            AnimationStateClipDescription& State = Parsed.StateClips[core::StringId::FromText(Name)];
            States.ReadObject(Name, [&State, &States](core::JsonObjectReader& StateReader) {
                ReadState(StateReader, State);
                if (!State.OnFinishState.IsEmpty() && !States.Has(State.OnFinishState.GetText())) {
                    StateReader.Fail("on_finish", "must be a state of this graph (leave it out to end the action)");
                }
            });
        }
    });
    Reader.ReadObject("upper_body_layers", [&Parsed](core::JsonObjectReader& Layers) {
        for (const std::string& Name : Layers.Keys()) {
            AnimationUpperLayerDescription& Layer = Parsed.UpperBodyLayers[core::StringId::FromText(Name)];
            Layer.Name = core::StringId::FromText(Name);
            Layers.ReadObject(Name, [&Layer](core::JsonObjectReader& LayerReader) {
                ReadUpperBodyLayer(LayerReader, Layer);
            });
        }
    });
    Reader.ReadObject("motion_matching", [&Parsed](core::JsonObjectReader& MotionMatching) {
        ReadMotionMatching(MotionMatching, Parsed.MotionMatching);
    });
    Reader.ReadObject("turn_around", [&Parsed](core::JsonObjectReader& TurnAround) {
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
    Out["locomotion"] = Graph.MotionMatching.IsEnabled() ? "motion_matching" : "blend_space";
    Out["states"] = std::move(States);
    Out["upper_body_layers"] = std::move(Layers);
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
