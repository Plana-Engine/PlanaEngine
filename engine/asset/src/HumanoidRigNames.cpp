#include <algorithm>
#include <array>
#include <cctype>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/asset/HumanoidTypes.h"
#include "plana/core/AsciiText.h"

namespace plana::asset {

namespace {

[[nodiscard]] std::string NormalizeRigJointName(std::string_view RawName) {
    std::string Name(RawName);
    if (const usize Colon = Name.rfind(':'); Colon != std::string::npos) {
        Name = Name.substr(Colon + 1u);
    }
    if (const usize Pipe = Name.rfind('|'); Pipe != std::string::npos) {
        Name = Name.substr(Pipe + 1u);
    }
    std::string Lower = core::ToLowerAscii(Name);
    if (Lower.starts_with("def-") || Lower.starts_with("org-") || Lower.starts_with("mch-")) {
        Lower = Lower.substr(4u);
    }
    if (Lower.starts_with("f_")) {
        Lower = Lower.substr(2u);
    }
    if (Lower.starts_with("mixamorig")) {
        usize Skip = 9u;
        while (Skip < Lower.size() && (std::isdigit(static_cast<u8>(Lower[Skip])) != 0 || Lower[Skip] == '_')) {
            ++Skip;
        }
        Lower = Lower.substr(Skip);
    }
    if (Lower.starts_with("j_bip_c_")) {
        Lower = Lower.substr(8u);
    } else if (Lower.starts_with("j_bip_l_")) {
        Lower = "left" + Lower.substr(8u);
    } else if (Lower.starts_with("j_bip_r_")) {
        Lower = "right" + Lower.substr(8u);
    }
    if (Lower.size() > 2u && (Lower.ends_with(".l") || Lower.ends_with("_l"))) {
        Lower = "left" + Lower.substr(0u, Lower.size() - 2u);
    } else if (Lower.size() > 2u && (Lower.ends_with(".r") || Lower.ends_with("_r"))) {
        Lower = "right" + Lower.substr(0u, Lower.size() - 2u);
    }
    return core::ToLowerAsciiLettersAndDigits(Lower);
}

using BoneAlias = std::pair<std::string_view, HumanoidBoneId>;

constexpr std::array<BoneAlias, 10> CenterBoneAliases = {{
    {"pelvis", HumanoidBoneId::Hips},
    {"torso", HumanoidBoneId::Hips},
    {"spine01", HumanoidBoneId::Spine},
    {"spine1", HumanoidBoneId::Chest},
    {"spine02", HumanoidBoneId::Chest},
    {"spine2", HumanoidBoneId::UpperChest},
    {"spine03", HumanoidBoneId::UpperChest},
    {"spine04", HumanoidBoneId::UpperChest},
    {"spine05", HumanoidBoneId::UpperChest},
    {"neck01", HumanoidBoneId::Neck},
}};

struct SideBones {
    std::string_view Prefix;
    std::array<BoneAlias, 19> Aliases;
    HumanoidBoneId FirstFingerBone;
};

constexpr SideBones LeftSide{
    .Prefix = "left",
    .Aliases = {{
        {"upleg", HumanoidBoneId::LeftUpperLeg},
        {"thigh", HumanoidBoneId::LeftUpperLeg},
        {"upperleg01", HumanoidBoneId::LeftUpperLeg},
        {"leg", HumanoidBoneId::LeftLowerLeg},
        {"calf", HumanoidBoneId::LeftLowerLeg},
        {"shin", HumanoidBoneId::LeftLowerLeg},
        {"lowerleg01", HumanoidBoneId::LeftLowerLeg},
        {"ankle", HumanoidBoneId::LeftFoot},
        {"toebase", HumanoidBoneId::LeftToes},
        {"ball", HumanoidBoneId::LeftToes},
        {"toe", HumanoidBoneId::LeftToes},
        {"toe11", HumanoidBoneId::LeftToes},
        {"clavicle", HumanoidBoneId::LeftShoulder},
        {"shoulder01", HumanoidBoneId::LeftShoulder},
        {"arm", HumanoidBoneId::LeftUpperArm},
        {"upperarm01", HumanoidBoneId::LeftUpperArm},
        {"forearm", HumanoidBoneId::LeftLowerArm},
        {"lowerarm01", HumanoidBoneId::LeftLowerArm},
        {"wrist", HumanoidBoneId::LeftHand},
    }},
    .FirstFingerBone = HumanoidBoneId::LeftThumbMetacarpal,
};

constexpr SideBones RightSide{
    .Prefix = "right",
    .Aliases = {{
        {"upleg", HumanoidBoneId::RightUpperLeg},
        {"thigh", HumanoidBoneId::RightUpperLeg},
        {"upperleg01", HumanoidBoneId::RightUpperLeg},
        {"leg", HumanoidBoneId::RightLowerLeg},
        {"calf", HumanoidBoneId::RightLowerLeg},
        {"shin", HumanoidBoneId::RightLowerLeg},
        {"lowerleg01", HumanoidBoneId::RightLowerLeg},
        {"ankle", HumanoidBoneId::RightFoot},
        {"toebase", HumanoidBoneId::RightToes},
        {"ball", HumanoidBoneId::RightToes},
        {"toe", HumanoidBoneId::RightToes},
        {"toe11", HumanoidBoneId::RightToes},
        {"clavicle", HumanoidBoneId::RightShoulder},
        {"shoulder01", HumanoidBoneId::RightShoulder},
        {"arm", HumanoidBoneId::RightUpperArm},
        {"upperarm01", HumanoidBoneId::RightUpperArm},
        {"forearm", HumanoidBoneId::RightLowerArm},
        {"lowerarm01", HumanoidBoneId::RightLowerArm},
        {"wrist", HumanoidBoneId::RightHand},
    }},
    .FirstFingerBone = HumanoidBoneId::RightThumbMetacarpal,
};

constexpr std::array<std::string_view, 5> FingerNames = {"thumb", "index", "middle", "ring", "pinky"};
constexpr usize BonesPerFinger = 3;

// "index2", "index02" and "handindex2" are all the second index finger bone from the palm.
[[nodiscard]] HumanoidBoneId MatchFingerBone(std::string_view NameOnSide, HumanoidBoneId FirstFingerBone) {
    if (NameOnSide.starts_with("hand")) {
        NameOnSide.remove_prefix(4u);
    }
    for (usize Finger = 0; Finger < FingerNames.size(); ++Finger) {
        if (!NameOnSide.starts_with(FingerNames[Finger])) {
            continue;
        }
        std::string_view Number = NameOnSide.substr(FingerNames[Finger].size());
        if (Number.starts_with('0')) {
            Number.remove_prefix(1u);
        }
        if (Number != "1" && Number != "2" && Number != "3") {
            return HumanoidBoneId::Invalid;
        }
        const auto BoneInFinger = static_cast<usize>(Number.front() - '1');
        return static_cast<HumanoidBoneId>(
            static_cast<usize>(FirstFingerBone) + Finger * BonesPerFinger + BoneInFinger
        );
    }
    return HumanoidBoneId::Invalid;
}

[[nodiscard]] HumanoidBoneId FindBoneAlias(std::span<const BoneAlias> Aliases, std::string_view Name) {
    const auto Found = std::ranges::find(Aliases, Name, &BoneAlias::first);
    return Found != Aliases.end() ? Found->second : HumanoidBoneId::Invalid;
}

[[nodiscard]] HumanoidBoneId MatchHumanoidBoneAlias(std::string_view Clean) {
    if (const HumanoidBoneId Exact = ParseHumanoidBoneId(Clean); Exact != HumanoidBoneId::Invalid) {
        return Exact;
    }
    for (const SideBones& Side : {LeftSide, RightSide}) {
        if (Clean.starts_with(Side.Prefix)) {
            const std::string_view NameOnSide = Clean.substr(Side.Prefix.size());
            const HumanoidBoneId Limb = FindBoneAlias(Side.Aliases, NameOnSide);
            return Limb != HumanoidBoneId::Invalid ? Limb : MatchFingerBone(NameOnSide, Side.FirstFingerBone);
        }
    }
    return FindBoneAlias(CenterBoneAliases, Clean);
}

void MapBoneToJoint(
    const SkeletonAssetData& Skeleton,
    const std::vector<core::Mat4>& BindModel,
    usize JointIndex,
    HumanoidBoneMapping& Out
) {
    Out.JointIndex = static_cast<i32>(JointIndex);
    Out.JointName = Skeleton.Joints[JointIndex].Name;
    Out.BindModelRotation = core::ExtractRotation(BindModel[JointIndex]);
    Out.TPoseModelRotation = Out.BindModelRotation;
}

void MapHumanoidBonesByName(
    const SkeletonAssetData& Skeleton,
    const std::vector<core::Mat4>& BindModel,
    HumanoidAvatarData& Avatar
) {
    std::optional<usize> RootJoint;
    for (usize JointIndex = 0; JointIndex < Skeleton.Joints.size(); ++JointIndex) {
        const std::string Clean = NormalizeRigJointName(Skeleton.Joints[JointIndex].Name);
        if (Clean == "root" && !RootJoint) {
            RootJoint = JointIndex;
        }
        const HumanoidBoneId Matched = MatchHumanoidBoneAlias(Clean);
        if (Matched == HumanoidBoneId::Invalid) {
            continue;
        }
        if (HumanoidBoneMapping& Bone = Avatar.Bones[static_cast<usize>(Matched)]; !Bone.IsMapped()) {
            MapBoneToJoint(Skeleton, BindModel, JointIndex, Bone);
        }
    }

    HumanoidBoneMapping& Hips = Avatar.Bones[static_cast<usize>(HumanoidBoneId::Hips)];
    if (!Hips.IsMapped() && RootJoint) {
        MapBoneToJoint(Skeleton, BindModel, *RootJoint, Hips);
    }
}

void MeasureAvatarHeights(const std::vector<core::Mat4>& BindModel, HumanoidAvatarData& Avatar) {
    const auto JointHeightM = [&](HumanoidBoneId Bone) -> std::optional<f32> {
        const i32 JointIndex = Avatar.FindJointIndex(Bone);
        return JointIndex >= 0 ? std::optional(BindModel[static_cast<usize>(JointIndex)][3].y) : std::nullopt;
    };
    f32 GroundY = 0.0f;
    for (const HumanoidBoneId Foot :
         {HumanoidBoneId::LeftToes, HumanoidBoneId::RightToes, HumanoidBoneId::LeftFoot, HumanoidBoneId::RightFoot}) {
        GroundY = std::min(GroundY, JointHeightM(Foot).value_or(0.0f));
    }
    if (const std::optional<f32> HipsY = JointHeightM(HumanoidBoneId::Hips)) {
        Avatar.ReferenceHipsHeightM = std::max(0.15f, *HipsY - GroundY);
    }
    if (const std::optional<f32> HeadY = JointHeightM(HumanoidBoneId::Head)) {
        constexpr f32 HeadJointToCrownM = 0.18f;
        Avatar.TotalHeightM = std::max(Avatar.ReferenceHipsHeightM + 0.3f, *HeadY + HeadJointToCrownM - GroundY);
    }
}

}  // namespace

HumanoidAvatarData BuildHeuristicAvatarFromSkeleton(const SkeletonAssetData& Skeleton) {
    HumanoidAvatarData Avatar{};
    Avatar.SkeletonLogicalPath = Skeleton.LogicalPath;
    if (Skeleton.Joints.empty()) {
        return Avatar;
    }

    std::vector<core::Mat4> BindModel;
    ComputeSkeletonBindModelMatrices(Skeleton, BindModel);
    MapHumanoidBonesByName(Skeleton, BindModel, Avatar);
    MeasureAvatarHeights(BindModel, Avatar);
    CalibrateHumanoidTPoseRotations(BindModel, Avatar);
    PopulateDefaultHumanoidSockets(Avatar);
    return Avatar;
}

}  // namespace plana::asset
