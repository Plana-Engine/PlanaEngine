#include "plana/anim/AnimGraph.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"

namespace plana::anim {

namespace {

[[nodiscard]] core::Quat SlerpShortestQuat(const core::Quat& Qa, const core::Quat& Qb, f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat SafeB = (glm::dot(Qa, Qb) < 0.0f) ? -Qb : Qb;
    return glm::normalize(glm::slerp(Qa, SafeB, Clamped));
}

nlohmann::json SerializeProfileToJson(const AnimGraphProfile& Prof) {
    nlohmann::json SamplesArr = nlohmann::json::array();
    for (const BlendSpaceSample2D& Sample : Prof.LocomotionSamples2D) {
        SamplesArr.push_back({
            {"clip", Sample.ClipPath},
            {"velocity", {Sample.VelocityLocal.x, Sample.VelocityLocal.y}},
            {"playback_scale", Sample.PlaybackScale},
        });
    }

    nlohmann::json NotifiesArr = nlohmann::json::array();
    for (const AnimNotifyTriggerDesc& Notify : Prof.LocomotionNotifies) {
        NotifiesArr.push_back({
            {"event", Notify.EventName},
            {"phase", Notify.NormalizedPhase},
            {"min_speed_mps", Notify.MinSpeedMps},
        });
    }

    nlohmann::json StatesObj = nlohmann::json::object();
    for (const auto& [StateKey, Desc] : Prof.StateClips) {
        nlohmann::json Entry = {
            {"clip", Desc.ClipPath},
            {"looping", Desc.Looping},
            {"extract_root_motion", Desc.ExtractRootMotion},
        };
        if (!Desc.OnFinishState.empty()) {
            Entry["on_finish"] = Desc.OnFinishState;
        }
        StatesObj[StateKey] = std::move(Entry);
    }

    nlohmann::json LayersObj = nlohmann::json::object();
    for (const auto& [LayerKey, Desc] : Prof.UpperBodyLayers) {
        LayersObj[LayerKey] = {
            {"clip", Desc.ClipPath},
            {"additive", Desc.Additive},
            {"looping", Desc.Looping},
            {"spine_feather", Desc.SpineFeatherWeight},
            {"chest_feather", Desc.ChestFeatherWeight},
        };
    }

    return nlohmann::json{
        {"locomotion_blend_space_2d", std::move(SamplesArr)},
        {"locomotion_notifies", std::move(NotifiesArr)},
        {"states", std::move(StatesObj)},
        {"upper_body_layers", std::move(LayersObj)},
    };
}

bool ParseProfileFromJson(
    std::string_view Name,
    const nlohmann::json& Obj,
    AnimGraphProfile& OutProfile,
    std::string& OutError
) {
    if (!Obj.is_object()) {
        OutError = "AnimGraph profile must be a JSON object";
        return false;
    }

    AnimGraphProfile Parsed{};
    Parsed.Name = std::string(Name);

    if (Obj.contains("locomotion_blend_space_2d")) {
        if (!Obj["locomotion_blend_space_2d"].is_array()) {
            OutError = "locomotion_blend_space_2d must be an array";
            return false;
        }
        for (const auto& Item : Obj["locomotion_blend_space_2d"]) {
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

    if (Obj.contains("locomotion_notifies") && Obj["locomotion_notifies"].is_array()) {
        for (const auto& Item : Obj["locomotion_notifies"]) {
            if (!Item.is_object()) {
                continue;
            }
            AnimNotifyTriggerDesc Notify{};
            Notify.EventName = Item.value("event", std::string{});
            Notify.NormalizedPhase = std::clamp(Item.value("phase", 0.0f), 0.0f, 1.0f);
            Notify.MinSpeedMps = std::max(0.0f, Item.value("min_speed_mps", 0.25f));
            if (!Notify.EventName.empty() && std::isfinite(Notify.NormalizedPhase) &&
                std::isfinite(Notify.MinSpeedMps)) {
                Parsed.LocomotionNotifies.push_back(std::move(Notify));
            }
        }
    }

    if (Obj.contains("states") && Obj["states"].is_object()) {
        for (const auto& [StateKey, StateVal] : Obj["states"].items()) {
            if (!StateVal.is_object()) {
                continue;
            }
            AnimStateClipDesc Desc{};
            Desc.ClipPath = StateVal.value("clip", std::string{});
            Desc.Looping = StateVal.value("looping", false);
            Desc.ExtractRootMotion = StateVal.value("extract_root_motion", false);
            Desc.OnFinishState = StateVal.value("on_finish", std::string{});
            if (!Desc.ClipPath.empty()) {
                Parsed.StateClips[StateKey] = std::move(Desc);
            }
        }
    }

    if (Obj.contains("upper_body_layers") && Obj["upper_body_layers"].is_object()) {
        for (const auto& [LayerKey, LayerVal] : Obj["upper_body_layers"].items()) {
            if (!LayerVal.is_object()) {
                continue;
            }
            AnimUpperLayerDesc Desc{};
            Desc.Name = LayerKey;
            Desc.ClipPath = LayerVal.value("clip", std::string{});
            Desc.Additive = LayerVal.value("additive", false);
            Desc.Looping = LayerVal.value("looping", true);
            Desc.SpineFeatherWeight = std::clamp(LayerVal.value("spine_feather", 0.45f), 0.0f, 1.0f);
            Desc.ChestFeatherWeight = std::clamp(LayerVal.value("chest_feather", 0.85f), 0.0f, 1.0f);
            if (!Desc.ClipPath.empty()) {
                Parsed.UpperBodyLayers[LayerKey] = std::move(Desc);
            }
        }
    }

    OutProfile = std::move(Parsed);
    return true;
}

AnimGraphProfile BuildBuiltInDefaultProfile() {
    AnimGraphProfile Def{};
    Def.Name = "default";
    return Def;
}

}  // namespace

AnimGraphStore::AnimGraphStore() {
    Profiles["default"] = BuildBuiltInDefaultProfile();
}

bool AnimGraphStore::LoadFromFile(const platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) {
    std::string Text;
    if (!Vfs.ReadText(LogicalPath, Text)) {
        return false;
    }
    return LoadFromJsonString(Text);
}

bool AnimGraphStore::LoadFromJsonString(std::string_view JsonText) {
    const nlohmann::json Root = nlohmann::json::parse(JsonText, nullptr, false, true);
    if (!Root.is_object() || !Root.contains("profiles") || !Root["profiles"].is_object()) {
        return false;
    }

    std::unordered_map<std::string, AnimGraphProfile> Staged;
    std::string Err;
    for (const auto& [Key, Val] : Root["profiles"].items()) {
        AnimGraphProfile Prof{};
        if (!ParseProfileFromJson(Key, Val, Prof, Err)) {
            return false;
        }
        Staged[Key] = std::move(Prof);
    }
    if (Staged.empty()) {
        return false;
    }

    DefaultProfileName = Root.value("default_profile", std::string("default"));
    if (!Staged.contains(DefaultProfileName)) {
        DefaultProfileName.clear();
        for (const auto& [Key, Prof] : Staged) {
            (void)Prof;
            if (DefaultProfileName.empty() || Key < DefaultProfileName) {
                DefaultProfileName = Key;
            }
        }
    }
    Profiles = std::move(Staged);
    ++Revision;
    return true;
}

bool AnimGraphStore::SaveToFile(platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) const {
    const std::string Dump = core::ToCanonicalJsonText(Inspect());
    return Vfs.WriteTextAtomic(LogicalPath, Dump);
}

bool AnimGraphStore::PatchFromJson(const nlohmann::json& Patch, std::string& OutError) {
    if (!Patch.is_object()) {
        OutError = "AnimGraph patch must be a JSON object";
        return false;
    }

    auto Staged = Profiles;
    std::string StagedDefault = DefaultProfileName;

    if (Patch.contains("default_profile") && Patch["default_profile"].is_string()) {
        StagedDefault = Patch["default_profile"].get<std::string>();
    }

    const nlohmann::json* ProfilesObj = nullptr;
    if (Patch.contains("profiles") && Patch["profiles"].is_object()) {
        ProfilesObj = &Patch["profiles"];
    }

    if (ProfilesObj != nullptr) {
        for (const auto& [ProfKey, ProfPatch] : ProfilesObj->items()) {
            nlohmann::json Merged = Staged.contains(ProfKey) ? SerializeProfileToJson(Staged[ProfKey])
                                                             : SerializeProfileToJson(BuildBuiltInDefaultProfile());
            if (!ProfPatch.is_object()) {
                OutError = "Profile entry must be an object";
                return false;
            }
            Merged.merge_patch(ProfPatch);
            AnimGraphProfile Parsed{};
            if (!ParseProfileFromJson(ProfKey, Merged, Parsed, OutError)) {
                return false;
            }
            Staged[ProfKey] = std::move(Parsed);
        }
    } else {
        // Patch applied directly to default profile.
        const std::string& TargetKey = StagedDefault;
        nlohmann::json Merged = Staged.contains(TargetKey) ? SerializeProfileToJson(Staged[TargetKey])
                                                           : SerializeProfileToJson(BuildBuiltInDefaultProfile());
        Merged.merge_patch(Patch);
        AnimGraphProfile Parsed{};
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

const AnimGraphProfile* AnimGraphStore::FindProfile(std::string_view ProfileName) const noexcept {
    if (!ProfileName.empty()) {
        for (const auto& [Key, Prof] : Profiles) {
            if (Key == ProfileName) {
                return &Prof;
            }
        }
    }
    if (const auto DefIt = Profiles.find(DefaultProfileName); DefIt != Profiles.end()) {
        return &DefIt->second;
    }
    if (!Profiles.empty()) {
        const auto BestIt = std::ranges::min_element(Profiles, [](const auto& Lhs, const auto& Rhs) {
            return Lhs.first < Rhs.first;
        });
        return &BestIt->second;
    }
    return nullptr;
}

nlohmann::json AnimGraphStore::Inspect() const {
    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const auto& [Key, Prof] : Profiles) {
        ProfilesJson[Key] = SerializeProfileToJson(Prof);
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
    for (usize IdxI = 0; IdxI < Count; ++IdxI) {
        const core::Vec2 Pi = Samples[IdxI].VelocityLocal;
        const core::Vec2 Qi = SafeQuery - Pi;
        f32 MinInfluence = 1.0f;
        for (usize IdxJ = 0; IdxJ < Count; ++IdxJ) {
            if (IdxI == IdxJ) {
                continue;
            }
            const core::Vec2 Edge = Samples[IdxJ].VelocityLocal - Pi;
            const f32 EdgeLenSq = glm::dot(Edge, Edge);
            if (EdgeLenSq <= 1e-6f) {
                continue;
            }
            const f32 Influence = 1.0f - (glm::dot(Qi, Edge) / EdgeLenSq);
            MinInfluence = std::min(MinInfluence, Influence);
            if (MinInfluence <= 0.0f) {
                MinInfluence = 0.0f;
                break;
            }
        }
        OutWeights[IdxI] = std::max(0.0f, MinInfluence);
        WeightSum += OutWeights[IdxI];
    }

    if (WeightSum > 1e-6f) {
        const f32 InvSum = 1.0f / WeightSum;
        for (f32& Val : OutWeights) {
            Val *= InvSum;
        }
    } else {
        // Nearest-point fallback if degenerate sample layout.
        usize BestIdx = 0;
        f32 BestDistSq = 1e30f;
        for (usize Idx = 0; Idx < Count; ++Idx) {
            const core::Vec2 Diff = SafeQuery - Samples[Idx].VelocityLocal;
            const f32 DistSq = glm::dot(Diff, Diff);
            if (DistSq < BestDistSq) {
                BestDistSq = DistSq;
                BestIdx = Idx;
            }
        }
        OutWeights[BestIdx] = 1.0f;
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
    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        if (OptionalAvatar != nullptr) {
            const asset::HumanoidBoneId Bone = OptionalAvatar->FindBoneByJointIndex(static_cast<u32>(JIdx));
            if (Bone != asset::HumanoidBoneId::Invalid) {
                if (!asset::IsUpperBodyHumanoidBone(Bone)) {
                    OutMask[JIdx] = 0.0f;
                    continue;
                }
                if (Bone == asset::HumanoidBoneId::Spine) {
                    OutMask[JIdx] = std::clamp(SpineFeather, 0.0f, 1.0f);
                    continue;
                }
                if (Bone == asset::HumanoidBoneId::Chest) {
                    OutMask[JIdx] = std::clamp(ChestFeather, 0.0f, 1.0f);
                    continue;
                }
                OutMask[JIdx] = 1.0f;
                continue;
            }
        }

        // Unmapped twist/hair/coat joints inherit mask from their nearest ancestor!
        i32 Cursor = static_cast<i32>(JIdx);
        usize Hops = 0;
        while (Cursor >= 0 && std::cmp_less(Cursor, JointCount) && Hops < JointCount) {
            if (OptionalAvatar != nullptr) {
                const asset::HumanoidBoneId AncestorBone =
                    OptionalAvatar->FindBoneByJointIndex(static_cast<u32>(Cursor));
                if (AncestorBone != asset::HumanoidBoneId::Invalid) {
                    if (!asset::IsUpperBodyHumanoidBone(AncestorBone)) {
                        OutMask[JIdx] = 0.0f;
                    } else if (AncestorBone == asset::HumanoidBoneId::Spine) {
                        OutMask[JIdx] = std::clamp(SpineFeather, 0.0f, 1.0f);
                    } else if (AncestorBone == asset::HumanoidBoneId::Chest) {
                        OutMask[JIdx] = std::clamp(ChestFeather, 0.0f, 1.0f);
                    } else {
                        OutMask[JIdx] = 1.0f;
                    }
                    break;
                }
            }
            if (Cursor == UpperChestJoint && UpperChestJoint >= 0) {
                OutMask[JIdx] = 1.0f;
                break;
            }
            if (Cursor == ChestJoint && ChestJoint >= 0) {
                OutMask[JIdx] = std::clamp(ChestFeather, 0.0f, 1.0f);
                break;
            }
            if (Cursor == SpineJoint && SpineJoint >= 0) {
                OutMask[JIdx] = std::cmp_equal(Cursor, JIdx) ? std::clamp(SpineFeather, 0.0f, 1.0f) : 1.0f;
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

    for (usize JIdx = 0; JIdx < Count; ++JIdx) {
        const f32 JointW = std::clamp(BoneMask[JIdx] * GlobalW, 0.0f, 1.0f);
        if (JointW <= 1e-4f) {
            continue;
        }
        if (Additive) {
            const bool HasRef = JIdx < OptionalAdditiveRefPose.size();
            const core::Vec3 RefT =
                HasRef ? OptionalAdditiveRefPose[JIdx].Translation : Skeleton.Joints[JIdx].BindTranslation;
            const core::Quat RefR =
                HasRef ? OptionalAdditiveRefPose[JIdx].Rotation : Skeleton.Joints[JIdx].BindRotation;
            const core::Vec3 DeltaT = (LayerPose[JIdx].Translation - RefT) * JointW;
            const core::Quat RawDeltaR = glm::normalize(glm::inverse(RefR) * LayerPose[JIdx].Rotation);
            const core::Quat WeightedDeltaR = SlerpShortestQuat(IdentityQ, RawDeltaR, JointW);
            InOutBasePose[JIdx].Translation += DeltaT;
            InOutBasePose[JIdx].Rotation = glm::normalize(InOutBasePose[JIdx].Rotation * WeightedDeltaR);
        } else {
            InOutBasePose[JIdx].Translation =
                glm::mix(InOutBasePose[JIdx].Translation, LayerPose[JIdx].Translation, JointW);
            InOutBasePose[JIdx].Rotation =
                SlerpShortestQuat(InOutBasePose[JIdx].Rotation, LayerPose[JIdx].Rotation, JointW);
            InOutBasePose[JIdx].Scale = glm::mix(InOutBasePose[JIdx].Scale, LayerPose[JIdx].Scale, JointW);
        }
    }
}

const char* LocomotionAnimStateToKey(LocomotionAnimState State) noexcept {
    switch (State) {
        case LocomotionAnimState::Grounded:
            return "Grounded";
        case LocomotionAnimState::Jumping:
            return "Jumping";
        case LocomotionAnimState::CustomState:
            return "CustomState";
        case LocomotionAnimState::Ragdoll:
            return "Ragdoll";
        case LocomotionAnimState::GetUpFront:
            return "GetUpFront";
        case LocomotionAnimState::GetUpBack:
            return "GetUpBack";
        default:
            return "Grounded";
    }
}

}  // namespace plana::anim
