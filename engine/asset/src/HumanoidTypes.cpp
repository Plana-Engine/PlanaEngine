#include "plana/asset/HumanoidTypes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonRead.h"

namespace plana::asset {

namespace {

struct BoneMetaEntry {
    HumanoidBoneId Id;
    const char* VrmName;
    const char* PascalName;
    HumanoidBoneId Parent;
    bool Required;

    constexpr BoneMetaEntry(
        HumanoidBoneId InId,
        const char* InVrmName,
        const char* InPascalName,
        HumanoidBoneId InParent,
        bool InRequired
    ) noexcept
        : Id(InId)
        , VrmName(InVrmName)
        , PascalName(InPascalName)
        , Parent(InParent)
        , Required(InRequired) {}
};

constexpr std::array<BoneMetaEntry, HumanoidBoneCount> BoneTable = {{
    {HumanoidBoneId::Hips, "hips", "Hips", HumanoidBoneId::Invalid, true},
    {HumanoidBoneId::Spine, "spine", "Spine", HumanoidBoneId::Hips, true},
    {HumanoidBoneId::Chest, "chest", "Chest", HumanoidBoneId::Spine, false},
    {HumanoidBoneId::UpperChest, "upperChest", "UpperChest", HumanoidBoneId::Chest, false},
    {HumanoidBoneId::Neck, "neck", "Neck", HumanoidBoneId::UpperChest, false},
    {HumanoidBoneId::Head, "head", "Head", HumanoidBoneId::Neck, true},
    {HumanoidBoneId::LeftEye, "leftEye", "LeftEye", HumanoidBoneId::Head, false},
    {HumanoidBoneId::RightEye, "rightEye", "RightEye", HumanoidBoneId::Head, false},
    {HumanoidBoneId::Jaw, "jaw", "Jaw", HumanoidBoneId::Head, false},

    {HumanoidBoneId::LeftUpperLeg, "leftUpperLeg", "LeftUpperLeg", HumanoidBoneId::Hips, true},
    {HumanoidBoneId::LeftLowerLeg, "leftLowerLeg", "LeftLowerLeg", HumanoidBoneId::LeftUpperLeg, true},
    {HumanoidBoneId::LeftFoot, "leftFoot", "LeftFoot", HumanoidBoneId::LeftLowerLeg, true},
    {HumanoidBoneId::LeftToes, "leftToes", "LeftToes", HumanoidBoneId::LeftFoot, false},

    {HumanoidBoneId::RightUpperLeg, "rightUpperLeg", "RightUpperLeg", HumanoidBoneId::Hips, true},
    {HumanoidBoneId::RightLowerLeg, "rightLowerLeg", "RightLowerLeg", HumanoidBoneId::RightUpperLeg, true},
    {HumanoidBoneId::RightFoot, "rightFoot", "RightFoot", HumanoidBoneId::RightLowerLeg, true},
    {HumanoidBoneId::RightToes, "rightToes", "RightToes", HumanoidBoneId::RightFoot, false},

    {HumanoidBoneId::LeftShoulder, "leftShoulder", "LeftShoulder", HumanoidBoneId::UpperChest, false},
    {HumanoidBoneId::LeftUpperArm, "leftUpperArm", "LeftUpperArm", HumanoidBoneId::LeftShoulder, true},
    {HumanoidBoneId::LeftLowerArm, "leftLowerArm", "LeftLowerArm", HumanoidBoneId::LeftUpperArm, true},
    {HumanoidBoneId::LeftHand, "leftHand", "LeftHand", HumanoidBoneId::LeftLowerArm, true},

    {HumanoidBoneId::RightShoulder, "rightShoulder", "RightShoulder", HumanoidBoneId::UpperChest, false},
    {HumanoidBoneId::RightUpperArm, "rightUpperArm", "RightUpperArm", HumanoidBoneId::RightShoulder, true},
    {HumanoidBoneId::RightLowerArm, "rightLowerArm", "RightLowerArm", HumanoidBoneId::RightUpperArm, true},
    {HumanoidBoneId::RightHand, "rightHand", "RightHand", HumanoidBoneId::RightLowerArm, true},

    {HumanoidBoneId::LeftThumbMetacarpal,
     "leftThumbMetacarpal",
     "LeftThumbMetacarpal",
     HumanoidBoneId::LeftHand,
     false},
    {HumanoidBoneId::LeftThumbProximal,
     "leftThumbProximal",
     "LeftThumbProximal",
     HumanoidBoneId::LeftThumbMetacarpal,
     false},
    {HumanoidBoneId::LeftThumbDistal, "leftThumbDistal", "LeftThumbDistal", HumanoidBoneId::LeftThumbProximal, false},
    {HumanoidBoneId::LeftIndexProximal, "leftIndexProximal", "LeftIndexProximal", HumanoidBoneId::LeftHand, false},
    {HumanoidBoneId::LeftIndexIntermediate,
     "leftIndexIntermediate",
     "LeftIndexIntermediate",
     HumanoidBoneId::LeftIndexProximal,
     false},
    {HumanoidBoneId::LeftIndexDistal,
     "leftIndexDistal",
     "LeftIndexDistal",
     HumanoidBoneId::LeftIndexIntermediate,
     false},
    {HumanoidBoneId::LeftMiddleProximal, "leftMiddleProximal", "LeftMiddleProximal", HumanoidBoneId::LeftHand, false},
    {HumanoidBoneId::LeftMiddleIntermediate,
     "leftMiddleIntermediate",
     "LeftMiddleIntermediate",
     HumanoidBoneId::LeftMiddleProximal,
     false},
    {HumanoidBoneId::LeftMiddleDistal,
     "leftMiddleDistal",
     "LeftMiddleDistal",
     HumanoidBoneId::LeftMiddleIntermediate,
     false},
    {HumanoidBoneId::LeftRingProximal, "leftRingProximal", "LeftRingProximal", HumanoidBoneId::LeftHand, false},
    {HumanoidBoneId::LeftRingIntermediate,
     "leftRingIntermediate",
     "LeftRingIntermediate",
     HumanoidBoneId::LeftRingProximal,
     false},
    {HumanoidBoneId::LeftRingDistal, "leftRingDistal", "LeftRingDistal", HumanoidBoneId::LeftRingIntermediate, false},
    {HumanoidBoneId::LeftLittleProximal, "leftLittleProximal", "LeftLittleProximal", HumanoidBoneId::LeftHand, false},
    {HumanoidBoneId::LeftLittleIntermediate,
     "leftLittleIntermediate",
     "LeftLittleIntermediate",
     HumanoidBoneId::LeftLittleProximal,
     false},
    {HumanoidBoneId::LeftLittleDistal,
     "leftLittleDistal",
     "LeftLittleDistal",
     HumanoidBoneId::LeftLittleIntermediate,
     false},

    {HumanoidBoneId::RightThumbMetacarpal,
     "rightThumbMetacarpal",
     "RightThumbMetacarpal",
     HumanoidBoneId::RightHand,
     false},
    {HumanoidBoneId::RightThumbProximal,
     "rightThumbProximal",
     "RightThumbProximal",
     HumanoidBoneId::RightThumbMetacarpal,
     false},
    {HumanoidBoneId::RightThumbDistal,
     "rightThumbDistal",
     "RightThumbDistal",
     HumanoidBoneId::RightThumbProximal,
     false},
    {HumanoidBoneId::RightIndexProximal, "rightIndexProximal", "RightIndexProximal", HumanoidBoneId::RightHand, false},
    {HumanoidBoneId::RightIndexIntermediate,
     "rightIndexIntermediate",
     "RightIndexIntermediate",
     HumanoidBoneId::RightIndexProximal,
     false},
    {HumanoidBoneId::RightIndexDistal,
     "rightIndexDistal",
     "RightIndexDistal",
     HumanoidBoneId::RightIndexIntermediate,
     false},
    {HumanoidBoneId::RightMiddleProximal,
     "rightMiddleProximal",
     "RightMiddleProximal",
     HumanoidBoneId::RightHand,
     false},
    {HumanoidBoneId::RightMiddleIntermediate,
     "rightMiddleIntermediate",
     "RightMiddleIntermediate",
     HumanoidBoneId::RightMiddleProximal,
     false},
    {HumanoidBoneId::RightMiddleDistal,
     "rightMiddleDistal",
     "RightMiddleDistal",
     HumanoidBoneId::RightMiddleIntermediate,
     false},
    {HumanoidBoneId::RightRingProximal, "rightRingProximal", "RightRingProximal", HumanoidBoneId::RightHand, false},
    {HumanoidBoneId::RightRingIntermediate,
     "rightRingIntermediate",
     "RightRingIntermediate",
     HumanoidBoneId::RightRingProximal,
     false},
    {HumanoidBoneId::RightRingDistal,
     "rightRingDistal",
     "RightRingDistal",
     HumanoidBoneId::RightRingIntermediate,
     false},
    {HumanoidBoneId::RightLittleProximal,
     "rightLittleProximal",
     "RightLittleProximal",
     HumanoidBoneId::RightHand,
     false},
    {HumanoidBoneId::RightLittleIntermediate,
     "rightLittleIntermediate",
     "RightLittleIntermediate",
     HumanoidBoneId::RightLittleProximal,
     false},
    {HumanoidBoneId::RightLittleDistal,
     "rightLittleDistal",
     "RightLittleDistal",
     HumanoidBoneId::RightLittleIntermediate,
     false},
}};

constexpr bool EqualsAlnumIgnoreCase(std::string_view Lhs, std::string_view Rhs) noexcept {
    usize IndexA = 0;
    usize IndexB = 0;
    const auto IsAsciiAlnum = [](char Ch) constexpr noexcept {
        return (Ch >= '0' && Ch <= '9') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= 'a' && Ch <= 'z');
    };
    const auto ToLowerAscii = [](char Ch) constexpr noexcept {
        return (Ch >= 'A' && Ch <= 'Z') ? static_cast<char>(Ch - 'A' + 'a') : Ch;
    };
    while (true) {
        while (IndexA < Lhs.size() && !IsAsciiAlnum(Lhs[IndexA])) {
            ++IndexA;
        }
        while (IndexB < Rhs.size() && !IsAsciiAlnum(Rhs[IndexB])) {
            ++IndexB;
        }
        if (IndexA == Lhs.size() || IndexB == Rhs.size()) {
            return IndexA == Lhs.size() && IndexB == Rhs.size();
        }
        if (ToLowerAscii(Lhs[IndexA]) != ToLowerAscii(Rhs[IndexB])) {
            return false;
        }
        ++IndexA;
        ++IndexB;
    }
}

std::string NormalizeTokenLower(std::string_view Raw) {
    std::string Out;
    Out.reserve(Raw.size());
    for (const char Ch : Raw) {
        if (std::isalnum(static_cast<unsigned char>(Ch)) != 0) {
            Out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(Ch))));
        }
    }
    return Out;
}

bool ParseQuatWxyzJson(const nlohmann::json& Array, core::Quat& OutQuat) {
    if (!Array.is_array() || Array.size() != 4u) {
        return false;
    }
    std::array<f32, 4> Values{};
    for (usize Index = 0; Index < 4u; ++Index) {
        if (!Array[Index].is_number()) {
            return false;
        }
        Values[Index] = static_cast<f32>(Array[Index].get<f64>());
        if (!std::isfinite(Values[Index])) {
            return false;
        }
    }
    const core::Quat Raw{Values[0], Values[1], Values[2], Values[3]};
    const f32 LengthSquared = glm::dot(Raw, Raw);
    OutQuat = (LengthSquared > 1e-8f) ? glm::normalize(Raw) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    return true;
}

bool ParseVec3Json(const nlohmann::json& Array, core::Vec3& OutVector) {
    if (!Array.is_array() || Array.size() != 3u) {
        return false;
    }
    for (usize Index = 0; Index < 3u; ++Index) {
        if (!Array[Index].is_number()) {
            return false;
        }
        const auto Value = static_cast<f32>(Array[Index].get<f64>());
        if (!std::isfinite(Value)) {
            return false;
        }
        OutVector[static_cast<int>(Index)] = Value;
    }
    return true;
}

core::Quat ShortestArcQuat(const core::Vec3& FromUnit, const core::Vec3& ToUnit) noexcept {
    const f32 CosTheta = glm::clamp(glm::dot(FromUnit, ToUnit), -1.0f, 1.0f);
    if (CosTheta > 0.99995f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (CosTheta < -0.99995f) {
        core::Vec3 Orthogonal = glm::cross(core::Vec3{0.0f, 0.0f, 1.0f}, FromUnit);
        if (glm::dot(Orthogonal, Orthogonal) < 1e-6f) {
            Orthogonal = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, FromUnit);
        }
        Orthogonal = glm::normalize(Orthogonal);
        return core::Quat{0.0f, Orthogonal.x, Orthogonal.y, Orthogonal.z};
    }
    const core::Vec3 Axis = glm::cross(FromUnit, ToUnit);
    const f32 S = std::sqrt((1.0f + CosTheta) * 2.0f);
    const f32 InverseS = 1.0f / S;
    return glm::normalize(core::Quat{S * 0.5f, Axis.x * InverseS, Axis.y * InverseS, Axis.z * InverseS});
}

}  // namespace

const char* HumanoidBoneIdToVrmName(HumanoidBoneId Bone) noexcept {
    const auto Index = static_cast<usize>(Bone);
    if (Index < BoneTable.size()) {
        return BoneTable[Index].VrmName;
    }
    return "invalid";
}

const char* HumanoidBoneIdToPascalName(HumanoidBoneId Bone) noexcept {
    const auto Index = static_cast<usize>(Bone);
    if (Index < BoneTable.size()) {
        return BoneTable[Index].PascalName;
    }
    return "Invalid";
}

HumanoidBoneId ParseHumanoidBoneId(std::string_view Name) noexcept {
    if (Name.empty()) {
        return HumanoidBoneId::Invalid;
    }
    for (const BoneMetaEntry& Entry : BoneTable) {
        if (EqualsAlnumIgnoreCase(Entry.VrmName, Name)) {
            return Entry.Id;
        }
    }
    // VRM 0.x thumb naming aliases:
    // VRM 0.x used thumbProximal / thumbIntermediate / thumbDistal instead of
    // metacarpal/proximal/distal.
    if (EqualsAlnumIgnoreCase(Name, "leftthumbintermediate")) {
        return HumanoidBoneId::LeftThumbProximal;
    }
    if (EqualsAlnumIgnoreCase(Name, "rightthumbintermediate")) {
        return HumanoidBoneId::RightThumbProximal;
    }
    return HumanoidBoneId::Invalid;
}

HumanoidBoneId ParseVrm0HumanoidBoneId(std::string_view Name) noexcept {
    if (Name.empty()) {
        return HumanoidBoneId::Invalid;
    }
    // VRM 0.x names the 3 thumb segments thumbProximal (metacarpal) / thumbIntermediate (proximal)
    // / thumbDistal (distal), whereas VRM 1.0 uses thumbMetacarpal / thumbProximal / thumbDistal.
    if (EqualsAlnumIgnoreCase(Name, "leftthumbproximal")) {
        return HumanoidBoneId::LeftThumbMetacarpal;
    }
    if (EqualsAlnumIgnoreCase(Name, "leftthumbintermediate")) {
        return HumanoidBoneId::LeftThumbProximal;
    }
    if (EqualsAlnumIgnoreCase(Name, "rightthumbproximal")) {
        return HumanoidBoneId::RightThumbMetacarpal;
    }
    if (EqualsAlnumIgnoreCase(Name, "rightthumbintermediate")) {
        return HumanoidBoneId::RightThumbProximal;
    }
    return ParseHumanoidBoneId(Name);
}

bool IsRequiredHumanoidBone(HumanoidBoneId Bone) noexcept {
    const auto Index = static_cast<usize>(Bone);
    return Index < BoneTable.size() && BoneTable[Index].Required;
}

HumanoidBoneId GetHumanoidParentBone(HumanoidBoneId Bone) noexcept {
    const auto Index = static_cast<usize>(Bone);
    if (Index < BoneTable.size()) {
        return BoneTable[Index].Parent;
    }
    return HumanoidBoneId::Invalid;
}

bool IsUpperBodyHumanoidBone(HumanoidBoneId Bone) noexcept {
    switch (Bone) {
        case HumanoidBoneId::Hips:
        case HumanoidBoneId::LeftUpperLeg:
        case HumanoidBoneId::LeftLowerLeg:
        case HumanoidBoneId::LeftFoot:
        case HumanoidBoneId::LeftToes:
        case HumanoidBoneId::RightUpperLeg:
        case HumanoidBoneId::RightLowerLeg:
        case HumanoidBoneId::RightFoot:
        case HumanoidBoneId::RightToes:
        case HumanoidBoneId::Count:
        case HumanoidBoneId::Invalid:
            return false;
        default:
            return true;
    }
}

const char* ExpressionPresetIdToString(ExpressionPresetId Preset) noexcept {
    switch (Preset) {
        case ExpressionPresetId::Neutral:
            return "neutral";
        case ExpressionPresetId::Happy:
            return "happy";
        case ExpressionPresetId::Angry:
            return "angry";
        case ExpressionPresetId::Sad:
            return "sad";
        case ExpressionPresetId::Relaxed:
            return "relaxed";
        case ExpressionPresetId::Surprised:
            return "surprised";
        case ExpressionPresetId::Blink:
            return "blink";
        case ExpressionPresetId::BlinkLeft:
            return "blinkLeft";
        case ExpressionPresetId::BlinkRight:
            return "blinkRight";
        case ExpressionPresetId::Aa:
            return "aa";
        case ExpressionPresetId::Ih:
            return "ih";
        case ExpressionPresetId::Ou:
            return "ou";
        case ExpressionPresetId::Ee:
            return "ee";
        case ExpressionPresetId::Oh:
            return "oh";
        case ExpressionPresetId::LookUp:
            return "lookUp";
        case ExpressionPresetId::LookDown:
            return "lookDown";
        case ExpressionPresetId::LookLeft:
            return "lookLeft";
        case ExpressionPresetId::LookRight:
            return "lookRight";
        default:
            return "invalid";
    }
}

ExpressionPresetId ParseExpressionPresetId(std::string_view Name) noexcept {
    if (EqualsAlnumIgnoreCase(Name, "neutral")) {
        return ExpressionPresetId::Neutral;
    }
    if (EqualsAlnumIgnoreCase(Name, "happy") || EqualsAlnumIgnoreCase(Name, "joy")) {
        return ExpressionPresetId::Happy;
    }
    if (EqualsAlnumIgnoreCase(Name, "angry")) {
        return ExpressionPresetId::Angry;
    }
    if (EqualsAlnumIgnoreCase(Name, "sad") || EqualsAlnumIgnoreCase(Name, "sorrow")) {
        return ExpressionPresetId::Sad;
    }
    if (EqualsAlnumIgnoreCase(Name, "relaxed") || EqualsAlnumIgnoreCase(Name, "fun")) {
        return ExpressionPresetId::Relaxed;
    }
    if (EqualsAlnumIgnoreCase(Name, "surprised")) {
        return ExpressionPresetId::Surprised;
    }
    if (EqualsAlnumIgnoreCase(Name, "blink")) {
        return ExpressionPresetId::Blink;
    }
    if (EqualsAlnumIgnoreCase(Name, "blinkleft") || EqualsAlnumIgnoreCase(Name, "blinkl")) {
        return ExpressionPresetId::BlinkLeft;
    }
    if (EqualsAlnumIgnoreCase(Name, "blinkright") || EqualsAlnumIgnoreCase(Name, "blinkr")) {
        return ExpressionPresetId::BlinkRight;
    }
    if (EqualsAlnumIgnoreCase(Name, "aa") || EqualsAlnumIgnoreCase(Name, "a")) {
        return ExpressionPresetId::Aa;
    }
    if (EqualsAlnumIgnoreCase(Name, "ih") || EqualsAlnumIgnoreCase(Name, "i")) {
        return ExpressionPresetId::Ih;
    }
    if (EqualsAlnumIgnoreCase(Name, "ou") || EqualsAlnumIgnoreCase(Name, "u")) {
        return ExpressionPresetId::Ou;
    }
    if (EqualsAlnumIgnoreCase(Name, "ee") || EqualsAlnumIgnoreCase(Name, "e")) {
        return ExpressionPresetId::Ee;
    }
    if (EqualsAlnumIgnoreCase(Name, "oh") || EqualsAlnumIgnoreCase(Name, "o")) {
        return ExpressionPresetId::Oh;
    }
    if (EqualsAlnumIgnoreCase(Name, "lookup")) {
        return ExpressionPresetId::LookUp;
    }
    if (EqualsAlnumIgnoreCase(Name, "lookdown")) {
        return ExpressionPresetId::LookDown;
    }
    if (EqualsAlnumIgnoreCase(Name, "lookleft")) {
        return ExpressionPresetId::LookLeft;
    }
    if (EqualsAlnumIgnoreCase(Name, "lookright")) {
        return ExpressionPresetId::LookRight;
    }
    return ExpressionPresetId::Invalid;
}

u32 HumanoidAvatarData::MappedBoneCount() const noexcept {
    u32 Total = 0;
    for (const HumanoidBoneMapping& Entry : Bones) {
        if (Entry.IsMapped()) {
            ++Total;
        }
    }
    return Total;
}

bool HumanoidAvatarData::HasRequiredHumanoidBones() const noexcept {
    for (usize Index = 0; Index < HumanoidBoneCount; ++Index) {
        if (BoneTable[Index].Required && !Bones[Index].IsMapped()) {
            return false;
        }
    }
    return true;
}

i32 HumanoidAvatarData::FindJointIndex(HumanoidBoneId Bone) const noexcept {
    const auto Index = static_cast<usize>(Bone);
    if (Index < Bones.size()) {
        return Bones[Index].JointIndex;
    }
    return -1;
}

HumanoidBoneId HumanoidAvatarData::FindBoneByJointIndex(u32 JointIndex) const noexcept {
    for (usize Index = 0; Index < Bones.size(); ++Index) {
        if (Bones[Index].JointIndex >= 0 && std::cmp_equal(Bones[Index].JointIndex, JointIndex)) {
            return static_cast<HumanoidBoneId>(Index);
        }
    }
    return HumanoidBoneId::Invalid;
}

const BoneSocketDescription* HumanoidAvatarData::FindSocket(std::string_view SocketName) const noexcept {
    for (const BoneSocketDescription& Socket : Sockets) {
        if (Socket.Name == SocketName) {
            return &Socket;
        }
    }
    return nullptr;
}

const ExpressionBindingDescription* HumanoidAvatarData::FindExpressionPreset(ExpressionPresetId Preset) const noexcept {
    if (Preset == ExpressionPresetId::Invalid) {
        return nullptr;
    }
    for (const ExpressionBindingDescription& Expression : Expressions) {
        if (Expression.Preset == Preset) {
            return &Expression;
        }
    }
    return nullptr;
}

u32 SpringBoneSetDescription::TotalJointCount() const noexcept {
    usize Count = 0;
    for (const SpringBoneSpringDescription& Spring : Springs) {
        Count += Spring.Joints.size();
    }
    return static_cast<u32>(Count);
}

void HumanoidAvatarData::ResolveJointIndices(const SkeletonAssetData& Skeleton) {
    const auto ResolveSpringJoint = [&Skeleton](const std::string& Name, i32& InOutIndex) {
        if (!Name.empty()) {
            InOutIndex = Skeleton.FindJointIndexByName(Name);
        }
        if (InOutIndex >= 0 && std::cmp_greater_equal(InOutIndex, Skeleton.Joints.size())) {
            InOutIndex = -1;
        }
    };
    for (SpringBoneColliderDescription& Collider : SpringBones.Colliders) {
        ResolveSpringJoint(Collider.JointName, Collider.JointIndex);
    }
    for (SpringBoneSpringDescription& Spring : SpringBones.Springs) {
        ResolveSpringJoint(Spring.CenterJointName, Spring.CenterJointIndex);
        for (SpringBoneJointDescription& Joint : Spring.Joints) {
            ResolveSpringJoint(Joint.JointName, Joint.JointIndex);
        }
    }

    for (HumanoidBoneMapping& Entry : Bones) {
        if (!Entry.JointName.empty()) {
            const i32 Resolved = Skeleton.FindJointIndexByName(Entry.JointName);
            if (Resolved >= 0) {
                Entry.JointIndex = Resolved;
            }
        }
        if (Entry.JointIndex >= 0 && std::cmp_greater_equal(Entry.JointIndex, Skeleton.Joints.size())) {
            Entry.JointIndex = -1;
        }
        if (Entry.JointIndex >= 0 && Entry.JointName.empty()) {
            Entry.JointName = Skeleton.Joints[static_cast<usize>(Entry.JointIndex)].Name;
        }
    }

    for (BoneSocketDescription& Socket : Sockets) {
        if (!Socket.JointName.empty()) {
            Socket.JointIndex = Skeleton.FindJointIndexByName(Socket.JointName);
        }
        if (Socket.JointIndex >= 0 && std::cmp_greater_equal(Socket.JointIndex, Skeleton.Joints.size())) {
            Socket.JointIndex = -1;
        }
        if (Socket.JointIndex < 0 && Socket.ParentBone != HumanoidBoneId::Invalid) {
            Socket.JointIndex = FindJointIndex(Socket.ParentBone);
            if (Socket.JointIndex >= 0) {
                Socket.JointName = Skeleton.Joints[static_cast<usize>(Socket.JointIndex)].Name;
            }
        }
    }
}

void ComputeSkeletonBindModelMatrices(
    const SkeletonAssetData& Skeleton,
    std::vector<core::Mat4>& OutBindModelMatrices
) {
    const usize JointCount = Skeleton.Joints.size();
    OutBindModelMatrices.assign(JointCount, core::Mat4{1.0f});
    if (JointCount == 0) {
        return;
    }
    std::vector<u8> Visited(JointCount, 0u);
    auto EvaluateJoint = [&](auto&& Self, usize Index) -> void {
        if (Visited[Index] == 2u) {
            return;
        }
        if (Visited[Index] == 1u) {
            Visited[Index] = 2u;
            return;
        }
        Visited[Index] = 1u;
        const SkeletonJointDescription& Joint = Skeleton.Joints[Index];
        const core::Mat4 LocalMatrix = glm::translate(core::Mat4{1.0f}, Joint.BindTranslation) *
            glm::mat4_cast(Joint.BindRotation) * glm::scale(core::Mat4{1.0f}, Joint.BindScale);
        if (Joint.ParentIndex >= 0 && std::cmp_less(Joint.ParentIndex, Skeleton.Joints.size())) {
            const auto ParentU = static_cast<usize>(Joint.ParentIndex);
            Self(Self, ParentU);
            OutBindModelMatrices[Index] = OutBindModelMatrices[ParentU] * LocalMatrix;
        } else {
            OutBindModelMatrices[Index] = LocalMatrix;
        }
        Visited[Index] = 2u;
    };
    for (usize Index = 0; Index < JointCount; ++Index) {
        EvaluateJoint(EvaluateJoint, Index);
    }
}

void CalibrateHumanoidTPoseRotations(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar) {
    auto CalibrateLimbSegment = [&](HumanoidBoneId ParentBone,
                                    HumanoidBoneId ChildBone,
                                    const core::Vec3& IdealDirectionModel,
                                    core::Quat AccumulatedParentSwing) -> core::Quat {
        const i32 PIndex = InOutAvatar.FindJointIndex(ParentBone);
        const i32 CIndex = InOutAvatar.FindJointIndex(ChildBone);
        if (PIndex < 0 || CIndex < 0 || std::cmp_greater_equal(PIndex, BindModelMatrices.size()) ||
            std::cmp_greater_equal(CIndex, BindModelMatrices.size())) {
            return AccumulatedParentSwing;
        }
        HumanoidBoneMapping& PSlot = InOutAvatar.Bones[static_cast<usize>(ParentBone)];
        const core::Vec3 PPosition{BindModelMatrices[static_cast<usize>(PIndex)][3]};
        const core::Vec3 CPosition{BindModelMatrices[static_cast<usize>(CIndex)][3]};
        const core::Vec3 RawSegment = CPosition - PPosition;
        const f32 SegmentLength = glm::length(RawSegment);
        if (SegmentLength <= 1e-4f) {
            PSlot.TPoseModelRotation = glm::normalize(AccumulatedParentSwing * PSlot.BindModelRotation);
            return AccumulatedParentSwing;
        }
        const core::Vec3 RotatedSegmentDirection =
            glm::normalize(AccumulatedParentSwing * (RawSegment / SegmentLength));
        const f32 CosAngle = glm::clamp(glm::dot(RotatedSegmentDirection, IdealDirectionModel), -1.0f, 1.0f);
        // Only apply A-pose swing correction when limb deviates > 4 degrees from T-pose axis.
        core::Quat TotalSwing = AccumulatedParentSwing;
        if (CosAngle < std::cos(glm::radians(4.0f))) {
            const core::Quat ExtraSwing = ShortestArcQuat(RotatedSegmentDirection, IdealDirectionModel);
            TotalSwing = glm::normalize(ExtraSwing * AccumulatedParentSwing);
        }
        PSlot.TPoseModelRotation = glm::normalize(TotalSwing * PSlot.BindModelRotation);
        return TotalSwing;
    };

    const auto ApplySwingIfMapped = [&](HumanoidBoneId Bone, const core::Quat& Swing) {
        HumanoidBoneMapping& Slot = InOutAvatar.Bones[static_cast<usize>(Bone)];
        if (Slot.IsMapped()) {
            Slot.TPoseModelRotation = glm::normalize(Swing * Slot.BindModelRotation);
        }
    };

    const core::Quat IdentityQ{1.0f, 0.0f, 0.0f, 0.0f};
    const core::Vec3 LeftAxis{1.0f, 0.0f, 0.0f};
    const core::Vec3 RightAxis{-1.0f, 0.0f, 0.0f};
    const core::Vec3 DownAxis{0.0f, -1.0f, 0.0f};

    const core::Quat LUpperSwing =
        CalibrateLimbSegment(HumanoidBoneId::LeftUpperArm, HumanoidBoneId::LeftLowerArm, LeftAxis, IdentityQ);
    const core::Quat LLowerSwing =
        CalibrateLimbSegment(HumanoidBoneId::LeftLowerArm, HumanoidBoneId::LeftHand, LeftAxis, LUpperSwing);
    ApplySwingIfMapped(HumanoidBoneId::LeftHand, LLowerSwing);
    for (auto BIndex = static_cast<usize>(HumanoidBoneId::LeftThumbMetacarpal);
         BIndex <= static_cast<usize>(HumanoidBoneId::LeftLittleDistal);
         ++BIndex) {
        ApplySwingIfMapped(static_cast<HumanoidBoneId>(BIndex), LLowerSwing);
    }

    const core::Quat RUpperSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightUpperArm, HumanoidBoneId::RightLowerArm, RightAxis, IdentityQ);
    const core::Quat RLowerSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightLowerArm, HumanoidBoneId::RightHand, RightAxis, RUpperSwing);
    ApplySwingIfMapped(HumanoidBoneId::RightHand, RLowerSwing);
    for (auto BIndex = static_cast<usize>(HumanoidBoneId::RightThumbMetacarpal);
         BIndex <= static_cast<usize>(HumanoidBoneId::RightLittleDistal);
         ++BIndex) {
        ApplySwingIfMapped(static_cast<HumanoidBoneId>(BIndex), RLowerSwing);
    }

    const core::Quat LThighSwing =
        CalibrateLimbSegment(HumanoidBoneId::LeftUpperLeg, HumanoidBoneId::LeftLowerLeg, DownAxis, IdentityQ);
    const core::Quat LCalfSwing =
        CalibrateLimbSegment(HumanoidBoneId::LeftLowerLeg, HumanoidBoneId::LeftFoot, DownAxis, LThighSwing);
    ApplySwingIfMapped(HumanoidBoneId::LeftFoot, LCalfSwing);
    ApplySwingIfMapped(HumanoidBoneId::LeftToes, LCalfSwing);

    const core::Quat RThighSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightUpperLeg, HumanoidBoneId::RightLowerLeg, DownAxis, IdentityQ);
    const core::Quat RCalfSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightLowerLeg, HumanoidBoneId::RightFoot, DownAxis, RThighSwing);
    ApplySwingIfMapped(HumanoidBoneId::RightFoot, RCalfSwing);
    ApplySwingIfMapped(HumanoidBoneId::RightToes, RCalfSwing);
}

void PopulateDefaultHumanoidSockets(HumanoidAvatarData& Avatar) {
    auto EnsureSocket =
        [&](std::string_view Name, HumanoidBoneId PrimaryBone, HumanoidBoneId FallbackBone, const core::Vec3& Offset) {
            if (Avatar.FindSocket(Name) != nullptr) {
                return;
            }
            HumanoidBoneId Chosen = PrimaryBone;
            i32 JointIndex = Avatar.FindJointIndex(PrimaryBone);
            if (JointIndex < 0 && FallbackBone != HumanoidBoneId::Invalid) {
                Chosen = FallbackBone;
                JointIndex = Avatar.FindJointIndex(FallbackBone);
            }
            if (JointIndex < 0) {
                return;
            }
            const HumanoidBoneMapping& Mapped = Avatar.Bones[static_cast<usize>(Chosen)];
            const core::Quat InverseTPose = glm::normalize(glm::inverse(Mapped.TPoseModelRotation));
            BoneSocketDescription Description{};
            Description.Name = std::string(Name);
            Description.ParentBone = Chosen;
            Description.JointIndex = JointIndex;
            Description.JointName = Mapped.JointName;
            Description.LocalOffset = InverseTPose * Offset;
            Description.LocalRotation = InverseTPose;
            Avatar.Sockets.push_back(std::move(Description));
        };

    EnsureSocket(
        "RightHandSocket",
        HumanoidBoneId::RightHand,
        HumanoidBoneId::RightLowerArm,
        core::Vec3{-0.06f, 0.0f, 0.02f}
    );
    EnsureSocket(
        "LeftHandSocket",
        HumanoidBoneId::LeftHand,
        HumanoidBoneId::LeftLowerArm,
        core::Vec3{0.06f, 0.0f, 0.02f}
    );
    EnsureSocket("BackSocket", HumanoidBoneId::Chest, HumanoidBoneId::Spine, core::Vec3{0.0f, 0.12f, -0.14f});
    EnsureSocket("HeadSocket", HumanoidBoneId::Head, HumanoidBoneId::Neck, core::Vec3{0.0f, 0.12f, 0.0f});
    EnsureSocket("PelvisSocket", HumanoidBoneId::Hips, HumanoidBoneId::Invalid, core::Vec3{0.0f, 0.0f, 0.0f});
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
HumanoidAvatarData BuildHeuristicAvatarFromSkeleton(const SkeletonAssetData& Skeleton) {
    HumanoidAvatarData Avatar{};
    Avatar.SkeletonLogicalPath = Skeleton.LogicalPath;
    if (Skeleton.Joints.empty()) {
        return Avatar;
    }

    std::vector<core::Mat4> BindModel;
    ComputeSkeletonBindModelMatrices(Skeleton, BindModel);

    auto StripRigPrefix = [](std::string_view RawName) -> std::string {
        std::string String(RawName);
        if (const usize Colon = String.rfind(':'); Colon != std::string::npos) {
            String = String.substr(Colon + 1u);
        }
        if (const usize Pipe = String.rfind('|'); Pipe != std::string::npos) {
            String = String.substr(Pipe + 1u);
        }
        std::string Lower;
        Lower.reserve(String.size());
        for (const char Ch : String) {
            Lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(Ch))));
        }
        if (Lower.starts_with("def-") || Lower.starts_with("org-") || Lower.starts_with("mch-")) {
            Lower = Lower.substr(4u);
        }
        if (Lower.starts_with("f_")) {
            Lower = Lower.substr(2u);
        }
        if (Lower.starts_with("mixamorig")) {
            usize Skip = 9u;
            while (Skip < Lower.size() &&
                   (std::isdigit(static_cast<unsigned char>(Lower[Skip])) != 0 || Lower[Skip] == '_')) {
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
        // Convert trailing .l/.r or _l/_r (Rigify / UE Mannequin) into leading left/right.
        if (Lower.size() > 2u && (Lower.ends_with(".l") || Lower.ends_with("_l"))) {
            Lower = "left" + Lower.substr(0u, Lower.size() - 2u);
        } else if (Lower.size() > 2u && (Lower.ends_with(".r") || Lower.ends_with("_r"))) {
            Lower = "right" + Lower.substr(0u, Lower.size() - 2u);
        }
        return NormalizeTokenLower(Lower);
    };

    auto MatchBoneToken = [](std::string_view Clean) -> HumanoidBoneId {
        const HumanoidBoneId Exact = ParseHumanoidBoneId(Clean);
        if (Exact != HumanoidBoneId::Invalid) {
            return Exact;
        }
        if (Clean == "pelvis" || Clean == "torso") {
            return HumanoidBoneId::Hips;
        }
        if (Clean == "spine01") {
            return HumanoidBoneId::Spine;
        }
        if (Clean == "spine1" || Clean == "spine02") {
            return HumanoidBoneId::Chest;
        }
        if (Clean == "spine2" || Clean == "spine03" || Clean == "spine04" || Clean == "spine05") {
            return HumanoidBoneId::UpperChest;
        }
        if (Clean == "neck01") {
            return HumanoidBoneId::Neck;
        }
        if (Clean == "leftupleg" || Clean == "leftthigh" || Clean == "leftupperleg01") {
            return HumanoidBoneId::LeftUpperLeg;
        }
        if (Clean == "leftleg" || Clean == "leftcalf" || Clean == "leftshin" || Clean == "leftlowerleg01") {
            return HumanoidBoneId::LeftLowerLeg;
        }
        if (Clean == "leftankle") {
            return HumanoidBoneId::LeftFoot;
        }
        if (Clean == "lefttoebase" || Clean == "leftball" || Clean == "lefttoe" || Clean == "lefttoe11") {
            return HumanoidBoneId::LeftToes;
        }
        if (Clean == "rightupleg" || Clean == "rightthigh" || Clean == "rightupperleg01") {
            return HumanoidBoneId::RightUpperLeg;
        }
        if (Clean == "rightleg" || Clean == "rightcalf" || Clean == "rightshin" || Clean == "rightlowerleg01") {
            return HumanoidBoneId::RightLowerLeg;
        }
        if (Clean == "rightankle") {
            return HumanoidBoneId::RightFoot;
        }
        if (Clean == "righttoebase" || Clean == "rightball" || Clean == "righttoe" || Clean == "righttoe11") {
            return HumanoidBoneId::RightToes;
        }
        if (Clean == "leftclavicle" || Clean == "leftshoulder01") {
            return HumanoidBoneId::LeftShoulder;
        }
        if (Clean == "leftarm" || Clean == "leftupperarm01") {
            return HumanoidBoneId::LeftUpperArm;
        }
        if (Clean == "leftforearm" || Clean == "leftlowerarm01") {
            return HumanoidBoneId::LeftLowerArm;
        }
        if (Clean == "leftwrist") {
            return HumanoidBoneId::LeftHand;
        }
        if (Clean == "rightclavicle" || Clean == "rightshoulder01") {
            return HumanoidBoneId::RightShoulder;
        }
        if (Clean == "rightarm" || Clean == "rightupperarm01") {
            return HumanoidBoneId::RightUpperArm;
        }
        if (Clean == "rightforearm" || Clean == "rightlowerarm01") {
            return HumanoidBoneId::RightLowerArm;
        }
        if (Clean == "rightwrist") {
            return HumanoidBoneId::RightHand;
        }
        // Mixamo, MPFB2 Game-Engine, UE Mannequin, & Quaternius UAL finger aliases
        struct FingerAlias {
            const char* Alias;
            HumanoidBoneId Target;

            constexpr FingerAlias(const char* InAlias, HumanoidBoneId InTarget) noexcept
                : Alias(InAlias)
                , Target(InTarget) {}
        };
        constexpr std::array<FingerAlias, 90> FingerAliases = {{
            {"lefthandthumb1", HumanoidBoneId::LeftThumbMetacarpal},
            {"lefthandthumb2", HumanoidBoneId::LeftThumbProximal},
            {"lefthandthumb3", HumanoidBoneId::LeftThumbDistal},
            {"lefthandindex1", HumanoidBoneId::LeftIndexProximal},
            {"lefthandindex2", HumanoidBoneId::LeftIndexIntermediate},
            {"lefthandindex3", HumanoidBoneId::LeftIndexDistal},
            {"lefthandmiddle1", HumanoidBoneId::LeftMiddleProximal},
            {"lefthandmiddle2", HumanoidBoneId::LeftMiddleIntermediate},
            {"lefthandmiddle3", HumanoidBoneId::LeftMiddleDistal},
            {"lefthandring1", HumanoidBoneId::LeftRingProximal},
            {"lefthandring2", HumanoidBoneId::LeftRingIntermediate},
            {"lefthandring3", HumanoidBoneId::LeftRingDistal},
            {"lefthandpinky1", HumanoidBoneId::LeftLittleProximal},
            {"lefthandpinky2", HumanoidBoneId::LeftLittleIntermediate},
            {"lefthandpinky3", HumanoidBoneId::LeftLittleDistal},
            {"righthandthumb1", HumanoidBoneId::RightThumbMetacarpal},
            {"righthandthumb2", HumanoidBoneId::RightThumbProximal},
            {"righthandthumb3", HumanoidBoneId::RightThumbDistal},
            {"righthandindex1", HumanoidBoneId::RightIndexProximal},
            {"righthandindex2", HumanoidBoneId::RightIndexIntermediate},
            {"righthandindex3", HumanoidBoneId::RightIndexDistal},
            {"righthandmiddle1", HumanoidBoneId::RightMiddleProximal},
            {"righthandmiddle2", HumanoidBoneId::RightMiddleIntermediate},
            {"righthandmiddle3", HumanoidBoneId::RightMiddleDistal},
            {"righthandring1", HumanoidBoneId::RightRingProximal},
            {"righthandring2", HumanoidBoneId::RightRingIntermediate},
            {"righthandring3", HumanoidBoneId::RightRingDistal},
            {"righthandpinky1", HumanoidBoneId::RightLittleProximal},
            {"righthandpinky2", HumanoidBoneId::RightLittleIntermediate},
            {"righthandpinky3", HumanoidBoneId::RightLittleDistal},
            // MPFB2 Game-Engine / UE Mannequin (thumb_01_l..pinky_03_r ->
            // leftthumb01..rightpinky03)
            {"leftthumb01", HumanoidBoneId::LeftThumbMetacarpal},
            {"leftthumb02", HumanoidBoneId::LeftThumbProximal},
            {"leftthumb03", HumanoidBoneId::LeftThumbDistal},
            {"leftindex01", HumanoidBoneId::LeftIndexProximal},
            {"leftindex02", HumanoidBoneId::LeftIndexIntermediate},
            {"leftindex03", HumanoidBoneId::LeftIndexDistal},
            {"leftmiddle01", HumanoidBoneId::LeftMiddleProximal},
            {"leftmiddle02", HumanoidBoneId::LeftMiddleIntermediate},
            {"leftmiddle03", HumanoidBoneId::LeftMiddleDistal},
            {"leftring01", HumanoidBoneId::LeftRingProximal},
            {"leftring02", HumanoidBoneId::LeftRingIntermediate},
            {"leftring03", HumanoidBoneId::LeftRingDistal},
            {"leftpinky01", HumanoidBoneId::LeftLittleProximal},
            {"leftpinky02", HumanoidBoneId::LeftLittleIntermediate},
            {"leftpinky03", HumanoidBoneId::LeftLittleDistal},
            {"rightthumb01", HumanoidBoneId::RightThumbMetacarpal},
            {"rightthumb02", HumanoidBoneId::RightThumbProximal},
            {"rightthumb03", HumanoidBoneId::RightThumbDistal},
            {"rightindex01", HumanoidBoneId::RightIndexProximal},
            {"rightindex02", HumanoidBoneId::RightIndexIntermediate},
            {"rightindex03", HumanoidBoneId::RightIndexDistal},
            {"rightmiddle01", HumanoidBoneId::RightMiddleProximal},
            {"rightmiddle02", HumanoidBoneId::RightMiddleIntermediate},
            {"rightmiddle03", HumanoidBoneId::RightMiddleDistal},
            {"rightring01", HumanoidBoneId::RightRingProximal},
            {"rightring02", HumanoidBoneId::RightRingIntermediate},
            {"rightring03", HumanoidBoneId::RightRingDistal},
            {"rightpinky01", HumanoidBoneId::RightLittleProximal},
            {"rightpinky02", HumanoidBoneId::RightLittleIntermediate},
            {"rightpinky03", HumanoidBoneId::RightLittleDistal},
            // Rigify / non-zero-padded (f_index.01.L / thumb.1.L -> leftthumb1..rightpinky3)
            {"leftthumb1", HumanoidBoneId::LeftThumbMetacarpal},
            {"leftthumb2", HumanoidBoneId::LeftThumbProximal},
            {"leftthumb3", HumanoidBoneId::LeftThumbDistal},
            {"leftindex1", HumanoidBoneId::LeftIndexProximal},
            {"leftindex2", HumanoidBoneId::LeftIndexIntermediate},
            {"leftindex3", HumanoidBoneId::LeftIndexDistal},
            {"leftmiddle1", HumanoidBoneId::LeftMiddleProximal},
            {"leftmiddle2", HumanoidBoneId::LeftMiddleIntermediate},
            {"leftmiddle3", HumanoidBoneId::LeftMiddleDistal},
            {"leftring1", HumanoidBoneId::LeftRingProximal},
            {"leftring2", HumanoidBoneId::LeftRingIntermediate},
            {"leftring3", HumanoidBoneId::LeftRingDistal},
            {"leftpinky1", HumanoidBoneId::LeftLittleProximal},
            {"leftpinky2", HumanoidBoneId::LeftLittleIntermediate},
            {"leftpinky3", HumanoidBoneId::LeftLittleDistal},
            {"rightthumb1", HumanoidBoneId::RightThumbMetacarpal},
            {"rightthumb2", HumanoidBoneId::RightThumbProximal},
            {"rightthumb3", HumanoidBoneId::RightThumbDistal},
            {"rightindex1", HumanoidBoneId::RightIndexProximal},
            {"rightindex2", HumanoidBoneId::RightIndexIntermediate},
            {"rightindex3", HumanoidBoneId::RightIndexDistal},
            {"rightmiddle1", HumanoidBoneId::RightMiddleProximal},
            {"rightmiddle2", HumanoidBoneId::RightMiddleIntermediate},
            {"rightmiddle3", HumanoidBoneId::RightMiddleDistal},
            {"rightring1", HumanoidBoneId::RightRingProximal},
            {"rightring2", HumanoidBoneId::RightRingIntermediate},
            {"rightring3", HumanoidBoneId::RightRingDistal},
            {"rightpinky1", HumanoidBoneId::RightLittleProximal},
            {"rightpinky2", HumanoidBoneId::RightLittleIntermediate},
            {"rightpinky3", HumanoidBoneId::RightLittleDistal},
        }};
        for (const FingerAlias& Fa : FingerAliases) {
            if (Clean == Fa.Alias) {
                return Fa.Target;
            }
        }
        return HumanoidBoneId::Invalid;
    };

    i32 RootFallbackJoint = -1;
    for (usize JIndex = 0; JIndex < Skeleton.Joints.size(); ++JIndex) {
        const std::string Clean = StripRigPrefix(Skeleton.Joints[JIndex].Name);
        if (Clean == "root" && RootFallbackJoint < 0) {
            RootFallbackJoint = static_cast<i32>(JIndex);
        }
        const HumanoidBoneId Matched = MatchBoneToken(Clean);
        if (Matched == HumanoidBoneId::Invalid) {
            continue;
        }
        HumanoidBoneMapping& Slot = Avatar.Bones[static_cast<usize>(Matched)];
        if (Slot.IsMapped()) {
            continue;
        }
        Slot.JointIndex = static_cast<i32>(JIndex);
        Slot.JointName = Skeleton.Joints[JIndex].Name;
        Slot.BindModelRotation = core::ExtractRotation(BindModel[JIndex]);
        Slot.TPoseModelRotation = Slot.BindModelRotation;
    }

    // Only fall back to "root" as Hips when no explicit hips/pelvis/torso joint exists!
    HumanoidBoneMapping& HipsSlot = Avatar.Bones[static_cast<usize>(HumanoidBoneId::Hips)];
    if (!HipsSlot.IsMapped() && RootFallbackJoint >= 0) {
        const auto RIndex = static_cast<usize>(RootFallbackJoint);
        HipsSlot.JointIndex = RootFallbackJoint;
        HipsSlot.JointName = Skeleton.Joints[RIndex].Name;
        HipsSlot.BindModelRotation = core::ExtractRotation(BindModel[RIndex]);
        HipsSlot.TPoseModelRotation = HipsSlot.BindModelRotation;
    }

    f32 MinFootY = 0.0f;
    bool HasFootY = false;
    for (const HumanoidBoneId FootId :
         {HumanoidBoneId::LeftToes, HumanoidBoneId::RightToes, HumanoidBoneId::LeftFoot, HumanoidBoneId::RightFoot}) {
        const i32 JIndex = Avatar.FindJointIndex(FootId);
        if (JIndex >= 0) {
            const f32 Y = BindModel[static_cast<usize>(JIndex)][3].y;
            MinFootY = HasFootY ? std::min(MinFootY, Y) : Y;
            HasFootY = true;
        }
    }
    const i32 HipsIndex = Avatar.FindJointIndex(HumanoidBoneId::Hips);
    if (HipsIndex >= 0) {
        const f32 HipsY = BindModel[static_cast<usize>(HipsIndex)][3].y;
        const f32 BaseY = std::min(0.0f, MinFootY);
        Avatar.ReferenceHipsHeightM = std::max(0.15f, HipsY - BaseY);
    }
    const i32 HeadIndex = Avatar.FindJointIndex(HumanoidBoneId::Head);
    if (HeadIndex >= 0) {
        Avatar.TotalHeightM = std::max(
            Avatar.ReferenceHipsHeightM + 0.3f,
            BindModel[static_cast<usize>(HeadIndex)][3].y + 0.18f - std::min(0.0f, MinFootY)
        );
    }

    CalibrateHumanoidTPoseRotations(BindModel, Avatar);
    PopulateDefaultHumanoidSockets(Avatar);
    return Avatar;
}

namespace {

nlohmann::json SerializeSpringBonesToJson(const SpringBoneSetDescription& Set) {
    const auto Vec3Json = [](const core::Vec3& Vector) {
        return nlohmann::json::array({Vector.x, Vector.y, Vector.z});
    };

    nlohmann::json CollidersArray = nlohmann::json::array();
    for (const SpringBoneColliderDescription& Collider : Set.Colliders) {
        nlohmann::json Object{
            {"joint_name", Collider.JointName},
            {"joint_index", Collider.JointIndex},
            {"shape", Collider.Shape == SpringBoneColliderShape::Capsule ? "capsule" : "sphere"},
            {"offset", Vec3Json(Collider.Offset)},
            {"radius", Collider.Radius},
        };
        if (Collider.Shape == SpringBoneColliderShape::Capsule) {
            Object["tail"] = Vec3Json(Collider.Tail);
        }
        CollidersArray.push_back(std::move(Object));
    }

    nlohmann::json GroupsArray = nlohmann::json::array();
    for (const SpringBoneColliderGroupDescription& Group : Set.ColliderGroups) {
        GroupsArray.push_back({
            {"name", Group.Name},
            {"colliders", Group.ColliderIndices},
        });
    }

    nlohmann::json SpringsArray = nlohmann::json::array();
    for (const SpringBoneSpringDescription& Spring : Set.Springs) {
        nlohmann::json JointsArray = nlohmann::json::array();
        for (const SpringBoneJointDescription& Joint : Spring.Joints) {
            nlohmann::json JointJson{
                {"joint_name", Joint.JointName},
                {"joint_index", Joint.JointIndex},
                {"hit_radius", Joint.HitRadius},
                {"stiffness", Joint.Stiffness},
                {"gravity_power", Joint.GravityPower},
                {"gravity_direction", Vec3Json(Joint.GravityDirection)},
                {"drag_force", Joint.DragForce},
            };
            if (Joint.MaxAngleRad > 0.0f) {
                JointJson["max_angle_rad"] = Joint.MaxAngleRad;
            }
            if (Joint.Rigid) {
                JointJson["rigid"] = true;
            }
            if (Joint.PosePull > 0.0f) {
                JointJson["pose_pull"] = Joint.PosePull;
            }
            if (!Joint.SideJointNames.empty()) {
                JointJson["side_joints"] = Joint.SideJointNames;
            }
            JointsArray.push_back(std::move(JointJson));
        }
        SpringsArray.push_back({
            {"name", Spring.Name},
            {"center_joint_name", Spring.CenterJointName},
            {"center_joint_index", Spring.CenterJointIndex},
            {"collider_groups", Spring.ColliderGroupIndices},
            {"end_tail_local_offset", Vec3Json(Spring.EndTailLocalOffset)},
            {"joints", std::move(JointsArray)},
        });
    }

    return nlohmann::json{
        {"colliders", std::move(CollidersArray)},
        {"collider_groups", std::move(GroupsArray)},
        {"springs", std::move(SpringsArray)},
    };
}

// Tolerant parser: malformed entries are skipped while indices stay consistent (collider groups and
// springs only keep references to entries that survived validation).
void ParseSpringBonesFromJson(const nlohmann::json& Object, SpringBoneSetDescription& OutSet) {
    OutSet = SpringBoneSetDescription{};
    if (!Object.is_object()) {
        return;
    }
    const auto SafeNonNegative = [](f32 Value, f32 Fallback) {
        return (std::isfinite(Value) && Value >= 0.0f) ? Value : Fallback;
    };

    std::vector<i32> ColliderRemap;
    if (const auto It = Object.find("colliders"); It != Object.end() && It->is_array()) {
        ColliderRemap.assign(It->size(), -1);
        for (usize Index = 0; Index < It->size(); ++Index) {
            const auto& ColorJson = (*It)[Index];
            if (!ColorJson.is_object()) {
                continue;
            }
            SpringBoneColliderDescription Collider{};
            Collider.JointName = core::JsonStringOr(ColorJson, "joint_name");
            if (Collider.JointName.empty()) {
                continue;
            }
            Collider.JointIndex = core::JsonIntOr(ColorJson, "joint_index", -1);
            Collider.Shape = (core::JsonStringOr(ColorJson, "shape", "sphere") == "capsule")
                ? SpringBoneColliderShape::Capsule
                : SpringBoneColliderShape::Sphere;
            if (ColorJson.contains("offset")) {
                ParseVec3Json(ColorJson["offset"], Collider.Offset);
            }
            Collider.Tail = Collider.Offset;
            if (ColorJson.contains("tail")) {
                ParseVec3Json(ColorJson["tail"], Collider.Tail);
            }
            Collider.Radius = SafeNonNegative(core::JsonFloatOr(ColorJson, "radius", 0.0f), 0.0f);
            ColliderRemap[Index] = static_cast<i32>(OutSet.Colliders.size());
            OutSet.Colliders.push_back(std::move(Collider));
        }
    }

    std::vector<i32> GroupRemap;
    if (const auto It = Object.find("collider_groups"); It != Object.end() && It->is_array()) {
        GroupRemap.assign(It->size(), -1);
        for (usize Index = 0; Index < It->size(); ++Index) {
            const auto& GroupJson = (*It)[Index];
            if (!GroupJson.is_object()) {
                continue;
            }
            SpringBoneColliderGroupDescription Group{};
            Group.Name = core::JsonStringOr(GroupJson, "name");
            std::vector<u32> RawIndices;
            core::JsonAppendIndices(GroupJson, "colliders", ColliderRemap.size(), RawIndices);
            for (const u32 Raw : RawIndices) {
                if (ColliderRemap[Raw] >= 0) {
                    Group.ColliderIndices.push_back(static_cast<u32>(ColliderRemap[Raw]));
                }
            }
            GroupRemap[Index] = static_cast<i32>(OutSet.ColliderGroups.size());
            OutSet.ColliderGroups.push_back(std::move(Group));
        }
    }

    if (const auto It = Object.find("springs"); It != Object.end() && It->is_array()) {
        for (const auto& SpringJson : *It) {
            if (!SpringJson.is_object() || !SpringJson.contains("joints") || !SpringJson["joints"].is_array()) {
                continue;
            }
            SpringBoneSpringDescription Spring{};
            Spring.Name = core::JsonStringOr(SpringJson, "name");
            Spring.CenterJointName = core::JsonStringOr(SpringJson, "center_joint_name");
            Spring.CenterJointIndex =
                Spring.CenterJointName.empty() ? -1 : core::JsonIntOr(SpringJson, "center_joint_index", -1);
            if (SpringJson.contains("end_tail_local_offset")) {
                ParseVec3Json(SpringJson["end_tail_local_offset"], Spring.EndTailLocalOffset);
            }
            std::vector<u32> RawGroups;
            core::JsonAppendIndices(SpringJson, "collider_groups", GroupRemap.size(), RawGroups);
            for (const u32 Raw : RawGroups) {
                if (GroupRemap[Raw] >= 0) {
                    Spring.ColliderGroupIndices.push_back(static_cast<u32>(GroupRemap[Raw]));
                }
            }
            for (const auto& JointJson : SpringJson["joints"]) {
                if (!JointJson.is_object()) {
                    continue;
                }
                SpringBoneJointDescription Joint{};
                Joint.JointName = core::JsonStringOr(JointJson, "joint_name");
                if (Joint.JointName.empty()) {
                    continue;
                }
                Joint.JointIndex = core::JsonIntOr(JointJson, "joint_index", -1);
                Joint.HitRadius = SafeNonNegative(core::JsonFloatOr(JointJson, "hit_radius", 0.0f), 0.0f);
                Joint.Stiffness = SafeNonNegative(core::JsonFloatOr(JointJson, "stiffness", 1.0f), 1.0f);
                Joint.GravityPower = core::JsonFloatOr(JointJson, "gravity_power", 0.0f);
                if (JointJson.contains("gravity_direction")) {
                    ParseVec3Json(JointJson["gravity_direction"], Joint.GravityDirection);
                }
                Joint.DragForce = std::clamp(core::JsonFloatOr(JointJson, "drag_force", 0.5f), 0.0f, 1.0f);
                Joint.MaxAngleRad = SafeNonNegative(core::JsonFloatOr(JointJson, "max_angle_rad", 0.0f), 0.0f);
                Joint.Rigid = core::JsonBoolOr(JointJson, "rigid", false);
                Joint.PosePull = std::clamp(core::JsonFloatOr(JointJson, "pose_pull", 0.0f), 0.0f, 1.0f);
                if (!std::isfinite(Joint.PosePull)) {
                    Joint.PosePull = 0.0f;
                }
                if (JointJson.contains("side_joints") && JointJson["side_joints"].is_array()) {
                    for (const auto& SideJson : JointJson["side_joints"]) {
                        if (SideJson.is_string()) {
                            Joint.SideJointNames.push_back(SideJson.get<std::string>());
                        }
                    }
                }
                Spring.Joints.push_back(std::move(Joint));
            }
            if (!Spring.Joints.empty()) {
                OutSet.Springs.push_back(std::move(Spring));
            }
        }
    }
}

}  // namespace

std::string SerializeHumanoidAvatarToJson(const HumanoidAvatarData& Avatar) {
    nlohmann::json BonesObject = nlohmann::json::object();
    for (usize Index = 0; Index < HumanoidBoneCount; ++Index) {
        const HumanoidBoneMapping& Entry = Avatar.Bones[Index];
        if (!Entry.IsMapped() && Entry.JointName.empty()) {
            continue;
        }
        const auto BoneId = static_cast<HumanoidBoneId>(Index);
        BonesObject[HumanoidBoneIdToVrmName(BoneId)] = {
            {"joint_index", Entry.JointIndex},
            {"joint_name", Entry.JointName},
            {"bind_model_rotation",
             {Entry.BindModelRotation.w,
              Entry.BindModelRotation.x,
              Entry.BindModelRotation.y,
              Entry.BindModelRotation.z}},
            {"tpose_model_rotation",
             {Entry.TPoseModelRotation.w,
              Entry.TPoseModelRotation.x,
              Entry.TPoseModelRotation.y,
              Entry.TPoseModelRotation.z}},
        };
    }

    nlohmann::json SocketsArray = nlohmann::json::array();
    for (const BoneSocketDescription& Socket : Avatar.Sockets) {
        nlohmann::json SocketObject{
            {"name", Socket.Name},
            {"joint_name", Socket.JointName},
            {"joint_index", Socket.JointIndex},
            {"local_offset", {Socket.LocalOffset.x, Socket.LocalOffset.y, Socket.LocalOffset.z}},
            {"local_rotation",
             {Socket.LocalRotation.w, Socket.LocalRotation.x, Socket.LocalRotation.y, Socket.LocalRotation.z}},
            {"local_scale", {Socket.LocalScale.x, Socket.LocalScale.y, Socket.LocalScale.z}},
        };
        if (Socket.ParentBone != HumanoidBoneId::Invalid) {
            SocketObject["parent_bone"] = HumanoidBoneIdToVrmName(Socket.ParentBone);
        }
        SocketsArray.push_back(std::move(SocketObject));
    }

    nlohmann::json ExpressionsArray = nlohmann::json::array();
    for (const ExpressionBindingDescription& Expression : Avatar.Expressions) {
        nlohmann::json BindsArray = nlohmann::json::array();
        for (const MorphTargetBindDescription& Bind : Expression.MorphBinds) {
            BindsArray.push_back({
                {"mesh", Bind.MeshLogicalPath},
                {"morph_name", Bind.MorphTargetName},
                {"morph_index", Bind.MorphTargetIndex},
                {"weight_scale", Bind.WeightScale},
            });
        }
        ExpressionsArray.push_back({
            {"preset",
             Expression.Preset != ExpressionPresetId::Invalid
                 ? std::string(ExpressionPresetIdToString(Expression.Preset))
                 : Expression.CustomName},
            {"is_binary", Expression.IsBinary},
            {"morph_binds", std::move(BindsArray)},
        });
    }

    nlohmann::json Root{
        {"schema_version", 1},
        {"skeleton_path", Avatar.SkeletonLogicalPath},
        {"reference_hips_height_m", Avatar.ReferenceHipsHeightM},
        {"total_height_m", Avatar.TotalHeightM},
        {"normalized_from_negative_z", Avatar.NormalizedFromNegativeZ},
        {"bones", std::move(BonesObject)},
        {"sockets", std::move(SocketsArray)},
        {"expressions", std::move(ExpressionsArray)},
    };
    if (!Avatar.SpringBones.IsEmpty()) {
        Root["spring_bones"] = SerializeSpringBonesToJson(Avatar.SpringBones);
    }
    return core::ToCanonicalJsonText(Root);
}

bool ParseHumanoidAvatarFromJson(
    std::string_view JsonText,
    HumanoidAvatarData& OutAvatar,
    const SkeletonAssetData* OptionalSkeleton
) {
    const nlohmann::json Root = nlohmann::json::parse(JsonText, nullptr, false, true);
    if (!Root.is_object()) {
        return false;
    }

    HumanoidAvatarData Parsed{};
    Parsed.SkeletonLogicalPath = core::JsonStringOr(Root, "skeleton_path");
    Parsed.ReferenceHipsHeightM = std::max(0.10f, core::JsonFloatOr(Root, "reference_hips_height_m", 0.94f));
    Parsed.TotalHeightM = std::max(0.20f, core::JsonFloatOr(Root, "total_height_m", 1.72f));
    Parsed.NormalizedFromNegativeZ = core::JsonBoolOr(Root, "normalized_from_negative_z", false);

    if (!std::isfinite(Parsed.ReferenceHipsHeightM) || !std::isfinite(Parsed.TotalHeightM)) {
        return false;
    }

    if (Root.contains("bones") && Root["bones"].is_object()) {
        for (const auto& [Key, Value] : Root["bones"].items()) {
            const HumanoidBoneId BoneId = ParseHumanoidBoneId(Key);
            if (BoneId == HumanoidBoneId::Invalid) {
                continue;
            }
            HumanoidBoneMapping& Entry = Parsed.Bones[static_cast<usize>(BoneId)];
            if (Value.is_string()) {
                Entry.JointName = Value.get<std::string>();
            } else if (Value.is_object()) {
                Entry.JointIndex = core::JsonIntOr(Value, "joint_index", -1);
                Entry.JointName = core::JsonStringOr(Value, "joint_name");
                if (Value.contains("bind_model_rotation")) {
                    ParseQuatWxyzJson(Value["bind_model_rotation"], Entry.BindModelRotation);
                }
                if (Value.contains("tpose_model_rotation")) {
                    ParseQuatWxyzJson(Value["tpose_model_rotation"], Entry.TPoseModelRotation);
                } else {
                    Entry.TPoseModelRotation = Entry.BindModelRotation;
                }
            }
        }
    }

    if (Root.contains("sockets") && Root["sockets"].is_array()) {
        for (const auto& SocketJson : Root["sockets"]) {
            if (!SocketJson.is_object()) {
                continue;
            }
            BoneSocketDescription Socket{};
            Socket.Name = core::JsonStringOr(SocketJson, "name");
            if (Socket.Name.empty()) {
                continue;
            }
            Socket.ParentBone = ParseHumanoidBoneId(core::JsonStringOr(SocketJson, "parent_bone"));
            Socket.JointName = core::JsonStringOr(SocketJson, "joint_name");
            Socket.JointIndex = core::JsonIntOr(SocketJson, "joint_index", -1);
            if (SocketJson.contains("local_offset")) {
                ParseVec3Json(SocketJson["local_offset"], Socket.LocalOffset);
            }
            if (SocketJson.contains("local_rotation")) {
                ParseQuatWxyzJson(SocketJson["local_rotation"], Socket.LocalRotation);
            }
            if (SocketJson.contains("local_scale")) {
                ParseVec3Json(SocketJson["local_scale"], Socket.LocalScale);
            }
            Parsed.Sockets.push_back(std::move(Socket));
        }
    }

    if (Root.contains("expressions") && Root["expressions"].is_array()) {
        for (const auto& ExpressionJson : Root["expressions"]) {
            if (!ExpressionJson.is_object()) {
                continue;
            }
            ExpressionBindingDescription Expression{};
            const std::string PresetString = core::JsonStringOr(ExpressionJson, "preset");
            Expression.Preset = ParseExpressionPresetId(PresetString);
            Expression.CustomName = PresetString;
            Expression.IsBinary = core::JsonBoolOr(ExpressionJson, "is_binary", false);
            if (ExpressionJson.contains("morph_binds") && ExpressionJson["morph_binds"].is_array()) {
                for (const auto& BindJson : ExpressionJson["morph_binds"]) {
                    if (!BindJson.is_object()) {
                        continue;
                    }
                    MorphTargetBindDescription Bind{};
                    Bind.MeshLogicalPath = core::JsonStringOr(BindJson, "mesh");
                    Bind.MorphTargetName = core::JsonStringOr(BindJson, "morph_name");
                    Bind.MorphTargetIndex = core::JsonIntOr(BindJson, "morph_index", -1);
                    Bind.WeightScale = core::JsonFloatOr(BindJson, "weight_scale", 1.0f);
                    if (!std::isfinite(Bind.WeightScale)) {
                        Bind.WeightScale = 1.0f;
                    }
                    Expression.MorphBinds.push_back(std::move(Bind));
                }
            }
            Parsed.Expressions.push_back(std::move(Expression));
        }
    }

    if (const auto SpringIt = Root.find("spring_bones"); SpringIt != Root.end()) {
        ParseSpringBonesFromJson(*SpringIt, Parsed.SpringBones);
    }

    if (OptionalSkeleton != nullptr) {
        Parsed.ResolveJointIndices(*OptionalSkeleton);
    }
    PopulateDefaultHumanoidSockets(Parsed);
    OutAvatar = std::move(Parsed);
    return true;
}

}  // namespace plana::asset
