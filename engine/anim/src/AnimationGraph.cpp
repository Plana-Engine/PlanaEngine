#include "plana/anim/AnimationGraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"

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
        {"past_trajectory_weight", Description.Weights.PastTrajectoryWeight},
    };
}

bool ParseMotionMatching(
    const nlohmann::json& Object,
    const std::string& Path,
    MotionMatchingDescription& Out,
    std::string& OutError
) {
    core::JsonObjectReader Reader(Object, Path);
    MotionMatchingDescription Parsed{};
    Reader.Read("clips", Parsed.Clips);
    if (const nlohmann::json* Variants = Reader.Find("variants")) {
        if (!Variants->is_array()) {
            Reader.Fail("variants", "must be an array");
        } else {
            for (usize Index = 0; Index < Variants->size(); ++Index) {
                core::JsonObjectReader VariantReader((*Variants)[Index], std::format("{}.variants[{}]", Path, Index));
                MotionPlaybackVariant Variant{};
                VariantReader.Read("time_scale", Variant.TimeScale);
                VariantReader.Read("speed_scale", Variant.SpeedScale);
                if (Variant.TimeScale <= 0.0f || Variant.SpeedScale <= 0.0f) {
                    VariantReader.Fail("time_scale", "time_scale and speed_scale must be > 0");
                }
                if (!VariantReader.Finish(OutError)) {
                    return false;
                }
                Parsed.Variants.push_back(Variant);
            }
        }
    }
    Reader.Read("predict_from_intent", Parsed.PredictFromIntent);
    MotionFeatureWeights& Weights = Parsed.Weights;
    const std::array<std::pair<std::string_view, f32*>, 20> NonNegativeValues{{
        {"search_interval_sec", &Parsed.SearchIntervalSec},
        {"min_cost_improvement", &Parsed.MinCostImprovement},
        {"velocity_half_life_sec", &Parsed.VelocityHalfLifeSec},
        {"turn_half_life_sec", &Parsed.TurnHalfLifeSec},
        {"acceleration_lookahead_sec", &Parsed.AccelerationLookaheadSec},
        {"root_follow_half_life_sec", &Parsed.RootFollowHalfLifeSec},
        {"root_yaw_follow_half_life_sec", &Parsed.RootYawFollowHalfLifeSec},
        {"max_root_offset_m", &Parsed.MaxRootOffsetM},
        {"max_root_yaw_offset_deg", &Parsed.MaxRootYawOffsetDeg},
        {"root_pull_ratio", &Parsed.RootPullRatio},
        {"idle_pull_speed_mps", &Parsed.IdlePullSpeedMps},
        {"idle_yaw_pull_deg_per_sec", &Parsed.IdleYawPullDegPerSec},
        {"run_speed_mps", &Parsed.RunSpeedMps},
        {"gait_mismatch_cost", &Parsed.GaitMismatchCost},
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
    if (!Reader.Finish(OutError)) {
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

bool ParseTurnAround(
    const nlohmann::json& Object,
    const std::string& Path,
    TurnAroundDescription& Out,
    std::string& OutError
) {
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
    if (!Reader.Finish(OutError)) {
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

bool ParseBlendSamples(
    const nlohmann::json& Array,
    const std::string& Path,
    AnimationGraphProfile& Parsed,
    std::string& OutError
) {
    if (!Array.is_array()) {
        OutError = std::format("{} must be an array", Path);
        return false;
    }
    for (usize Index = 0; Index < Array.size(); ++Index) {
        core::JsonObjectReader Reader(Array[Index], std::format("{}[{}]", Path, Index));
        BlendSpaceSample2D Sample{};
        Reader.ReadRequired("clip", Sample.ClipPath);
        Reader.Read("velocity", Sample.VelocityLocal);
        Reader.Read("playback_scale", Sample.PlaybackScale);
        if (!Reader.Finish(OutError)) {
            return false;
        }
        Parsed.LocomotionSamples2D.push_back(std::move(Sample));
    }
    return true;
}

bool ParseNotifies(
    const nlohmann::json& Array,
    const std::string& Path,
    AnimationGraphProfile& Parsed,
    std::string& OutError
) {
    if (!Array.is_array()) {
        OutError = std::format("{} must be an array", Path);
        return false;
    }
    for (usize Index = 0; Index < Array.size(); ++Index) {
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
        if (!Reader.Finish(OutError)) {
            return false;
        }
        Parsed.LocomotionNotifies.push_back(std::move(Notify));
    }
    return true;
}

bool ParseStates(
    const nlohmann::json& Object,
    const std::string& Path,
    AnimationGraphProfile& Parsed,
    std::string& OutError
) {
    if (!Object.is_object()) {
        OutError = std::format("{} must be an object", Path);
        return false;
    }
    for (const auto& [StateKey, StateValue] : Object.items()) {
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
        if (!Reader.Finish(OutError)) {
            return false;
        }
        Parsed.StateClips[StateKey] = std::move(Description);
    }
    return true;
}

bool ParseUpperBodyLayers(
    const nlohmann::json& Object,
    const std::string& Path,
    AnimationGraphProfile& Parsed,
    std::string& OutError
) {
    if (!Object.is_object()) {
        OutError = std::format("{} must be an object", Path);
        return false;
    }
    for (const auto& [LayerKey, LayerValue] : Object.items()) {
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
        if (!Reader.Finish(OutError)) {
            return false;
        }
        Parsed.UpperBodyLayers[LayerKey] = std::move(Description);
    }
    return true;
}

bool ParseProfileFromJson(
    std::string_view Name,
    const nlohmann::json& Object,
    AnimationGraphProfile& OutProfile,
    std::string& OutError
) {
    const std::string Path = std::format("profiles.{}", Name);
    core::JsonObjectReader Reader(Object, Path);
    AnimationGraphProfile Parsed{};
    Parsed.Name = std::string(Name);

    Reader.Read("blend_weight_half_life_sec", Parsed.BlendWeightHalfLifeSec);
    if (Parsed.BlendWeightHalfLifeSec < 0.0f) {
        Reader.Fail("blend_weight_half_life_sec", "must be >= 0");
    }
    const nlohmann::json* Samples = Reader.Find("locomotion_blend_space_2d");
    const nlohmann::json* Notifies = Reader.Find("locomotion_notifies");
    const nlohmann::json* States = Reader.Find("states");
    const nlohmann::json* Layers = Reader.Find("upper_body_layers");
    const nlohmann::json* MotionMatching = Reader.Find("motion_matching");
    const nlohmann::json* TurnAround = Reader.Find("turn_around");
    if (!Reader.Finish(OutError)) {
        return false;
    }
    if ((Samples != nullptr &&
         !ParseBlendSamples(*Samples, Reader.ChildPath("locomotion_blend_space_2d"), Parsed, OutError)) ||
        (Notifies != nullptr && !ParseNotifies(*Notifies, Reader.ChildPath("locomotion_notifies"), Parsed, OutError)) ||
        (States != nullptr && !ParseStates(*States, Reader.ChildPath("states"), Parsed, OutError)) ||
        (Layers != nullptr &&
         !ParseUpperBodyLayers(*Layers, Reader.ChildPath("upper_body_layers"), Parsed, OutError)) ||
        (MotionMatching != nullptr &&
         !ParseMotionMatching(*MotionMatching, Reader.ChildPath("motion_matching"), Parsed.MotionMatching, OutError)) ||
        (TurnAround != nullptr &&
         !ParseTurnAround(*TurnAround, Reader.ChildPath("turn_around"), Parsed.TurnAround, OutError))) {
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

bool AnimationGraphStore::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalPath,
    std::string& OutError
) {
    std::string Text;
    if (!Vfs.ReadText(LogicalPath, Text)) {
        OutError = std::format("cannot read '{}'", LogicalPath);
        return false;
    }
    if (!LoadFromJsonString(Text, OutError)) {
        OutError = std::format("{}: {}", LogicalPath, OutError);
        return false;
    }
    return true;
}

bool AnimationGraphStore::LoadFromJsonString(std::string_view JsonText, std::string& OutError) {
    const nlohmann::json Root = nlohmann::json::parse(JsonText, nullptr, false, true);
    if (Root.is_discarded()) {
        OutError = "not valid JSON";
        return false;
    }
    core::JsonObjectReader Reader(Root, "");
    i64 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    std::string StagedDefault = "default";
    Reader.Read("default_profile", StagedDefault);
    const nlohmann::json* ProfilesObject = Reader.Find("profiles");
    if (ProfilesObject == nullptr || !ProfilesObject->is_object() || ProfilesObject->empty()) {
        Reader.Fail("profiles", "must be an object with at least one profile");
    }
    if (!Reader.Finish(OutError)) {
        return false;
    }

    std::unordered_map<std::string, AnimationGraphProfile> Staged;
    for (const auto& [Key, Value] : ProfilesObject->items()) {
        AnimationGraphProfile Profile{};
        if (!ParseProfileFromJson(Key, Value, Profile, OutError)) {
            return false;
        }
        Staged[Key] = std::move(Profile);
    }
    if (!Staged.contains(StagedDefault)) {
        OutError = std::format("default_profile '{}' is not one of the profiles", StagedDefault);
        return false;
    }
    DefaultProfileName = std::move(StagedDefault);
    Profiles = std::move(Staged);
    ++Revision;
    return true;
}

nlohmann::json AnimationGraphStore::ToJson() const {
    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const auto& [Key, Profile] : Profiles) {
        ProfilesJson[Key] = SerializeProfileToJson(Profile);
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

bool AnimationGraphStore::SaveToFile(platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) const {
    return Vfs.WriteTextAtomic(LogicalPath, core::ToCanonicalJsonText(ToJson()));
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
    nlohmann::json Result = ToJson();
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
