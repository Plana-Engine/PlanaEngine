#include "plana/anim/AnimationGraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::anim {

namespace {

core::Json SerializeMotionMatching(const MotionMatchingDescription& Description) {
    core::Json Variants = core::Json::MakeArray();
    for (const MotionPlaybackVariant& Variant : Description.Variants) {
        Variants.PushBack({{"time_scale", Variant.TimeScale}, {"speed_scale", Variant.SpeedScale}});
    }
    return core::Json{
        {"clips", Description.Clips},
        {"turn_clips", Description.TurnClips},
        {"turn_clip_min_deg", Description.TurnClipMinDeg},
        {"variants", Variants},
        {"search_interval_sec", Description.SearchIntervalSec},
        {"min_cost_improvement", Description.MinCostImprovement},
        {"upper_body_jump_half_life_sec", Description.UpperBodyJumpHalfLifeSec},
        {"velocity_half_life_sec", Description.VelocityHalfLifeSec},
        {"turn_half_life_sec", Description.TurnHalfLifeSec},
        {"acceleration_lookahead_sec", Description.AccelerationLookaheadSec},
        {"root_follow_half_life_sec", Description.RootFollowHalfLifeSec},
        {"root_yaw_follow_half_life_sec", Description.RootYawFollowHalfLifeSec},
        {"max_root_offset_m", Description.MaxRootOffsetM},
        {"max_root_yaw_offset_deg", Description.MaxRootYawOffsetDeg},
        {"torso_lead_ratio", Description.TorsoLeadRatio},
        {"max_torso_lead_deg", Description.MaxTorsoLeadDeg},
        {"root_pull_ratio", Description.RootPullRatio},
        {"idle_pull_speed_mps", Description.IdlePullSpeedMps},
        {"idle_yaw_pull_deg_per_sec", Description.IdleYawPullDegPerSec},
        {"run_speed_mps", Description.RunSpeedMps},
        {"predict_from_intent", Description.PredictFromIntent},
        {"gait_mismatch_cost", Description.GaitMismatchCost},
        {"gait_from_speed", Description.GaitFromSpeed},
        {"gait_flight_also_runs", Description.GaitFlightAlsoRuns},
        {"min_remaining_sec", Description.MinRemainingSec},
        {"phase_mismatch_cost", Description.PhaseMismatchCost},
        {"steady_gait_blend", Description.SteadyGaitBlend},
        {"steady_gait_hold_sec", Description.SteadyGaitHoldSec},
        {"steady_gait_turn_deg", Description.SteadyGaitTurnDeg},
        {"steady_gait_root_offset_m", Description.SteadyGaitRootOffsetM},
        {"foot_position_weight", Description.Weights.FootPositionWeight},
        {"foot_velocity_weight", Description.Weights.FootVelocityWeight},
        {"hips_velocity_weight", Description.Weights.HipsVelocityWeight},
        {"trajectory_position_weight", Description.Weights.TrajectoryPositionWeight},
        {"trajectory_direction_weight", Description.Weights.TrajectoryDirectionWeight},
        {"past_trajectory_weight", Description.Weights.PastTrajectoryWeight},
    };
}

core::Result<MotionMatchingDescription> ParseMotionMatching(const core::Json& Object, const std::string& Path) {
    core::JsonObjectReader Reader(Object, Path);
    MotionMatchingDescription Parsed{};
    Reader.Read("clips", Parsed.Clips);
    Reader.Read("turn_clips", Parsed.TurnClips);
    if (!std::ranges::all_of(Parsed.TurnClips, [&](const std::string& Clip) {
            return std::ranges::find(Parsed.Clips, Clip) != Parsed.Clips.end();
        })) {
        Reader.Fail("turn_clips", "every clip must also be in clips");
    }
    if (const core::Json* Variants = Reader.Find("variants")) {
        if (!Variants->IsArray()) {
            Reader.Fail("variants", "must be an array");
        } else {
            for (usize Index = 0; Index < Variants->Size(); ++Index) {
                core::JsonObjectReader VariantReader(
                    Variants->Elements()[Index],
                    std::format("{}.variants[{}]", Path, Index)
                );
                MotionPlaybackVariant Variant{};
                VariantReader.Read("time_scale", Variant.TimeScale);
                VariantReader.Read("speed_scale", Variant.SpeedScale);
                if (Variant.TimeScale <= 0.0f || Variant.SpeedScale <= 0.0f) {
                    VariantReader.Fail("time_scale", "time_scale and speed_scale must be > 0");
                }
                if (core::Result<void> Read = VariantReader.Finish(); !Read) {
                    return core::Fail(std::move(Read).error());
                }
                Parsed.Variants.push_back(Variant);
            }
        }
    }
    Reader.Read("predict_from_intent", Parsed.PredictFromIntent);
    Reader.Read("steady_gait_blend", Parsed.SteadyGaitBlend);
    Reader.Read("gait_from_speed", Parsed.GaitFromSpeed);
    Reader.Read("gait_flight_also_runs", Parsed.GaitFlightAlsoRuns);
    MotionFeatureWeights& Weights = Parsed.Weights;
    const std::array<std::pair<std::string_view, f32*>, 29> NonNegativeValues{{
        {"search_interval_sec", &Parsed.SearchIntervalSec},
        {"min_cost_improvement", &Parsed.MinCostImprovement},
        {"upper_body_jump_half_life_sec", &Parsed.UpperBodyJumpHalfLifeSec},
        {"velocity_half_life_sec", &Parsed.VelocityHalfLifeSec},
        {"turn_half_life_sec", &Parsed.TurnHalfLifeSec},
        {"acceleration_lookahead_sec", &Parsed.AccelerationLookaheadSec},
        {"root_follow_half_life_sec", &Parsed.RootFollowHalfLifeSec},
        {"root_yaw_follow_half_life_sec", &Parsed.RootYawFollowHalfLifeSec},
        {"max_root_offset_m", &Parsed.MaxRootOffsetM},
        {"max_root_yaw_offset_deg", &Parsed.MaxRootYawOffsetDeg},
        {"torso_lead_ratio", &Parsed.TorsoLeadRatio},
        {"max_torso_lead_deg", &Parsed.MaxTorsoLeadDeg},
        {"root_pull_ratio", &Parsed.RootPullRatio},
        {"idle_pull_speed_mps", &Parsed.IdlePullSpeedMps},
        {"idle_yaw_pull_deg_per_sec", &Parsed.IdleYawPullDegPerSec},
        {"run_speed_mps", &Parsed.RunSpeedMps},
        {"gait_mismatch_cost", &Parsed.GaitMismatchCost},
        {"phase_mismatch_cost", &Parsed.PhaseMismatchCost},
        {"min_remaining_sec", &Parsed.MinRemainingSec},
        {"turn_clip_min_deg", &Parsed.TurnClipMinDeg},
        {"steady_gait_hold_sec", &Parsed.SteadyGaitHoldSec},
        {"steady_gait_turn_deg", &Parsed.SteadyGaitTurnDeg},
        {"steady_gait_root_offset_m", &Parsed.SteadyGaitRootOffsetM},
        {"foot_position_weight", &Weights.FootPositionWeight},
        {"foot_velocity_weight", &Weights.FootVelocityWeight},
        {"hips_velocity_weight", &Weights.HipsVelocityWeight},
        {"trajectory_position_weight", &Weights.TrajectoryPositionWeight},
        {"trajectory_direction_weight", &Weights.TrajectoryDirectionWeight},
        {"past_trajectory_weight", &Weights.PastTrajectoryWeight},
    }};
    for (const auto& [Key, Value] : NonNegativeValues) {
        Reader.Read(Key, *Value);
        if (*Value < 0.0f) {
            Reader.Fail(Key, "must be >= 0");
        }
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Parsed;
}

core::Json SerializeTurnAround(const TurnAroundDescription& Settings) {
    return {
        {"clips", Settings.Clips},
        {"run_clips", Settings.RunClips},
        {"run_speed_mps", Settings.RunSpeedMps},
        {"duration_sec", Settings.DurationSec},
        {"min_speed_mps", Settings.MinSpeedMps},
        {"min_angle_deg", Settings.MinAngleDeg.Value},
        {"blend_half_life_sec", Settings.BlendHalfLifeSec},
    };
}

core::Result<TurnAroundDescription> ParseTurnAround(const core::Json& Object, const std::string& Path) {
    core::JsonObjectReader Reader(Object, Path);
    TurnAroundDescription Parsed{};
    Reader.Read("clips", Parsed.Clips);
    Reader.Read("run_clips", Parsed.RunClips);
    Reader.Read("run_speed_mps", Parsed.RunSpeedMps);
    Reader.Read("duration_sec", Parsed.DurationSec);
    Reader.Read("min_speed_mps", Parsed.MinSpeedMps);
    Reader.Read("min_angle_deg", Parsed.MinAngleDeg.Value);
    Reader.Read("blend_half_life_sec", Parsed.BlendHalfLifeSec);
    if (Parsed.DurationSec < 0.05f) {
        Reader.Fail("duration_sec", "must be >= 0.05");
    }
    if (Parsed.MinSpeedMps < 0.0f) {
        Reader.Fail("min_speed_mps", "must be >= 0");
    }
    if (Parsed.MinAngleDeg.Value <= 0.0f) {
        Reader.Fail("min_angle_deg", "must be > 0");
    }
    if (Parsed.BlendHalfLifeSec < 0.0f) {
        Reader.Fail("blend_half_life_sec", "must be >= 0");
    }
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Parsed;
}

core::Json SerializeProfileToJson(const AnimationGraphProfile& Profile) {
    core::Json SamplesArray = core::Json::MakeArray();
    for (const BlendSpaceSample2D& Sample : Profile.LocomotionSamples2D) {
        SamplesArray.PushBack({
            {"clip", Sample.ClipPath},
            {"velocity", {Sample.VelocityLocal.x, Sample.VelocityLocal.y}},
            {"playback_scale", Sample.PlaybackScale},
        });
    }

    core::Json NotifiesArray = core::Json::MakeArray();
    for (const AnimationNotifyTriggerDescription& Notify : Profile.LocomotionNotifies) {
        core::Json Entry = {
            {"event", Notify.EventName},
            {"phase", Notify.NormalizedPhase},
            {"min_speed_mps", Notify.MinSpeedMps},
        };
        if (Notify.Foot != AnimationNotifyFoot::None) {
            Entry["foot"] = Notify.Foot == AnimationNotifyFoot::Left ? "left" : "right";
        }
        NotifiesArray.PushBack(std::move(Entry));
    }

    core::Json StatesObject = core::Json::MakeObject();
    for (const auto& [StateKey, Description] : Profile.StateClips) {
        core::Json Entry = {
            {"clip", Description.ClipPath},
            {"looping", Description.Looping},
            {"extract_root_motion", Description.ExtractRootMotion},
        };
        if (!Description.OnFinishState.empty()) {
            Entry["on_finish"] = Description.OnFinishState;
        }
        if (!Description.MovingClips.empty()) {
            Entry["moving_clips"] = Description.MovingClips;
            Entry["moving_speed_mps"] = Description.MovingSpeedMps;
        }
        if (Description.FallStartSec > 0.0f) {
            Entry["fall_start_sec"] = Description.FallStartSec;
        }
        if (!Description.AirClipPath.empty()) {
            Entry["air_clip"] = Description.AirClipPath;
            if (!Description.MovingAirClips.empty()) {
                Entry["moving_air_clips"] = Description.MovingAirClips;
            }
            Entry["air_start_sec"] = Description.AirStartSec;
            Entry["air_blend_sec"] = Description.AirBlendSec;
            Entry["air_rise_speed_mps"] = Description.AirRiseSpeedMps;
            Entry["air_fall_speed_mps"] = Description.AirFallSpeedMps;
        }
        if (!Description.LandClipPath.empty()) {
            Entry["land_clip"] = Description.LandClipPath;
            if (!Description.MovingLandClips.empty()) {
                Entry["moving_land_clips"] = Description.MovingLandClips;
            }
            Entry["land_contact_sec"] = Description.LandContactSec;
            Entry["land_blend_out_sec"] = Description.LandBlendOutSec;
        }
        StatesObject[StateKey] = std::move(Entry);
    }

    core::Json LayersObject = core::Json::MakeObject();
    for (const auto& [LayerKey, Description] : Profile.UpperBodyLayers) {
        LayersObject[LayerKey] = {
            {"clip", Description.ClipPath},
            {"additive", Description.Additive},
            {"looping", Description.Looping},
            {"spine_feather", Description.SpineFeatherWeight},
            {"chest_feather", Description.ChestFeatherWeight},
        };
    }

    core::Json Result{
        {"blend_weight_half_life_sec", Profile.BlendWeightHalfLifeSec},
        {"locomotion_blend_space_2d", std::move(SamplesArray)},
        {"locomotion_notifies", std::move(NotifiesArray)},
        {"states", std::move(StatesObject)},
        {"upper_body_layers", std::move(LayersObject)},
    };
    if (Profile.MotionMatching.IsEnabled()) {
        Result["motion_matching"] = SerializeMotionMatching(Profile.MotionMatching);
    }
    if (Profile.TurnAround.IsEnabled()) {
        Result["turn_around"] = SerializeTurnAround(Profile.TurnAround);
    }
    return Result;
}

core::Result<void> ParseBlendSamples(const core::Json& Array, const std::string& Path, AnimationGraphProfile& Parsed) {
    if (!Array.IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} must be an array", Path));
    }
    for (usize Index = 0; Index < Array.Size(); ++Index) {
        core::JsonObjectReader Reader(Array[Index], std::format("{}[{}]", Path, Index));
        BlendSpaceSample2D Sample{};
        Reader.ReadRequired("clip", Sample.ClipPath);
        Reader.Read("velocity", Sample.VelocityLocal);
        Reader.Read("playback_scale", Sample.PlaybackScale);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Parsed.LocomotionSamples2D.push_back(std::move(Sample));
    }
    return {};
}

core::Result<void> ParseNotifies(const core::Json& Array, const std::string& Path, AnimationGraphProfile& Parsed) {
    if (!Array.IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} must be an array", Path));
    }
    for (usize Index = 0; Index < Array.Size(); ++Index) {
        core::JsonObjectReader Reader(Array[Index], std::format("{}[{}]", Path, Index));
        AnimationNotifyTriggerDescription Notify{};
        Reader.ReadRequired("event", Notify.EventName);
        Reader.Read("phase", Notify.NormalizedPhase);
        Reader.Read("min_speed_mps", Notify.MinSpeedMps);
        std::string Foot;
        Reader.Read("foot", Foot);
        if (Foot == "left") {
            Notify.Foot = AnimationNotifyFoot::Left;
        } else if (Foot == "right") {
            Notify.Foot = AnimationNotifyFoot::Right;
        } else if (!Foot.empty()) {
            Reader.Fail("foot", "must be left or right");
        }
        if (Notify.NormalizedPhase < 0.0f || Notify.NormalizedPhase > 1.0f) {
            Reader.Fail("phase", "must be from 0 to 1");
        }
        if (Notify.MinSpeedMps < 0.0f) {
            Reader.Fail("min_speed_mps", "must be >= 0");
        }
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Parsed.LocomotionNotifies.push_back(std::move(Notify));
    }
    return {};
}

core::Result<void> ParseStates(const core::Json& Object, const std::string& Path, AnimationGraphProfile& Parsed) {
    if (!Object.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} must be an object", Path));
    }
    for (const auto& [StateKey, StateValue] : Object.Members()) {
        core::JsonObjectReader Reader(StateValue, std::format("{}.{}", Path, StateKey));
        AnimationStateClipDescription Description{};
        Reader.ReadRequired("clip", Description.ClipPath);
        Reader.Read("looping", Description.Looping);
        Reader.Read("extract_root_motion", Description.ExtractRootMotion);
        Reader.Read("on_finish", Description.OnFinishState);
        Reader.Read("moving_clips", Description.MovingClips);
        Reader.Read("moving_speed_mps", Description.MovingSpeedMps);
        Reader.Read("fall_start_sec", Description.FallStartSec);
        if (Description.FallStartSec < 0.0f) {
            Reader.Fail("fall_start_sec", "must be >= 0");
        }
        Reader.Read("air_clip", Description.AirClipPath);
        Reader.Read("moving_air_clips", Description.MovingAirClips);
        Reader.Read("air_start_sec", Description.AirStartSec);
        Reader.Read("air_blend_sec", Description.AirBlendSec);
        Reader.Read("air_rise_speed_mps", Description.AirRiseSpeedMps);
        Reader.Read("air_fall_speed_mps", Description.AirFallSpeedMps);
        Reader.Read("land_clip", Description.LandClipPath);
        Reader.Read("moving_land_clips", Description.MovingLandClips);
        Reader.Read("land_contact_sec", Description.LandContactSec);
        Reader.Read("land_blend_out_sec", Description.LandBlendOutSec);
        if (Description.LandContactSec < 0.0f) {
            Reader.Fail("land_contact_sec", "must be >= 0");
        }
        if (Description.LandBlendOutSec <= 0.0f) {
            Reader.Fail("land_blend_out_sec", "must be > 0");
        }
        if (!Description.MovingLandClips.empty() &&
            (Description.LandClipPath.empty() ||
             Description.MovingLandClips.size() != Description.MovingClips.size())) {
            Reader.Fail("moving_land_clips", "needs land_clip and one entry for each of moving_clips");
        }
        if (Description.AirStartSec < 0.0f) {
            Reader.Fail("air_start_sec", "must be >= 0");
        }
        if (Description.AirBlendSec <= 0.0f) {
            Reader.Fail("air_blend_sec", "must be > 0");
        }
        if (Description.AirRiseSpeedMps <= 0.0f || Description.AirFallSpeedMps <= 0.0f) {
            Reader.Fail("air_rise_speed_mps", "air_rise_speed_mps and air_fall_speed_mps must be > 0");
        }
        if (!Description.MovingAirClips.empty() &&
            (Description.AirClipPath.empty() || Description.MovingAirClips.size() != Description.MovingClips.size())) {
            Reader.Fail("moving_air_clips", "needs air_clip and one entry for each of moving_clips");
        }
        // A clip key without its content root never loads, and the state would quietly play no clip.
        const auto HasContentRoot = [](const std::string& ClipPath) {
            return ClipPath.starts_with("engine://") || ClipPath.starts_with("game://");
        };
        if (!HasContentRoot(Description.ClipPath)) {
            Reader.Fail("clip", "must start with engine:// or game://");
        }
        if (!std::ranges::all_of(Description.MovingClips, HasContentRoot)) {
            Reader.Fail("moving_clips", "every clip must start with engine:// or game://");
        }
        if (!Description.LandClipPath.empty() && !HasContentRoot(Description.LandClipPath)) {
            Reader.Fail("land_clip", "must start with engine:// or game://");
        }
        if (!std::ranges::all_of(Description.MovingLandClips, HasContentRoot)) {
            Reader.Fail("moving_land_clips", "every clip must start with engine:// or game://");
        }
        if (!Description.AirClipPath.empty() && !HasContentRoot(Description.AirClipPath)) {
            Reader.Fail("air_clip", "must start with engine:// or game://");
        }
        if (!std::ranges::all_of(Description.MovingAirClips, HasContentRoot)) {
            Reader.Fail("moving_air_clips", "every clip must start with engine:// or game://");
        }
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Parsed.StateClips[StateKey] = std::move(Description);
    }
    return {};
}

core::Result<void> ParseUpperBodyLayers(
    const core::Json& Object,
    const std::string& Path,
    AnimationGraphProfile& Parsed
) {
    if (!Object.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} must be an object", Path));
    }
    for (const auto& [LayerKey, LayerValue] : Object.Members()) {
        core::JsonObjectReader Reader(LayerValue, std::format("{}.{}", Path, LayerKey));
        AnimationUpperLayerDescription Description{};
        Description.Name = LayerKey;
        Reader.ReadRequired("clip", Description.ClipPath);
        Reader.Read("additive", Description.Additive);
        Reader.Read("looping", Description.Looping);
        Reader.Read("spine_feather", Description.SpineFeatherWeight);
        Reader.Read("chest_feather", Description.ChestFeatherWeight);
        for (const auto& [Key, Value] :
             {std::pair{"spine_feather", Description.SpineFeatherWeight},
              std::pair{"chest_feather", Description.ChestFeatherWeight}}) {
            if (Value < 0.0f || Value > 1.0f) {
                Reader.Fail(Key, "must be from 0 to 1");
            }
        }
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        Parsed.UpperBodyLayers[LayerKey] = std::move(Description);
    }
    return {};
}

core::Result<AnimationGraphProfile> ParseProfileFromJson(std::string_view Name, const core::Json& Object) {
    const std::string Path = std::format("profiles.{}", Name);
    core::JsonObjectReader Reader(Object, Path);
    AnimationGraphProfile Parsed{};
    Parsed.Name = std::string(Name);

    Reader.Read("blend_weight_half_life_sec", Parsed.BlendWeightHalfLifeSec);
    if (Parsed.BlendWeightHalfLifeSec < 0.0f) {
        Reader.Fail("blend_weight_half_life_sec", "must be >= 0");
    }
    const core::Json* Samples = Reader.Find("locomotion_blend_space_2d");
    const core::Json* Notifies = Reader.Find("locomotion_notifies");
    const core::Json* States = Reader.Find("states");
    const core::Json* Layers = Reader.Find("upper_body_layers");
    const core::Json* MotionMatching = Reader.Find("motion_matching");
    const core::Json* TurnAround = Reader.Find("turn_around");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (Samples != nullptr) {
        if (core::Result<void> Read =
                ParseBlendSamples(*Samples, Reader.ChildPath("locomotion_blend_space_2d"), Parsed);
            !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    if (Notifies != nullptr) {
        if (core::Result<void> Read = ParseNotifies(*Notifies, Reader.ChildPath("locomotion_notifies"), Parsed);
            !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    if (States != nullptr) {
        if (core::Result<void> Read = ParseStates(*States, Reader.ChildPath("states"), Parsed); !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    if (Layers != nullptr) {
        if (core::Result<void> Read = ParseUpperBodyLayers(*Layers, Reader.ChildPath("upper_body_layers"), Parsed);
            !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    if (MotionMatching != nullptr) {
        core::Result<MotionMatchingDescription> Read =
            ParseMotionMatching(*MotionMatching, Reader.ChildPath("motion_matching"));
        if (!Read) {
            return core::Fail(std::move(Read).error());
        }
        Parsed.MotionMatching = std::move(*Read);
    }
    if (TurnAround != nullptr) {
        core::Result<TurnAroundDescription> Read = ParseTurnAround(*TurnAround, Reader.ChildPath("turn_around"));
        if (!Read) {
            return core::Fail(std::move(Read).error());
        }
        Parsed.TurnAround = std::move(*Read);
    }
    return Parsed;
}

AnimationGraphProfile BuildBuiltInDefaultProfile() {
    AnimationGraphProfile Profile{};
    Profile.Name = "default";
    return Profile;
}

}  // namespace

AnimationGraphStore::AnimationGraphStore() {
    Profiles["default"] = BuildBuiltInDefaultProfile();
}

core::Result<void> AnimationGraphStore::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalPath
) {
    std::string Text;
    if (!Vfs.ReadText(LogicalPath, Text)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("cannot read '{}'", LogicalPath));
    }
    if (core::Result<void> Loaded = FromJsonText(Text); !Loaded) {
        return core::Fail(Loaded.error().WithContext(LogicalPath));
    }
    return {};
}

core::Result<void> AnimationGraphStore::FromJsonText(std::string_view JsonText) {
    std::optional<core::Json> ParsedRoot = core::Json::Parse(JsonText);
    if (!ParsedRoot.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, "not valid JSON");
    }
    const core::Json& Root = *ParsedRoot;
    core::JsonObjectReader Reader(Root, "");
    i64 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    std::string StagedDefault = "default";
    Reader.Read("default_profile", StagedDefault);
    const core::Json* ProfilesObject = Reader.Find("profiles");
    if (ProfilesObject == nullptr || !ProfilesObject->IsObject() || ProfilesObject->Size() == 0) {
        Reader.Fail("profiles", "must be an object with at least one profile");
    }
    // A missing profiles object failed the reader above, so ProfilesObject is set past this check.
    if (core::Result<void> Read = Reader.Finish(); !Read || ProfilesObject == nullptr) {
        return core::Fail(std::move(Read).error());
    }

    std::unordered_map<std::string, AnimationGraphProfile> Staged;
    for (const auto& [Key, Value] : ProfilesObject->Members()) {
        core::Result<AnimationGraphProfile> Profile = ParseProfileFromJson(Key, Value);
        if (!Profile) {
            return core::Fail(std::move(Profile).error());
        }
        Staged[Key] = std::move(*Profile);
    }
    if (!Staged.contains(StagedDefault)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("default_profile '{}' is not one of the profiles", StagedDefault)
        );
    }
    DefaultProfileName = std::move(StagedDefault);
    Profiles = std::move(Staged);
    ++Revision;
    return {};
}

core::Json AnimationGraphStore::ToJson() const {
    core::Json ProfilesJson = core::Json::MakeObject();
    for (const auto& [Key, Profile] : Profiles) {
        ProfilesJson[Key] = SerializeProfileToJson(Profile);
    }
    return core::Json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

core::Result<void> AnimationGraphStore::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalPath
) const {
    return Vfs.WriteTextAtomic(LogicalPath, core::ToCanonicalJsonText(ToJson()));
}

core::Result<void> AnimationGraphStore::PatchFromJson(const core::Json& FieldPatch, std::string_view ProfileName) {
    if (!FieldPatch.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "AnimationGraph patch must be a JSON object of profile fields");
    }
    const std::string TargetName = ProfileName.empty() ? DefaultProfileName : std::string(ProfileName);
    const auto Target = Profiles.find(TargetName);
    if (Target == Profiles.end()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("AnimationGraph has no profile '{}'", TargetName));
    }
    core::Json Merged = SerializeProfileToJson(Target->second);
    Merged.MergePatch(FieldPatch);
    core::Result<AnimationGraphProfile> Parsed = ParseProfileFromJson(TargetName, Merged);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error());
    }
    Target->second = std::move(*Parsed);
    ++Revision;
    return {};
}

const AnimationGraphProfile* AnimationGraphStore::FindProfile(std::string_view ProfileName) const noexcept {
    if (!ProfileName.empty()) {
        for (const auto& [Key, Profile] : Profiles) {
            if (Key == ProfileName) {
                return &Profile;
            }
        }
    }
    if (const auto DefinitionIt = Profiles.find(DefaultProfileName); DefinitionIt != Profiles.end()) {
        return &DefinitionIt->second;
    }
    if (!Profiles.empty()) {
        const auto BestIt = std::ranges::min_element(Profiles, [](const auto& Lhs, const auto& Rhs) {
            return Lhs.first < Rhs.first;
        });
        return &BestIt->second;
    }
    return nullptr;
}

bool AnimationGraphStore::HasProfile(std::string_view ProfileName) const noexcept {
    return std::ranges::any_of(Profiles, [&](const auto& Entry) {
        return Entry.first == ProfileName;
    });
}

core::Json AnimationGraphStore::Inspect() const {
    core::Json Result = ToJson();
    Result["revision"] = Revision;
    return Result;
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

    const core::Vec2 SafeQuery{
        std::isfinite(QueryVelocityLocal.x) ? QueryVelocityLocal.x : 0.0f,
        std::isfinite(QueryVelocityLocal.y) ? QueryVelocityLocal.y : 0.0f,
    };

    f32 WeightSum = 0.0f;
    for (usize IndexI = 0; IndexI < Count; ++IndexI) {
        const core::Vec2 Pi = Samples[IndexI].VelocityLocal;
        const core::Vec2 Qi = SafeQuery - Pi;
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
        // Nearest-point fallback if degenerate sample layout.
        usize BestIndex = 0;
        f32 BestDistanceSquared = 1e30f;
        for (usize Index = 0; Index < Count; ++Index) {
            const core::Vec2 Diff = SafeQuery - Samples[Index].VelocityLocal;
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

    i32 SpineJoint = -1;
    i32 ChestJoint = -1;
    i32 UpperChestJoint = -1;
    if (OptionalAvatar != nullptr) {
        SpineJoint = OptionalAvatar->FindJointIndex(asset::HumanoidBoneId::Spine);
        ChestJoint = OptionalAvatar->FindJointIndex(asset::HumanoidBoneId::Chest);
        UpperChestJoint = OptionalAvatar->FindJointIndex(asset::HumanoidBoneId::UpperChest);
    }
    if (SpineJoint < 0) {
        SpineJoint = Skeleton.FindJointIndexByName("Spine");
        if (SpineJoint < 0) {
            SpineJoint = Skeleton.FindJointIndexByName("spine");
        }
    }

    // Propagate upper-body mask down the joint hierarchy from Spine / Chest / UpperChest.
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        if (OptionalAvatar != nullptr) {
            const asset::HumanoidBoneId Bone = OptionalAvatar->FindBoneByJointIndex(static_cast<u32>(JIndex));
            if (Bone != asset::HumanoidBoneId::Invalid) {
                if (!asset::IsUpperBodyHumanoidBone(Bone)) {
                    OutMask[JIndex] = 0.0f;
                    continue;
                }
                if (Bone == asset::HumanoidBoneId::Spine) {
                    OutMask[JIndex] = std::clamp(SpineFeather, 0.0f, 1.0f);
                    continue;
                }
                if (Bone == asset::HumanoidBoneId::Chest) {
                    OutMask[JIndex] = std::clamp(ChestFeather, 0.0f, 1.0f);
                    continue;
                }
                OutMask[JIndex] = 1.0f;
                continue;
            }
        }

        // Unmapped twist/hair/coat joints inherit mask from their nearest ancestor!
        i32 Cursor = static_cast<i32>(JIndex);
        usize Hops = 0;
        while (Cursor >= 0 && std::cmp_less(Cursor, JointCount) && Hops < JointCount) {
            if (OptionalAvatar != nullptr) {
                const asset::HumanoidBoneId AncestorBone =
                    OptionalAvatar->FindBoneByJointIndex(static_cast<u32>(Cursor));
                if (AncestorBone != asset::HumanoidBoneId::Invalid) {
                    if (!asset::IsUpperBodyHumanoidBone(AncestorBone)) {
                        OutMask[JIndex] = 0.0f;
                    } else if (AncestorBone == asset::HumanoidBoneId::Spine) {
                        OutMask[JIndex] = std::clamp(SpineFeather, 0.0f, 1.0f);
                    } else if (AncestorBone == asset::HumanoidBoneId::Chest) {
                        OutMask[JIndex] = std::clamp(ChestFeather, 0.0f, 1.0f);
                    } else {
                        OutMask[JIndex] = 1.0f;
                    }
                    break;
                }
            }
            if (Cursor == UpperChestJoint && UpperChestJoint >= 0) {
                OutMask[JIndex] = 1.0f;
                break;
            }
            if (Cursor == ChestJoint && ChestJoint >= 0) {
                OutMask[JIndex] = std::clamp(ChestFeather, 0.0f, 1.0f);
                break;
            }
            if (Cursor == SpineJoint && SpineJoint >= 0) {
                OutMask[JIndex] = std::cmp_equal(Cursor, JIndex) ? std::clamp(SpineFeather, 0.0f, 1.0f) : 1.0f;
                break;
            }
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
            ++Hops;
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
