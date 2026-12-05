#include "plana/anim/AnimationGraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"

namespace plana::anim {

namespace {

nlohmann::json SerializeMotionMatching(const MotionMatchingDescription& Description) {
    nlohmann::json Variants = nlohmann::json::array();
    for (const MotionPlaybackVariant& Variant : Description.Variants) {
        Variants.push_back({{"time_scale", Variant.TimeScale}, {"speed_scale", Variant.SpeedScale}});
    }
    return nlohmann::json{
        {"clips", Description.Clips},
        {"variants", Variants},
        {"search_interval_sec", Description.SearchIntervalSec},
        {"min_cost_improvement", Description.MinCostImprovement},
        {"velocity_half_life_sec", Description.VelocityHalfLifeSec},
        {"turn_half_life_sec", Description.TurnHalfLifeSec},
        {"acceleration_lookahead_sec", Description.AccelerationLookaheadSec},
        {"root_follow_half_life_sec", Description.RootFollowHalfLifeSec},
        {"root_yaw_follow_half_life_sec", Description.RootYawFollowHalfLifeSec},
        {"max_root_offset_m", Description.MaxRootOffsetM},
        {"max_root_yaw_offset_deg", Description.MaxRootYawOffsetDeg},
        {"root_pull_ratio", Description.RootPullRatio},
        {"idle_pull_speed_mps", Description.IdlePullSpeedMps},
        {"idle_yaw_pull_deg_per_sec", Description.IdleYawPullDegPerSec},
        {"run_speed_mps", Description.RunSpeedMps},
        {"predict_from_intent", Description.PredictFromIntent},
        {"gait_mismatch_cost", Description.GaitMismatchCost},
        {"foot_position_weight", Description.Weights.FootPositionWeight},
        {"foot_velocity_weight", Description.Weights.FootVelocityWeight},
        {"hips_velocity_weight", Description.Weights.HipsVelocityWeight},
        {"trajectory_position_weight", Description.Weights.TrajectoryPositionWeight},
        {"trajectory_direction_weight", Description.Weights.TrajectoryDirectionWeight},
    };
}

bool ParseMotionMatching(const nlohmann::json& Object, MotionMatchingDescription& Out, std::string& OutError) {
    if (!Object.is_object()) {
        OutError = "motion_matching must be a JSON object";
        return false;
    }
    MotionMatchingDescription Parsed{};
    if (Object.contains("clips") && Object["clips"].is_array()) {
        for (const auto& Clip : Object["clips"]) {
            if (Clip.is_string() && !Clip.get<std::string>().empty()) {
                Parsed.Clips.push_back(Clip.get<std::string>());
            }
        }
    }
    if (Object.contains("variants")) {
        if (!Object["variants"].is_array()) {
            OutError = "motion_matching.variants must be an array";
            return false;
        }
        for (const auto& Entry : Object["variants"]) {
            if (!Entry.is_object()) {
                OutError = "motion_matching.variants entries must be objects";
                return false;
            }
            MotionPlaybackVariant Variant{};
            Variant.TimeScale = Entry.value("time_scale", Variant.TimeScale);
            Variant.SpeedScale = Entry.value("speed_scale", Variant.SpeedScale);
            if (!std::isfinite(Variant.TimeScale) || !std::isfinite(Variant.SpeedScale) || Variant.TimeScale <= 0.0f ||
                Variant.SpeedScale <= 0.0f) {
                OutError = "motion_matching.variants time_scale and speed_scale must be finite and > 0";
                return false;
            }
            Parsed.Variants.push_back(Variant);
        }
    }
    Parsed.SearchIntervalSec = Object.value("search_interval_sec", Parsed.SearchIntervalSec);
    Parsed.MinCostImprovement = Object.value("min_cost_improvement", Parsed.MinCostImprovement);
    Parsed.VelocityHalfLifeSec = Object.value("velocity_half_life_sec", Parsed.VelocityHalfLifeSec);
    Parsed.TurnHalfLifeSec = Object.value("turn_half_life_sec", Parsed.TurnHalfLifeSec);
    Parsed.AccelerationLookaheadSec = Object.value("acceleration_lookahead_sec", Parsed.AccelerationLookaheadSec);
    Parsed.RootFollowHalfLifeSec = Object.value("root_follow_half_life_sec", Parsed.RootFollowHalfLifeSec);
    Parsed.RootYawFollowHalfLifeSec = Object.value("root_yaw_follow_half_life_sec", Parsed.RootYawFollowHalfLifeSec);
    Parsed.MaxRootOffsetM = Object.value("max_root_offset_m", Parsed.MaxRootOffsetM);
    Parsed.MaxRootYawOffsetDeg = Object.value("max_root_yaw_offset_deg", Parsed.MaxRootYawOffsetDeg);
    Parsed.RootPullRatio = Object.value("root_pull_ratio", Parsed.RootPullRatio);
    Parsed.PredictFromIntent = Object.value("predict_from_intent", Parsed.PredictFromIntent);
    Parsed.IdlePullSpeedMps = Object.value("idle_pull_speed_mps", Parsed.IdlePullSpeedMps);
    Parsed.IdleYawPullDegPerSec = Object.value("idle_yaw_pull_deg_per_sec", Parsed.IdleYawPullDegPerSec);
    Parsed.RunSpeedMps = Object.value("run_speed_mps", Parsed.RunSpeedMps);
    Parsed.GaitMismatchCost = Object.value("gait_mismatch_cost", Parsed.GaitMismatchCost);
    MotionFeatureWeights& Weights = Parsed.Weights;
    Weights.FootPositionWeight = Object.value("foot_position_weight", Weights.FootPositionWeight);
    Weights.FootVelocityWeight = Object.value("foot_velocity_weight", Weights.FootVelocityWeight);
    Weights.HipsVelocityWeight = Object.value("hips_velocity_weight", Weights.HipsVelocityWeight);
    Weights.TrajectoryPositionWeight = Object.value("trajectory_position_weight", Weights.TrajectoryPositionWeight);
    Weights.TrajectoryDirectionWeight = Object.value("trajectory_direction_weight", Weights.TrajectoryDirectionWeight);
    const std::array<f32, 19> Values{
        Parsed.RootPullRatio,
        Parsed.IdlePullSpeedMps,
        Parsed.IdleYawPullDegPerSec,
        Parsed.RunSpeedMps,
        Parsed.GaitMismatchCost,
        Parsed.RootFollowHalfLifeSec,
        Parsed.RootYawFollowHalfLifeSec,
        Parsed.MaxRootOffsetM,
        Parsed.MaxRootYawOffsetDeg,
        Parsed.SearchIntervalSec,
        Parsed.MinCostImprovement,
        Parsed.VelocityHalfLifeSec,
        Parsed.TurnHalfLifeSec,
        Parsed.AccelerationLookaheadSec,
        Weights.FootPositionWeight,
        Weights.FootVelocityWeight,
        Weights.HipsVelocityWeight,
        Weights.TrajectoryPositionWeight,
        Weights.TrajectoryDirectionWeight,
    };
    if (std::ranges::any_of(Values, [](f32 Value) {
            return !std::isfinite(Value) || Value < 0.0f;
        })) {
        OutError = "motion_matching values must be finite and >= 0";
        return false;
    }
    Out = std::move(Parsed);
    return true;
}

nlohmann::json SerializeTurnAround(const TurnAroundDescription& Settings) {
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

void ReadClipList(const nlohmann::json& Object, const char* Key, std::vector<std::string>& OutClips) {
    if (!Object.contains(Key) || !Object[Key].is_array()) {
        return;
    }
    for (const auto& Clip : Object[Key]) {
        if (Clip.is_string() && !Clip.get<std::string>().empty()) {
            OutClips.push_back(Clip.get<std::string>());
        }
    }
}

bool ParseTurnAround(const nlohmann::json& Object, TurnAroundDescription& Out, std::string& OutError) {
    if (!Object.is_object()) {
        OutError = "turn_around must be an object";
        return false;
    }
    TurnAroundDescription Parsed{};
    ReadClipList(Object, "clips", Parsed.Clips);
    ReadClipList(Object, "run_clips", Parsed.RunClips);
    Parsed.RunSpeedMps = Object.value("run_speed_mps", Parsed.RunSpeedMps);
    Parsed.DurationSec = Object.value("duration_sec", Parsed.DurationSec);
    Parsed.MinSpeedMps = Object.value("min_speed_mps", Parsed.MinSpeedMps);
    Parsed.MinAngleDeg.Value = Object.value("min_angle_deg", Parsed.MinAngleDeg.Value);
    Parsed.BlendHalfLifeSec = Object.value("blend_half_life_sec", Parsed.BlendHalfLifeSec);
    if (!std::isfinite(Parsed.DurationSec) || !std::isfinite(Parsed.MinSpeedMps) ||
        !std::isfinite(Parsed.MinAngleDeg.Value) || Parsed.DurationSec < 0.05f || Parsed.MinSpeedMps < 0.0f ||
        Parsed.MinAngleDeg.Value <= 0.0f || !std::isfinite(Parsed.RunSpeedMps) ||
        !std::isfinite(Parsed.BlendHalfLifeSec) || Parsed.BlendHalfLifeSec < 0.0f) {
        OutError = "turn_around needs duration_sec >= 0.05, min_speed_mps >= 0 and min_angle_deg > 0";
        return false;
    }
    Out = std::move(Parsed);
    return true;
}

nlohmann::json SerializeProfileToJson(const AnimationGraphProfile& Profile) {
    nlohmann::json SamplesArray = nlohmann::json::array();
    for (const BlendSpaceSample2D& Sample : Profile.LocomotionSamples2D) {
        SamplesArray.push_back({
            {"clip", Sample.ClipPath},
            {"velocity", {Sample.VelocityLocal.x, Sample.VelocityLocal.y}},
            {"playback_scale", Sample.PlaybackScale},
        });
    }

    nlohmann::json NotifiesArray = nlohmann::json::array();
    for (const AnimationNotifyTriggerDescription& Notify : Profile.LocomotionNotifies) {
        nlohmann::json Entry = {
            {"event", Notify.EventName},
            {"phase", Notify.NormalizedPhase},
            {"min_speed_mps", Notify.MinSpeedMps},
        };
        if (Notify.Foot != AnimationNotifyFoot::None) {
            Entry["foot"] = Notify.Foot == AnimationNotifyFoot::Left ? "left" : "right";
        }
        NotifiesArray.push_back(std::move(Entry));
    }

    nlohmann::json StatesObject = nlohmann::json::object();
    for (const auto& [StateKey, Description] : Profile.StateClips) {
        nlohmann::json Entry = {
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
        StatesObject[StateKey] = std::move(Entry);
    }

    nlohmann::json LayersObject = nlohmann::json::object();
    for (const auto& [LayerKey, Description] : Profile.UpperBodyLayers) {
        LayersObject[LayerKey] = {
            {"clip", Description.ClipPath},
            {"additive", Description.Additive},
            {"looping", Description.Looping},
            {"spine_feather", Description.SpineFeatherWeight},
            {"chest_feather", Description.ChestFeatherWeight},
        };
    }

    nlohmann::json Result{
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

bool ParseProfileFromJson(
    std::string_view Name,
    const nlohmann::json& Object,
    AnimationGraphProfile& OutProfile,
    std::string& OutError
) {
    if (!Object.is_object()) {
        OutError = "AnimationGraph profile must be a JSON object";
        return false;
    }

    AnimationGraphProfile Parsed{};
    Parsed.Name = std::string(Name);

    if (Object.contains("blend_weight_half_life_sec")) {
        const nlohmann::json& HalfLife = Object["blend_weight_half_life_sec"];
        if (!HalfLife.is_number() || !std::isfinite(HalfLife.get<f32>()) || HalfLife.get<f32>() < 0.0f) {
            OutError = "blend_weight_half_life_sec must be a finite number >= 0";
            return false;
        }
        Parsed.BlendWeightHalfLifeSec = HalfLife.get<f32>();
    }

    if (Object.contains("locomotion_blend_space_2d")) {
        if (!Object["locomotion_blend_space_2d"].is_array()) {
            OutError = "locomotion_blend_space_2d must be an array";
            return false;
        }
        for (const auto& Item : Object["locomotion_blend_space_2d"]) {
            if (!Item.is_object()) {
                continue;
            }
            BlendSpaceSample2D Sample{};
            Sample.ClipPath = Item.value("clip", std::string{});
            if (Sample.ClipPath.empty()) {
                continue;
            }
            if (Item.contains("velocity") && Item["velocity"].is_array() && Item["velocity"].size() == 2u &&
                Item["velocity"][0].is_number() && Item["velocity"][1].is_number()) {
                Sample.VelocityLocal.x = static_cast<f32>(Item["velocity"][0].get<f64>());
                Sample.VelocityLocal.y = static_cast<f32>(Item["velocity"][1].get<f64>());
            }
            Sample.PlaybackScale = Item.value("playback_scale", 1.0f);
            if (!std::isfinite(Sample.VelocityLocal.x) || !std::isfinite(Sample.VelocityLocal.y) ||
                !std::isfinite(Sample.PlaybackScale)) {
                OutError = "Non-finite value in locomotion_blend_space_2d";
                return false;
            }
            Parsed.LocomotionSamples2D.push_back(std::move(Sample));
        }
    }

    if (Object.contains("locomotion_notifies") && Object["locomotion_notifies"].is_array()) {
        for (const auto& Item : Object["locomotion_notifies"]) {
            if (!Item.is_object()) {
                continue;
            }
            AnimationNotifyTriggerDescription Notify{};
            Notify.EventName = Item.value("event", std::string{});
            Notify.NormalizedPhase = std::clamp(Item.value("phase", 0.0f), 0.0f, 1.0f);
            Notify.MinSpeedMps = std::max(0.0f, Item.value("min_speed_mps", 0.25f));
            const std::string Foot = Item.value("foot", std::string{});
            if (Foot == "left") {
                Notify.Foot = AnimationNotifyFoot::Left;
            } else if (Foot == "right") {
                Notify.Foot = AnimationNotifyFoot::Right;
            } else if (!Foot.empty()) {
                OutError = "locomotion_notifies foot must be left or right: " + Foot;
                return false;
            }
            if (!Notify.EventName.empty() && std::isfinite(Notify.NormalizedPhase) &&
                std::isfinite(Notify.MinSpeedMps)) {
                Parsed.LocomotionNotifies.push_back(std::move(Notify));
            }
        }
    }

    if (Object.contains("states") && Object["states"].is_object()) {
        for (const auto& [StateKey, StateValue] : Object["states"].items()) {
            if (!StateValue.is_object()) {
                continue;
            }
            AnimationStateClipDescription Description{};
            Description.ClipPath = StateValue.value("clip", std::string{});
            Description.Looping = StateValue.value("looping", false);
            Description.ExtractRootMotion = StateValue.value("extract_root_motion", false);
            Description.OnFinishState = StateValue.value("on_finish", std::string{});
            ReadClipList(StateValue, "moving_clips", Description.MovingClips);
            Description.MovingSpeedMps = StateValue.value("moving_speed_mps", Description.MovingSpeedMps);
            Description.FallStartSec = std::max(0.0f, StateValue.value("fall_start_sec", Description.FallStartSec));
            if (!Description.ClipPath.empty()) {
                Parsed.StateClips[StateKey] = std::move(Description);
            }
        }
    }

    if (Object.contains("upper_body_layers") && Object["upper_body_layers"].is_object()) {
        for (const auto& [LayerKey, LayerValue] : Object["upper_body_layers"].items()) {
            if (!LayerValue.is_object()) {
                continue;
            }
            AnimationUpperLayerDescription Description{};
            Description.Name = LayerKey;
            Description.ClipPath = LayerValue.value("clip", std::string{});
            Description.Additive = LayerValue.value("additive", false);
            Description.Looping = LayerValue.value("looping", true);
            Description.SpineFeatherWeight = std::clamp(LayerValue.value("spine_feather", 0.45f), 0.0f, 1.0f);
            Description.ChestFeatherWeight = std::clamp(LayerValue.value("chest_feather", 0.85f), 0.0f, 1.0f);
            if (!Description.ClipPath.empty()) {
                Parsed.UpperBodyLayers[LayerKey] = std::move(Description);
            }
        }
    }

    if (Object.contains("motion_matching") &&
        !ParseMotionMatching(Object["motion_matching"], Parsed.MotionMatching, OutError)) {
        return false;
    }

    if (Object.contains("turn_around") && !ParseTurnAround(Object["turn_around"], Parsed.TurnAround, OutError)) {
        return false;
    }

    OutProfile = std::move(Parsed);
    return true;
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

bool AnimationGraphStore::LoadFromFile(const platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) {
    std::string Text;
    if (!Vfs.ReadText(LogicalPath, Text)) {
        return false;
    }
    return LoadFromJsonString(Text);
}

bool AnimationGraphStore::LoadFromJsonString(std::string_view JsonText) {
    const nlohmann::json Root = nlohmann::json::parse(JsonText, nullptr, false, true);
    if (!Root.is_object() || !Root.contains("profiles") || !Root["profiles"].is_object()) {
        return false;
    }

    std::unordered_map<std::string, AnimationGraphProfile> Staged;
    std::string Error;
    for (const auto& [Key, Value] : Root["profiles"].items()) {
        AnimationGraphProfile Profile{};
        if (!ParseProfileFromJson(Key, Value, Profile, Error)) {
            return false;
        }
        Staged[Key] = std::move(Profile);
    }
    if (Staged.empty()) {
        return false;
    }

    DefaultProfileName = Root.value("default_profile", std::string("default"));
    if (!Staged.contains(DefaultProfileName)) {
        DefaultProfileName.clear();
        for (const auto& [Key, Profile] : Staged) {
            (void)Profile;
            if (DefaultProfileName.empty() || Key < DefaultProfileName) {
                DefaultProfileName = Key;
            }
        }
    }
    Profiles = std::move(Staged);
    ++Revision;
    return true;
}

bool AnimationGraphStore::SaveToFile(platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) const {
    const std::string Dump = core::ToCanonicalJsonText(Inspect());
    return Vfs.WriteTextAtomic(LogicalPath, Dump);
}

bool AnimationGraphStore::PatchFromJson(const nlohmann::json& Patch, std::string& OutError) {
    if (!Patch.is_object()) {
        OutError = "AnimationGraph patch must be a JSON object";
        return false;
    }

    auto Staged = Profiles;
    std::string StagedDefault = DefaultProfileName;

    if (Patch.contains("default_profile") && Patch["default_profile"].is_string()) {
        StagedDefault = Patch["default_profile"].get<std::string>();
    }

    const nlohmann::json* ProfilesObject = nullptr;
    if (Patch.contains("profiles") && Patch["profiles"].is_object()) {
        ProfilesObject = &Patch["profiles"];
    }

    if (ProfilesObject != nullptr) {
        for (const auto& [ProfileKey, ProfilePatch] : ProfilesObject->items()) {
            nlohmann::json Merged = Staged.contains(ProfileKey) ? SerializeProfileToJson(Staged[ProfileKey])
                                                                : SerializeProfileToJson(BuildBuiltInDefaultProfile());
            if (!ProfilePatch.is_object()) {
                OutError = "Profile entry must be an object";
                return false;
            }
            Merged.merge_patch(ProfilePatch);
            AnimationGraphProfile Parsed{};
            if (!ParseProfileFromJson(ProfileKey, Merged, Parsed, OutError)) {
                return false;
            }
            Staged[ProfileKey] = std::move(Parsed);
        }
    } else {
        // Patch applied directly to default profile.
        const std::string& TargetKey = StagedDefault;
        nlohmann::json Merged = Staged.contains(TargetKey) ? SerializeProfileToJson(Staged[TargetKey])
                                                           : SerializeProfileToJson(BuildBuiltInDefaultProfile());
        Merged.merge_patch(Patch);
        AnimationGraphProfile Parsed{};
        if (!ParseProfileFromJson(TargetKey, Merged, Parsed, OutError)) {
            return false;
        }
        Staged[TargetKey] = std::move(Parsed);
    }

    Profiles = std::move(Staged);
    DefaultProfileName = StagedDefault;
    ++Revision;
    return true;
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

nlohmann::json AnimationGraphStore::Inspect() const {
    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const auto& [Key, Profile] : Profiles) {
        ProfilesJson[Key] = SerializeProfileToJson(Profile);
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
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

const char* LocomotionAnimationStateToKey(LocomotionAnimationState State) noexcept {
    switch (State) {
        case LocomotionAnimationState::Grounded:
            return "Grounded";
        case LocomotionAnimationState::Jumping:
            return "Jumping";
        case LocomotionAnimationState::CustomState:
            return "CustomState";
        case LocomotionAnimationState::Ragdoll:
            return "Ragdoll";
        case LocomotionAnimationState::GetUpFront:
            return "GetUpFront";
        case LocomotionAnimationState::GetUpBack:
            return "GetUpBack";
        default:
            return "Grounded";
    }
}

}  // namespace plana::anim
