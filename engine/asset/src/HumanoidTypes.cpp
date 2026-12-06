#include "plana/asset/HumanoidTypes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::asset {

namespace {

struct BoneMetaEntry {
    HumanoidBoneId Id;
    const char* VrmName;
    const char* PascalName;
    bool Required;

    constexpr BoneMetaEntry(
        HumanoidBoneId InId,
        const char* InVrmName,
        const char* InPascalName,
        bool InRequired
    ) noexcept
        : Id(InId)
        , VrmName(InVrmName)
        , PascalName(InPascalName)
        , Required(InRequired) {}
};

constexpr std::array<BoneMetaEntry, HumanoidBoneCount> BoneTable = {{
    {HumanoidBoneId::Hips, "hips", "Hips", true},
    {HumanoidBoneId::Spine, "spine", "Spine", true},
    {HumanoidBoneId::Chest, "chest", "Chest", false},
    {HumanoidBoneId::UpperChest, "upperChest", "UpperChest", false},
    {HumanoidBoneId::Neck, "neck", "Neck", false},
    {HumanoidBoneId::Head, "head", "Head", true},
    {HumanoidBoneId::LeftEye, "leftEye", "LeftEye", false},
    {HumanoidBoneId::RightEye, "rightEye", "RightEye", false},
    {HumanoidBoneId::Jaw, "jaw", "Jaw", false},

    {HumanoidBoneId::LeftUpperLeg, "leftUpperLeg", "LeftUpperLeg", true},
    {HumanoidBoneId::LeftLowerLeg, "leftLowerLeg", "LeftLowerLeg", true},
    {HumanoidBoneId::LeftFoot, "leftFoot", "LeftFoot", true},
    {HumanoidBoneId::LeftToes, "leftToes", "LeftToes", false},

    {HumanoidBoneId::RightUpperLeg, "rightUpperLeg", "RightUpperLeg", true},
    {HumanoidBoneId::RightLowerLeg, "rightLowerLeg", "RightLowerLeg", true},
    {HumanoidBoneId::RightFoot, "rightFoot", "RightFoot", true},
    {HumanoidBoneId::RightToes, "rightToes", "RightToes", false},

    {HumanoidBoneId::LeftShoulder, "leftShoulder", "LeftShoulder", false},
    {HumanoidBoneId::LeftUpperArm, "leftUpperArm", "LeftUpperArm", true},
    {HumanoidBoneId::LeftLowerArm, "leftLowerArm", "LeftLowerArm", true},
    {HumanoidBoneId::LeftHand, "leftHand", "LeftHand", true},

    {HumanoidBoneId::RightShoulder, "rightShoulder", "RightShoulder", false},
    {HumanoidBoneId::RightUpperArm, "rightUpperArm", "RightUpperArm", true},
    {HumanoidBoneId::RightLowerArm, "rightLowerArm", "RightLowerArm", true},
    {HumanoidBoneId::RightHand, "rightHand", "RightHand", true},

    {HumanoidBoneId::LeftThumbMetacarpal, "leftThumbMetacarpal", "LeftThumbMetacarpal", false},
    {HumanoidBoneId::LeftThumbProximal, "leftThumbProximal", "LeftThumbProximal", false},
    {HumanoidBoneId::LeftThumbDistal, "leftThumbDistal", "LeftThumbDistal", false},
    {HumanoidBoneId::LeftIndexProximal, "leftIndexProximal", "LeftIndexProximal", false},
    {HumanoidBoneId::LeftIndexIntermediate, "leftIndexIntermediate", "LeftIndexIntermediate", false},
    {HumanoidBoneId::LeftIndexDistal, "leftIndexDistal", "LeftIndexDistal", false},
    {HumanoidBoneId::LeftMiddleProximal, "leftMiddleProximal", "LeftMiddleProximal", false},
    {HumanoidBoneId::LeftMiddleIntermediate, "leftMiddleIntermediate", "LeftMiddleIntermediate", false},
    {HumanoidBoneId::LeftMiddleDistal, "leftMiddleDistal", "LeftMiddleDistal", false},
    {HumanoidBoneId::LeftRingProximal, "leftRingProximal", "LeftRingProximal", false},
    {HumanoidBoneId::LeftRingIntermediate, "leftRingIntermediate", "LeftRingIntermediate", false},
    {HumanoidBoneId::LeftRingDistal, "leftRingDistal", "LeftRingDistal", false},
    {HumanoidBoneId::LeftLittleProximal, "leftLittleProximal", "LeftLittleProximal", false},
    {HumanoidBoneId::LeftLittleIntermediate, "leftLittleIntermediate", "LeftLittleIntermediate", false},
    {HumanoidBoneId::LeftLittleDistal, "leftLittleDistal", "LeftLittleDistal", false},

    {HumanoidBoneId::RightThumbMetacarpal, "rightThumbMetacarpal", "RightThumbMetacarpal", false},
    {HumanoidBoneId::RightThumbProximal, "rightThumbProximal", "RightThumbProximal", false},
    {HumanoidBoneId::RightThumbDistal, "rightThumbDistal", "RightThumbDistal", false},
    {HumanoidBoneId::RightIndexProximal, "rightIndexProximal", "RightIndexProximal", false},
    {HumanoidBoneId::RightIndexIntermediate, "rightIndexIntermediate", "RightIndexIntermediate", false},
    {HumanoidBoneId::RightIndexDistal, "rightIndexDistal", "RightIndexDistal", false},
    {HumanoidBoneId::RightMiddleProximal, "rightMiddleProximal", "RightMiddleProximal", false},
    {HumanoidBoneId::RightMiddleIntermediate, "rightMiddleIntermediate", "RightMiddleIntermediate", false},
    {HumanoidBoneId::RightMiddleDistal, "rightMiddleDistal", "RightMiddleDistal", false},
    {HumanoidBoneId::RightRingProximal, "rightRingProximal", "RightRingProximal", false},
    {HumanoidBoneId::RightRingIntermediate, "rightRingIntermediate", "RightRingIntermediate", false},
    {HumanoidBoneId::RightRingDistal, "rightRingDistal", "RightRingDistal", false},
    {HumanoidBoneId::RightLittleProximal, "rightLittleProximal", "RightLittleProximal", false},
    {HumanoidBoneId::RightLittleIntermediate, "rightLittleIntermediate", "RightLittleIntermediate", false},
    {HumanoidBoneId::RightLittleDistal, "rightLittleDistal", "RightLittleDistal", false},
}};

constexpr bool EqualsAlnumIgnoreCase(std::string_view Lhs, std::string_view Rhs) noexcept {
    usize IndexA = 0;
    usize IndexB = 0;
    while (true) {
        while (IndexA < Lhs.size() && !core::IsAsciiLetterOrDigit(Lhs[IndexA])) {
            ++IndexA;
        }
        while (IndexB < Rhs.size() && !core::IsAsciiLetterOrDigit(Rhs[IndexB])) {
            ++IndexB;
        }
        if (IndexA == Lhs.size() || IndexB == Rhs.size()) {
            return IndexA == Lhs.size() && IndexB == Rhs.size();
        }
        if (core::ToLowerAscii(Lhs[IndexA]) != core::ToLowerAscii(Rhs[IndexB])) {
            return false;
        }
        ++IndexA;
        ++IndexB;
    }
}

// A rotation stored as [w, x, y, z]; normalized, and identity when it has no length. Absent keeps OutQuat.
void ReadQuatWxyz(core::JsonObjectReader& Reader, std::string_view Key, core::Quat& OutQuat) {
    std::optional<core::Vec4> Wxyz;
    Reader.Read(Key, Wxyz);
    if (Wxyz) {
        const core::Quat Raw{Wxyz->x, Wxyz->y, Wxyz->z, Wxyz->w};
        const f32 LengthSquared = glm::dot(Raw, Raw);
        OutQuat = (LengthSquared > 1e-8f) ? glm::normalize(Raw) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
}

[[nodiscard]] f32 NonNegativeOr(f32 Value, f32 Fallback) noexcept {
    return Value >= 0.0f ? Value : Fallback;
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
        case HumanoidBoneId::Spine:
        case HumanoidBoneId::Chest:
        case HumanoidBoneId::UpperChest:
        case HumanoidBoneId::Neck:
        case HumanoidBoneId::Head:
        case HumanoidBoneId::LeftEye:
        case HumanoidBoneId::RightEye:
        case HumanoidBoneId::Jaw:
        case HumanoidBoneId::LeftShoulder:
        case HumanoidBoneId::LeftUpperArm:
        case HumanoidBoneId::LeftLowerArm:
        case HumanoidBoneId::LeftHand:
        case HumanoidBoneId::RightShoulder:
        case HumanoidBoneId::RightUpperArm:
        case HumanoidBoneId::RightLowerArm:
        case HumanoidBoneId::RightHand:
        case HumanoidBoneId::LeftThumbMetacarpal:
        case HumanoidBoneId::LeftThumbProximal:
        case HumanoidBoneId::LeftThumbDistal:
        case HumanoidBoneId::LeftIndexProximal:
        case HumanoidBoneId::LeftIndexIntermediate:
        case HumanoidBoneId::LeftIndexDistal:
        case HumanoidBoneId::LeftMiddleProximal:
        case HumanoidBoneId::LeftMiddleIntermediate:
        case HumanoidBoneId::LeftMiddleDistal:
        case HumanoidBoneId::LeftRingProximal:
        case HumanoidBoneId::LeftRingIntermediate:
        case HumanoidBoneId::LeftRingDistal:
        case HumanoidBoneId::LeftLittleProximal:
        case HumanoidBoneId::LeftLittleIntermediate:
        case HumanoidBoneId::LeftLittleDistal:
        case HumanoidBoneId::RightThumbMetacarpal:
        case HumanoidBoneId::RightThumbProximal:
        case HumanoidBoneId::RightThumbDistal:
        case HumanoidBoneId::RightIndexProximal:
        case HumanoidBoneId::RightIndexIntermediate:
        case HumanoidBoneId::RightIndexDistal:
        case HumanoidBoneId::RightMiddleProximal:
        case HumanoidBoneId::RightMiddleIntermediate:
        case HumanoidBoneId::RightMiddleDistal:
        case HumanoidBoneId::RightRingProximal:
        case HumanoidBoneId::RightRingIntermediate:
        case HumanoidBoneId::RightRingDistal:
        case HumanoidBoneId::RightLittleProximal:
        case HumanoidBoneId::RightLittleIntermediate:
        case HumanoidBoneId::RightLittleDistal:
            return true;
    }
    return false;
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
        case ExpressionPresetId::Count:
        case ExpressionPresetId::Invalid:
            break;
    }
    return "invalid";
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

    // Feet keep their bind rotation: a model stands flat in its bind pose, so the swing that straightens the leg above
    // must not tilt them.
    const core::Quat LThighSwing =
        CalibrateLimbSegment(HumanoidBoneId::LeftUpperLeg, HumanoidBoneId::LeftLowerLeg, DownAxis, IdentityQ);
    CalibrateLimbSegment(HumanoidBoneId::LeftLowerLeg, HumanoidBoneId::LeftFoot, DownAxis, LThighSwing);

    const core::Quat RThighSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightUpperLeg, HumanoidBoneId::RightLowerLeg, DownAxis, IdentityQ);
    CalibrateLimbSegment(HumanoidBoneId::RightLowerLeg, HumanoidBoneId::RightFoot, DownAxis, RThighSwing);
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
        // Convert trailing .l/.r or _l/_r (Rigify / UE Mannequin) into leading left/right.
        if (Lower.size() > 2u && (Lower.ends_with(".l") || Lower.ends_with("_l"))) {
            Lower = "left" + Lower.substr(0u, Lower.size() - 2u);
        } else if (Lower.size() > 2u && (Lower.ends_with(".r") || Lower.ends_with("_r"))) {
            Lower = "right" + Lower.substr(0u, Lower.size() - 2u);
        }
        return core::ToLowerAsciiLettersAndDigits(Lower);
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

struct SpringBoneSource {
    std::vector<SpringBoneColliderDescription> Colliders;
    std::vector<SpringBoneColliderGroupDescription> ColliderGroups;
    std::vector<SpringBoneSpringDescription> Springs;
};

void ReadSpringCollider(core::JsonObjectReader& Reader, SpringBoneColliderDescription& Out) {
    Reader.Read("joint_name", Out.JointName);
    Reader.Read("joint_index", Out.JointIndex);
    std::string Shape = "sphere";
    Reader.Read("shape", Shape);
    if (Shape != "sphere" && Shape != "capsule") {
        Reader.Fail("shape", "must be sphere or capsule");
    }
    Out.Shape = Shape == "capsule" ? SpringBoneColliderShape::Capsule : SpringBoneColliderShape::Sphere;
    Reader.Read("offset", Out.Offset);
    Out.Tail = Out.Offset;
    Reader.Read("tail", Out.Tail);
    Reader.Read("radius", Out.Radius);
    Out.Radius = NonNegativeOr(Out.Radius, 0.0f);
}

void ReadSpringJoint(core::JsonObjectReader& Reader, SpringBoneJointDescription& Out) {
    Reader.Read("joint_name", Out.JointName);
    Reader.Read("joint_index", Out.JointIndex);
    Reader.Read("hit_radius", Out.HitRadius);
    Reader.Read("stiffness", Out.Stiffness);
    Reader.Read("gravity_power", Out.GravityPower);
    Reader.Read("gravity_direction", Out.GravityDirection);
    Reader.Read("drag_force", Out.DragForce);
    Reader.Read("max_angle_rad", Out.MaxAngleRad);
    Reader.Read("rigid", Out.Rigid);
    Reader.Read("pose_pull", Out.PosePull);
    Reader.Read("side_joints", Out.SideJointNames);
    Out.HitRadius = NonNegativeOr(Out.HitRadius, 0.0f);
    Out.Stiffness = NonNegativeOr(Out.Stiffness, 1.0f);
    Out.DragForce = std::clamp(Out.DragForce, 0.0f, 1.0f);
    Out.MaxAngleRad = NonNegativeOr(Out.MaxAngleRad, 0.0f);
    Out.PosePull = std::clamp(Out.PosePull, 0.0f, 1.0f);
}

void ReadSpring(core::JsonObjectReader& Reader, SpringBoneSpringDescription& Out) {
    Reader.Read("name", Out.Name);
    Reader.Read("center_joint_name", Out.CenterJointName);
    Reader.Read("center_joint_index", Out.CenterJointIndex);
    if (Out.CenterJointName.empty()) {
        Out.CenterJointIndex = -1;
    }
    Reader.Read("end_tail_local_offset", Out.EndTailLocalOffset);
    Reader.Read("collider_groups", Out.ColliderGroupIndices);
    Reader.ReadArray("joints", Out.Joints, ReadSpringJoint);
}

// Entries without a joint name are dropped; collider groups and springs keep only references to colliders and groups
// that are kept, renumbered.
void ReadSpringBones(core::JsonObjectReader& Reader, SpringBoneSetDescription& OutSet) {
    SpringBoneSource Source;
    Reader.ReadArray("colliders", Source.Colliders, ReadSpringCollider);
    Reader.ReadArray("collider_groups", Source.ColliderGroups, [](core::JsonObjectReader& Group, auto& Parsed) {
        Group.Read("name", Parsed.Name);
        Group.Read("colliders", Parsed.ColliderIndices);
    });
    Reader.ReadArray("springs", Source.Springs, ReadSpring);
    if (Reader.HasError()) {
        return;
    }

    SpringBoneSetDescription Set;
    std::vector<i32> ColliderRemap(Source.Colliders.size(), -1);
    for (usize Index = 0; Index < Source.Colliders.size(); ++Index) {
        if (!Source.Colliders[Index].JointName.empty()) {
            ColliderRemap[Index] = static_cast<i32>(Set.Colliders.size());
            Set.Colliders.push_back(std::move(Source.Colliders[Index]));
        }
    }
    const auto Remap = [](const std::vector<u32>& Raw, const std::vector<i32>& Table, std::vector<u32>& Out) {
        Out.clear();
        for (const u32 Index : Raw) {
            if (Index < Table.size() && Table[Index] >= 0) {
                Out.push_back(static_cast<u32>(Table[Index]));
            }
        }
    };
    std::vector<i32> GroupRemap(Source.ColliderGroups.size(), -1);
    for (usize Index = 0; Index < Source.ColliderGroups.size(); ++Index) {
        SpringBoneColliderGroupDescription Group = std::move(Source.ColliderGroups[Index]);
        const std::vector<u32> RawColliders = std::move(Group.ColliderIndices);
        Remap(RawColliders, ColliderRemap, Group.ColliderIndices);
        GroupRemap[Index] = static_cast<i32>(Set.ColliderGroups.size());
        Set.ColliderGroups.push_back(std::move(Group));
    }
    for (SpringBoneSpringDescription& Spring : Source.Springs) {
        const std::vector<u32> RawGroups = std::move(Spring.ColliderGroupIndices);
        Remap(RawGroups, GroupRemap, Spring.ColliderGroupIndices);
        std::erase_if(Spring.Joints, [](const SpringBoneJointDescription& Joint) {
            return Joint.JointName.empty();
        });
        if (!Spring.Joints.empty()) {
            Set.Springs.push_back(std::move(Spring));
        }
    }
    OutSet = std::move(Set);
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
    std::string& OutError,
    const SkeletonAssetData* OptionalSkeleton
) {
    // Comments are allowed: a model's hand-written override sidecar uses the same format.
    const nlohmann::json Root = nlohmann::json::parse(JsonText, nullptr, false, true);
    core::JsonObjectReader Reader(Root, "avatar");
    HumanoidAvatarData Parsed{};
    u32 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    Reader.Read("skeleton_path", Parsed.SkeletonLogicalPath);
    Reader.Read("reference_hips_height_m", Parsed.ReferenceHipsHeightM);
    Reader.Read("total_height_m", Parsed.TotalHeightM);
    Reader.Read("normalized_from_negative_z", Parsed.NormalizedFromNegativeZ);
    Parsed.ReferenceHipsHeightM = std::max(0.10f, Parsed.ReferenceHipsHeightM);
    Parsed.TotalHeightM = std::max(0.20f, Parsed.TotalHeightM);

    // "bones": VRM bone name -> {joint_index, joint_name, rotations}, or just the joint name.
    Reader.ReadObject("bones", [&Parsed](core::JsonObjectReader& Bones) {
        for (const std::string& Key : Bones.Keys()) {
            const HumanoidBoneId BoneId = ParseHumanoidBoneId(Key);
            if (BoneId == HumanoidBoneId::Invalid) {
                Bones.Fail(Key, "is not a humanoid bone name");
                return;
            }
            HumanoidBoneMapping& Entry = Parsed.Bones[static_cast<usize>(BoneId)];
            const nlohmann::json* Value = Bones.Find(Key);
            if (Value != nullptr && Value->is_string()) {
                Bones.Read(Key, Entry.JointName);
                continue;
            }
            Bones.ReadObject(Key, [&Entry](core::JsonObjectReader& Bone) {
                Bone.Read("joint_index", Entry.JointIndex);
                Bone.Read("joint_name", Entry.JointName);
                ReadQuatWxyz(Bone, "bind_model_rotation", Entry.BindModelRotation);
                Entry.TPoseModelRotation = Entry.BindModelRotation;
                ReadQuatWxyz(Bone, "tpose_model_rotation", Entry.TPoseModelRotation);
            });
        }
    });

    Reader.ReadArray("sockets", Parsed.Sockets, [](core::JsonObjectReader& Socket, BoneSocketDescription& Out) {
        Socket.ReadRequired("name", Out.Name);
        std::string ParentBone;
        Socket.Read("parent_bone", ParentBone);
        Out.ParentBone = ParseHumanoidBoneId(ParentBone);
        if (!ParentBone.empty() && Out.ParentBone == HumanoidBoneId::Invalid) {
            Socket.Fail("parent_bone", "is not a humanoid bone name");
        }
        Socket.Read("joint_name", Out.JointName);
        Socket.Read("joint_index", Out.JointIndex);
        Socket.Read("local_offset", Out.LocalOffset);
        ReadQuatWxyz(Socket, "local_rotation", Out.LocalRotation);
        Socket.Read("local_scale", Out.LocalScale);
    });

    Reader.ReadArray(
        "expressions",
        Parsed.Expressions,
        [](core::JsonObjectReader& Expression, ExpressionBindingDescription& Out) {
            Expression.Read("preset", Out.CustomName);
            Out.Preset = ParseExpressionPresetId(Out.CustomName);
            Expression.Read("is_binary", Out.IsBinary);
            Expression.ReadArray("morph_binds", Out.MorphBinds, [](core::JsonObjectReader& Bind, auto& BindOut) {
                Bind.Read("mesh", BindOut.MeshLogicalPath);
                Bind.Read("morph_name", BindOut.MorphTargetName);
                Bind.Read("morph_index", BindOut.MorphTargetIndex);
                Bind.Read("weight_scale", BindOut.WeightScale);
            });
        }
    );

    Reader.ReadObject("spring_bones", [&Parsed](core::JsonObjectReader& SpringBones) {
        ReadSpringBones(SpringBones, Parsed.SpringBones);
    });

    if (!Reader.Finish(OutError)) {
        return false;
    }
    if (OptionalSkeleton != nullptr) {
        Parsed.ResolveJointIndices(*OptionalSkeleton);
    }
    PopulateDefaultHumanoidSockets(Parsed);
    OutAvatar = std::move(Parsed);
    return true;
}

}  // namespace plana::asset
