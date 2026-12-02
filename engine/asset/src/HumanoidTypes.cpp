#include "plana/asset/HumanoidTypes.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"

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
    usize IdxA = 0;
    usize IdxB = 0;
    const auto IsAsciiAlnum = [](char Ch) constexpr noexcept {
        return (Ch >= '0' && Ch <= '9') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= 'a' && Ch <= 'z');
    };
    const auto ToLowerAscii = [](char Ch) constexpr noexcept {
        return (Ch >= 'A' && Ch <= 'Z') ? static_cast<char>(Ch - 'A' + 'a') : Ch;
    };
    while (true) {
        while (IdxA < Lhs.size() && !IsAsciiAlnum(Lhs[IdxA])) {
            ++IdxA;
        }
        while (IdxB < Rhs.size() && !IsAsciiAlnum(Rhs[IdxB])) {
            ++IdxB;
        }
        if (IdxA == Lhs.size() || IdxB == Rhs.size()) {
            return IdxA == Lhs.size() && IdxB == Rhs.size();
        }
        if (ToLowerAscii(Lhs[IdxA]) != ToLowerAscii(Rhs[IdxB])) {
            return false;
        }
        ++IdxA;
        ++IdxB;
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

core::Quat ExtractNormalizedRotation(const core::Mat4& Mat) {
    const core::Vec3 Col0{Mat[0]};
    const core::Vec3 Col1{Mat[1]};
    const core::Vec3 Col2{Mat[2]};
    const f32 Sx = glm::length(Col0);
    const f32 Sy = glm::length(Col1);
    const f32 Sz = glm::length(Col2);
    if (Sx <= 1e-6f || Sy <= 1e-6f || Sz <= 1e-6f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    core::Mat3 Rot3{Col0 / Sx, Col1 / Sy, Col2 / Sz};
    if (glm::determinant(Rot3) < 0.0f) {
        Rot3[0] = -Rot3[0];
    }
    return glm::normalize(glm::quat_cast(Rot3));
}

bool ParseQuatWxyzJson(const nlohmann::json& Arr, core::Quat& OutQuat) {
    if (!Arr.is_array() || Arr.size() != 4u) {
        return false;
    }
    std::array<f32, 4> Vals{};
    for (usize Idx = 0; Idx < 4u; ++Idx) {
        if (!Arr[Idx].is_number()) {
            return false;
        }
        Vals[Idx] = static_cast<f32>(Arr[Idx].get<f64>());
        if (!std::isfinite(Vals[Idx])) {
            return false;
        }
    }
    const core::Quat Raw{Vals[0], Vals[1], Vals[2], Vals[3]};
    const f32 LenSq = glm::dot(Raw, Raw);
    OutQuat = (LenSq > 1e-8f) ? glm::normalize(Raw) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    return true;
}

bool ParseVec3Json(const nlohmann::json& Arr, core::Vec3& OutVec) {
    if (!Arr.is_array() || Arr.size() != 3u) {
        return false;
    }
    for (usize Idx = 0; Idx < 3u; ++Idx) {
        if (!Arr[Idx].is_number()) {
            return false;
        }
        const auto Val = static_cast<f32>(Arr[Idx].get<f64>());
        if (!std::isfinite(Val)) {
            return false;
        }
        OutVec[static_cast<int>(Idx)] = Val;
    }
    return true;
}

std::string JsonStringOr(const nlohmann::json& Obj, std::string_view Key, std::string_view DefaultVal = {}) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_string()) {
            return It->get<std::string>();
        }
    }
    return std::string(DefaultVal);
}

f32 JsonFloatOr(const nlohmann::json& Obj, std::string_view Key, f32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number()) {
            const auto Val = static_cast<f32>(It->get<f64>());
            return std::isfinite(Val) ? Val : DefaultVal;
        }
    }
    return DefaultVal;
}

i32 JsonIntOr(const nlohmann::json& Obj, std::string_view Key, i32 DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_number_integer()) {
            return It->get<i32>();
        }
    }
    return DefaultVal;
}

bool JsonBoolOr(const nlohmann::json& Obj, std::string_view Key, bool DefaultVal) {
    if (Obj.is_object()) {
        if (const auto It = Obj.find(Key); It != Obj.end() && It->is_boolean()) {
            return It->get<bool>();
        }
    }
    return DefaultVal;
}

core::Quat ShortestArcQuat(const core::Vec3& FromUnit, const core::Vec3& ToUnit) noexcept {
    const f32 CosTheta = glm::clamp(glm::dot(FromUnit, ToUnit), -1.0f, 1.0f);
    if (CosTheta > 0.99995f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (CosTheta < -0.99995f) {
        core::Vec3 Ortho = glm::cross(core::Vec3{0.0f, 0.0f, 1.0f}, FromUnit);
        if (glm::dot(Ortho, Ortho) < 1e-6f) {
            Ortho = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, FromUnit);
        }
        Ortho = glm::normalize(Ortho);
        return core::Quat{0.0f, Ortho.x, Ortho.y, Ortho.z};
    }
    const core::Vec3 Axis = glm::cross(FromUnit, ToUnit);
    const f32 S = std::sqrt((1.0f + CosTheta) * 2.0f);
    const f32 InvS = 1.0f / S;
    return glm::normalize(core::Quat{S * 0.5f, Axis.x * InvS, Axis.y * InvS, Axis.z * InvS});
}

}  // namespace

const char* HumanoidBoneIdToVrmName(HumanoidBoneId Bone) noexcept {
    const auto Idx = static_cast<usize>(Bone);
    if (Idx < BoneTable.size()) {
        return BoneTable[Idx].VrmName;
    }
    return "invalid";
}

const char* HumanoidBoneIdToPascalName(HumanoidBoneId Bone) noexcept {
    const auto Idx = static_cast<usize>(Bone);
    if (Idx < BoneTable.size()) {
        return BoneTable[Idx].PascalName;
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
    const auto Idx = static_cast<usize>(Bone);
    return Idx < BoneTable.size() && BoneTable[Idx].Required;
}

HumanoidBoneId GetHumanoidParentBone(HumanoidBoneId Bone) noexcept {
    const auto Idx = static_cast<usize>(Bone);
    if (Idx < BoneTable.size()) {
        return BoneTable[Idx].Parent;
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
    for (usize Idx = 0; Idx < HumanoidBoneCount; ++Idx) {
        if (BoneTable[Idx].Required && !Bones[Idx].IsMapped()) {
            return false;
        }
    }
    return true;
}

i32 HumanoidAvatarData::FindJointIndex(HumanoidBoneId Bone) const noexcept {
    const auto Idx = static_cast<usize>(Bone);
    if (Idx < Bones.size()) {
        return Bones[Idx].JointIndex;
    }
    return -1;
}

HumanoidBoneId HumanoidAvatarData::FindBoneByJointIndex(u32 JointIndex) const noexcept {
    for (usize Idx = 0; Idx < Bones.size(); ++Idx) {
        if (Bones[Idx].JointIndex >= 0 && std::cmp_equal(Bones[Idx].JointIndex, JointIndex)) {
            return static_cast<HumanoidBoneId>(Idx);
        }
    }
    return HumanoidBoneId::Invalid;
}

const BoneSocketDesc* HumanoidAvatarData::FindSocket(std::string_view SocketName) const noexcept {
    for (const BoneSocketDesc& Sock : Sockets) {
        if (Sock.Name == SocketName) {
            return &Sock;
        }
    }
    return nullptr;
}

const ExpressionBindingDesc* HumanoidAvatarData::FindExpressionPreset(ExpressionPresetId Preset) const noexcept {
    if (Preset == ExpressionPresetId::Invalid) {
        return nullptr;
    }
    for (const ExpressionBindingDesc& Exp : Expressions) {
        if (Exp.Preset == Preset) {
            return &Exp;
        }
    }
    return nullptr;
}

u32 SpringBoneSetDesc::TotalJointCount() const noexcept {
    usize Count = 0;
    for (const SpringBoneSpringDesc& Spring : Springs) {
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
    for (SpringBoneColliderDesc& Collider : SpringBones.Colliders) {
        ResolveSpringJoint(Collider.JointName, Collider.JointIndex);
    }
    for (SpringBoneSpringDesc& Spring : SpringBones.Springs) {
        ResolveSpringJoint(Spring.CenterJointName, Spring.CenterJointIndex);
        for (SpringBoneJointDesc& Joint : Spring.Joints) {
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

    for (BoneSocketDesc& Sock : Sockets) {
        if (!Sock.JointName.empty()) {
            Sock.JointIndex = Skeleton.FindJointIndexByName(Sock.JointName);
        }
        if (Sock.JointIndex >= 0 && std::cmp_greater_equal(Sock.JointIndex, Skeleton.Joints.size())) {
            Sock.JointIndex = -1;
        }
        if (Sock.JointIndex < 0 && Sock.ParentBone != HumanoidBoneId::Invalid) {
            Sock.JointIndex = FindJointIndex(Sock.ParentBone);
            if (Sock.JointIndex >= 0) {
                Sock.JointName = Skeleton.Joints[static_cast<usize>(Sock.JointIndex)].Name;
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
    auto EvalJoint = [&](auto&& Self, usize Idx) -> void {
        if (Visited[Idx] == 2u) {
            return;
        }
        if (Visited[Idx] == 1u) {
            Visited[Idx] = 2u;
            return;
        }
        Visited[Idx] = 1u;
        const SkeletonJointDesc& Joint = Skeleton.Joints[Idx];
        const core::Mat4 LocalMat = glm::translate(core::Mat4{1.0f}, Joint.BindTranslation) *
            glm::mat4_cast(Joint.BindRotation) * glm::scale(core::Mat4{1.0f}, Joint.BindScale);
        if (Joint.ParentIndex >= 0 && std::cmp_less(Joint.ParentIndex, Skeleton.Joints.size())) {
            const auto ParentU = static_cast<usize>(Joint.ParentIndex);
            Self(Self, ParentU);
            OutBindModelMatrices[Idx] = OutBindModelMatrices[ParentU] * LocalMat;
        } else {
            OutBindModelMatrices[Idx] = LocalMat;
        }
        Visited[Idx] = 2u;
    };
    for (usize Idx = 0; Idx < JointCount; ++Idx) {
        EvalJoint(EvalJoint, Idx);
    }
}

void CalibrateHumanoidTPoseRotations(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar) {
    auto CalibrateLimbSegment = [&](HumanoidBoneId ParentBone,
                                    HumanoidBoneId ChildBone,
                                    const core::Vec3& IdealDirModel,
                                    core::Quat AccumulatedParentSwing) -> core::Quat {
        const i32 PIdx = InOutAvatar.FindJointIndex(ParentBone);
        const i32 CIdx = InOutAvatar.FindJointIndex(ChildBone);
        if (PIdx < 0 || CIdx < 0 || std::cmp_greater_equal(PIdx, BindModelMatrices.size()) ||
            std::cmp_greater_equal(CIdx, BindModelMatrices.size())) {
            return AccumulatedParentSwing;
        }
        HumanoidBoneMapping& PSlot = InOutAvatar.Bones[static_cast<usize>(ParentBone)];
        const core::Vec3 PPos{BindModelMatrices[static_cast<usize>(PIdx)][3]};
        const core::Vec3 CPos{BindModelMatrices[static_cast<usize>(CIdx)][3]};
        const core::Vec3 RawSeg = CPos - PPos;
        const f32 SegLen = glm::length(RawSeg);
        if (SegLen <= 1e-4f) {
            PSlot.TPoseModelRotation = glm::normalize(AccumulatedParentSwing * PSlot.BindModelRotation);
            return AccumulatedParentSwing;
        }
        const core::Vec3 RotatedSegDir = glm::normalize(AccumulatedParentSwing * (RawSeg / SegLen));
        const f32 CosAngle = glm::clamp(glm::dot(RotatedSegDir, IdealDirModel), -1.0f, 1.0f);
        // Only apply A-pose swing correction when limb deviates > 4 degrees from T-pose axis.
        core::Quat TotalSwing = AccumulatedParentSwing;
        if (CosAngle < std::cos(glm::radians(4.0f))) {
            const core::Quat ExtraSwing = ShortestArcQuat(RotatedSegDir, IdealDirModel);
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
    for (auto BIdx = static_cast<usize>(HumanoidBoneId::LeftThumbMetacarpal);
         BIdx <= static_cast<usize>(HumanoidBoneId::LeftLittleDistal);
         ++BIdx) {
        ApplySwingIfMapped(static_cast<HumanoidBoneId>(BIdx), LLowerSwing);
    }

    const core::Quat RUpperSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightUpperArm, HumanoidBoneId::RightLowerArm, RightAxis, IdentityQ);
    const core::Quat RLowerSwing =
        CalibrateLimbSegment(HumanoidBoneId::RightLowerArm, HumanoidBoneId::RightHand, RightAxis, RUpperSwing);
    ApplySwingIfMapped(HumanoidBoneId::RightHand, RLowerSwing);
    for (auto BIdx = static_cast<usize>(HumanoidBoneId::RightThumbMetacarpal);
         BIdx <= static_cast<usize>(HumanoidBoneId::RightLittleDistal);
         ++BIdx) {
        ApplySwingIfMapped(static_cast<HumanoidBoneId>(BIdx), RLowerSwing);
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
            i32 JointIdx = Avatar.FindJointIndex(PrimaryBone);
            if (JointIdx < 0 && FallbackBone != HumanoidBoneId::Invalid) {
                Chosen = FallbackBone;
                JointIdx = Avatar.FindJointIndex(FallbackBone);
            }
            if (JointIdx < 0) {
                return;
            }
            const HumanoidBoneMapping& Mapped = Avatar.Bones[static_cast<usize>(Chosen)];
            const core::Quat InvTPose = glm::normalize(glm::inverse(Mapped.TPoseModelRotation));
            BoneSocketDesc Desc{};
            Desc.Name = std::string(Name);
            Desc.ParentBone = Chosen;
            Desc.JointIndex = JointIdx;
            Desc.JointName = Mapped.JointName;
            Desc.LocalOffset = InvTPose * Offset;
            Desc.LocalRotation = InvTPose;
            Avatar.Sockets.push_back(std::move(Desc));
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

HumanoidAvatarData BuildHeuristicAvatarFromSkeleton(const SkeletonAssetData& Skeleton) {
    HumanoidAvatarData Avatar{};
    Avatar.SkeletonLogicalPath = Skeleton.LogicalPath;
    if (Skeleton.Joints.empty()) {
        return Avatar;
    }

    std::vector<core::Mat4> BindModel;
    ComputeSkeletonBindModelMatrices(Skeleton, BindModel);

    auto StripRigPrefix = [](std::string_view RawName) -> std::string {
        std::string Str(RawName);
        if (const usize Colon = Str.rfind(':'); Colon != std::string::npos) {
            Str = Str.substr(Colon + 1u);
        }
        if (const usize Pipe = Str.rfind('|'); Pipe != std::string::npos) {
            Str = Str.substr(Pipe + 1u);
        }
        std::string Lower;
        Lower.reserve(Str.size());
        for (const char Ch : Str) {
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
    for (usize JIdx = 0; JIdx < Skeleton.Joints.size(); ++JIdx) {
        const std::string Clean = StripRigPrefix(Skeleton.Joints[JIdx].Name);
        if (Clean == "root" && RootFallbackJoint < 0) {
            RootFallbackJoint = static_cast<i32>(JIdx);
        }
        const HumanoidBoneId Matched = MatchBoneToken(Clean);
        if (Matched == HumanoidBoneId::Invalid) {
            continue;
        }
        HumanoidBoneMapping& Slot = Avatar.Bones[static_cast<usize>(Matched)];
        if (Slot.IsMapped()) {
            continue;
        }
        Slot.JointIndex = static_cast<i32>(JIdx);
        Slot.JointName = Skeleton.Joints[JIdx].Name;
        Slot.BindModelRotation = ExtractNormalizedRotation(BindModel[JIdx]);
        Slot.TPoseModelRotation = Slot.BindModelRotation;
    }

    // Only fall back to "root" as Hips when no explicit hips/pelvis/torso joint exists!
    HumanoidBoneMapping& HipsSlot = Avatar.Bones[static_cast<usize>(HumanoidBoneId::Hips)];
    if (!HipsSlot.IsMapped() && RootFallbackJoint >= 0) {
        const auto RIdx = static_cast<usize>(RootFallbackJoint);
        HipsSlot.JointIndex = RootFallbackJoint;
        HipsSlot.JointName = Skeleton.Joints[RIdx].Name;
        HipsSlot.BindModelRotation = ExtractNormalizedRotation(BindModel[RIdx]);
        HipsSlot.TPoseModelRotation = HipsSlot.BindModelRotation;
    }

    f32 MinFootY = 0.0f;
    bool HasFootY = false;
    for (const HumanoidBoneId FootId :
         {HumanoidBoneId::LeftToes, HumanoidBoneId::RightToes, HumanoidBoneId::LeftFoot, HumanoidBoneId::RightFoot}) {
        const i32 JIdx = Avatar.FindJointIndex(FootId);
        if (JIdx >= 0) {
            const f32 Y = BindModel[static_cast<usize>(JIdx)][3].y;
            MinFootY = HasFootY ? std::min(MinFootY, Y) : Y;
            HasFootY = true;
        }
    }
    const i32 HipsIdx = Avatar.FindJointIndex(HumanoidBoneId::Hips);
    if (HipsIdx >= 0) {
        const f32 HipsY = BindModel[static_cast<usize>(HipsIdx)][3].y;
        const f32 BaseY = std::min(0.0f, MinFootY);
        Avatar.ReferenceHipsHeightM = std::max(0.15f, HipsY - BaseY);
    }
    const i32 HeadIdx = Avatar.FindJointIndex(HumanoidBoneId::Head);
    if (HeadIdx >= 0) {
        Avatar.TotalHeightM = std::max(
            Avatar.ReferenceHipsHeightM + 0.3f,
            BindModel[static_cast<usize>(HeadIdx)][3].y + 0.18f - std::min(0.0f, MinFootY)
        );
    }

    CalibrateHumanoidTPoseRotations(BindModel, Avatar);
    PopulateDefaultHumanoidSockets(Avatar);
    return Avatar;
}

namespace {

nlohmann::json SerializeSpringBonesToJson(const SpringBoneSetDesc& Set) {
    const auto Vec3Json = [](const core::Vec3& Vec) {
        return nlohmann::json::array({Vec.x, Vec.y, Vec.z});
    };

    nlohmann::json CollidersArr = nlohmann::json::array();
    for (const SpringBoneColliderDesc& Collider : Set.Colliders) {
        nlohmann::json Obj{
            {"joint_name", Collider.JointName},
            {"joint_index", Collider.JointIndex},
            {"shape", Collider.Shape == SpringBoneColliderShape::Capsule ? "capsule" : "sphere"},
            {"offset", Vec3Json(Collider.Offset)},
            {"radius", Collider.Radius},
        };
        if (Collider.Shape == SpringBoneColliderShape::Capsule) {
            Obj["tail"] = Vec3Json(Collider.Tail);
        }
        CollidersArr.push_back(std::move(Obj));
    }

    nlohmann::json GroupsArr = nlohmann::json::array();
    for (const SpringBoneColliderGroupDesc& Group : Set.ColliderGroups) {
        GroupsArr.push_back({
            {"name", Group.Name},
            {"colliders", Group.ColliderIndices},
        });
    }

    nlohmann::json SpringsArr = nlohmann::json::array();
    for (const SpringBoneSpringDesc& Spring : Set.Springs) {
        nlohmann::json JointsArr = nlohmann::json::array();
        for (const SpringBoneJointDesc& Joint : Spring.Joints) {
            nlohmann::json JointJson{
                {"joint_name", Joint.JointName},
                {"joint_index", Joint.JointIndex},
                {"hit_radius", Joint.HitRadius},
                {"stiffness", Joint.Stiffness},
                {"gravity_power", Joint.GravityPower},
                {"gravity_dir", Vec3Json(Joint.GravityDir)},
                {"drag_force", Joint.DragForce},
            };
            if (Joint.MaxAngleRad > 0.0f) {
                JointJson["max_angle_rad"] = Joint.MaxAngleRad;
            }
            JointsArr.push_back(std::move(JointJson));
        }
        SpringsArr.push_back({
            {"name", Spring.Name},
            {"center_joint_name", Spring.CenterJointName},
            {"center_joint_index", Spring.CenterJointIndex},
            {"collider_groups", Spring.ColliderGroupIndices},
            {"end_tail_local_offset", Vec3Json(Spring.EndTailLocalOffset)},
            {"joints", std::move(JointsArr)},
        });
    }

    return nlohmann::json{
        {"colliders", std::move(CollidersArr)},
        {"collider_groups", std::move(GroupsArr)},
        {"springs", std::move(SpringsArr)},
    };
}

void ParseU32IndexArray(const nlohmann::json& Obj, std::string_view Key, usize Limit, std::vector<u32>& OutIndices) {
    const auto It = Obj.find(Key);
    if (It == Obj.end() || !It->is_array()) {
        return;
    }
    for (const auto& Item : *It) {
        if (!Item.is_number_integer()) {
            continue;
        }
        const i64 Val = Item.get<i64>();
        if (Val >= 0 && std::cmp_less(Val, Limit)) {
            OutIndices.push_back(static_cast<u32>(Val));
        }
    }
}

// Tolerant parser: malformed entries are skipped while indices stay consistent (collider groups and
// springs only keep references to entries that survived validation).
void ParseSpringBonesFromJson(const nlohmann::json& Obj, SpringBoneSetDesc& OutSet) {
    OutSet = SpringBoneSetDesc{};
    if (!Obj.is_object()) {
        return;
    }
    const auto SafeNonNegative = [](f32 Val, f32 Fallback) {
        return (std::isfinite(Val) && Val >= 0.0f) ? Val : Fallback;
    };

    std::vector<i32> ColliderRemap;
    if (const auto It = Obj.find("colliders"); It != Obj.end() && It->is_array()) {
        ColliderRemap.assign(It->size(), -1);
        for (usize Idx = 0; Idx < It->size(); ++Idx) {
            const auto& ColJson = (*It)[Idx];
            if (!ColJson.is_object()) {
                continue;
            }
            SpringBoneColliderDesc Collider{};
            Collider.JointName = JsonStringOr(ColJson, "joint_name");
            if (Collider.JointName.empty()) {
                continue;
            }
            Collider.JointIndex = JsonIntOr(ColJson, "joint_index", -1);
            Collider.Shape = (JsonStringOr(ColJson, "shape", "sphere") == "capsule") ? SpringBoneColliderShape::Capsule
                                                                                     : SpringBoneColliderShape::Sphere;
            if (ColJson.contains("offset")) {
                ParseVec3Json(ColJson["offset"], Collider.Offset);
            }
            Collider.Tail = Collider.Offset;
            if (ColJson.contains("tail")) {
                ParseVec3Json(ColJson["tail"], Collider.Tail);
            }
            Collider.Radius = SafeNonNegative(JsonFloatOr(ColJson, "radius", 0.0f), 0.0f);
            ColliderRemap[Idx] = static_cast<i32>(OutSet.Colliders.size());
            OutSet.Colliders.push_back(std::move(Collider));
        }
    }

    std::vector<i32> GroupRemap;
    if (const auto It = Obj.find("collider_groups"); It != Obj.end() && It->is_array()) {
        GroupRemap.assign(It->size(), -1);
        for (usize Idx = 0; Idx < It->size(); ++Idx) {
            const auto& GroupJson = (*It)[Idx];
            if (!GroupJson.is_object()) {
                continue;
            }
            SpringBoneColliderGroupDesc Group{};
            Group.Name = JsonStringOr(GroupJson, "name");
            std::vector<u32> RawIndices;
            ParseU32IndexArray(GroupJson, "colliders", ColliderRemap.size(), RawIndices);
            for (const u32 Raw : RawIndices) {
                if (ColliderRemap[Raw] >= 0) {
                    Group.ColliderIndices.push_back(static_cast<u32>(ColliderRemap[Raw]));
                }
            }
            GroupRemap[Idx] = static_cast<i32>(OutSet.ColliderGroups.size());
            OutSet.ColliderGroups.push_back(std::move(Group));
        }
    }

    if (const auto It = Obj.find("springs"); It != Obj.end() && It->is_array()) {
        for (const auto& SpringJson : *It) {
            if (!SpringJson.is_object() || !SpringJson.contains("joints") || !SpringJson["joints"].is_array()) {
                continue;
            }
            SpringBoneSpringDesc Spring{};
            Spring.Name = JsonStringOr(SpringJson, "name");
            Spring.CenterJointName = JsonStringOr(SpringJson, "center_joint_name");
            Spring.CenterJointIndex =
                Spring.CenterJointName.empty() ? -1 : JsonIntOr(SpringJson, "center_joint_index", -1);
            if (SpringJson.contains("end_tail_local_offset")) {
                ParseVec3Json(SpringJson["end_tail_local_offset"], Spring.EndTailLocalOffset);
            }
            std::vector<u32> RawGroups;
            ParseU32IndexArray(SpringJson, "collider_groups", GroupRemap.size(), RawGroups);
            for (const u32 Raw : RawGroups) {
                if (GroupRemap[Raw] >= 0) {
                    Spring.ColliderGroupIndices.push_back(static_cast<u32>(GroupRemap[Raw]));
                }
            }
            for (const auto& JointJson : SpringJson["joints"]) {
                if (!JointJson.is_object()) {
                    continue;
                }
                SpringBoneJointDesc Joint{};
                Joint.JointName = JsonStringOr(JointJson, "joint_name");
                if (Joint.JointName.empty()) {
                    continue;
                }
                Joint.JointIndex = JsonIntOr(JointJson, "joint_index", -1);
                Joint.HitRadius = SafeNonNegative(JsonFloatOr(JointJson, "hit_radius", 0.0f), 0.0f);
                Joint.Stiffness = SafeNonNegative(JsonFloatOr(JointJson, "stiffness", 1.0f), 1.0f);
                Joint.GravityPower = JsonFloatOr(JointJson, "gravity_power", 0.0f);
                if (JointJson.contains("gravity_dir")) {
                    ParseVec3Json(JointJson["gravity_dir"], Joint.GravityDir);
                }
                Joint.DragForce = std::clamp(JsonFloatOr(JointJson, "drag_force", 0.5f), 0.0f, 1.0f);
                Joint.MaxAngleRad = SafeNonNegative(JsonFloatOr(JointJson, "max_angle_rad", 0.0f), 0.0f);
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
    nlohmann::json BonesObj = nlohmann::json::object();
    for (usize Idx = 0; Idx < HumanoidBoneCount; ++Idx) {
        const HumanoidBoneMapping& Entry = Avatar.Bones[Idx];
        if (!Entry.IsMapped() && Entry.JointName.empty()) {
            continue;
        }
        const auto BoneId = static_cast<HumanoidBoneId>(Idx);
        BonesObj[HumanoidBoneIdToVrmName(BoneId)] = {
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

    nlohmann::json SocketsArr = nlohmann::json::array();
    for (const BoneSocketDesc& Sock : Avatar.Sockets) {
        nlohmann::json SockObj{
            {"name", Sock.Name},
            {"joint_name", Sock.JointName},
            {"joint_index", Sock.JointIndex},
            {"local_offset", {Sock.LocalOffset.x, Sock.LocalOffset.y, Sock.LocalOffset.z}},
            {"local_rotation",
             {Sock.LocalRotation.w, Sock.LocalRotation.x, Sock.LocalRotation.y, Sock.LocalRotation.z}},
            {"local_scale", {Sock.LocalScale.x, Sock.LocalScale.y, Sock.LocalScale.z}},
        };
        if (Sock.ParentBone != HumanoidBoneId::Invalid) {
            SockObj["parent_bone"] = HumanoidBoneIdToVrmName(Sock.ParentBone);
        }
        SocketsArr.push_back(std::move(SockObj));
    }

    nlohmann::json ExpressionsArr = nlohmann::json::array();
    for (const ExpressionBindingDesc& Exp : Avatar.Expressions) {
        nlohmann::json BindsArr = nlohmann::json::array();
        for (const MorphTargetBindDesc& Bind : Exp.MorphBinds) {
            BindsArr.push_back({
                {"mesh", Bind.MeshLogicalPath},
                {"morph_name", Bind.MorphTargetName},
                {"morph_index", Bind.MorphTargetIndex},
                {"weight_scale", Bind.WeightScale},
            });
        }
        ExpressionsArr.push_back({
            {"preset",
             Exp.Preset != ExpressionPresetId::Invalid ? std::string(ExpressionPresetIdToString(Exp.Preset))
                                                       : Exp.CustomName},
            {"is_binary", Exp.IsBinary},
            {"morph_binds", std::move(BindsArr)},
        });
    }

    nlohmann::json Root{
        {"schema_version", 1},
        {"skeleton_path", Avatar.SkeletonLogicalPath},
        {"reference_hips_height_m", Avatar.ReferenceHipsHeightM},
        {"total_height_m", Avatar.TotalHeightM},
        {"normalized_from_negative_z", Avatar.NormalizedFromNegativeZ},
        {"bones", std::move(BonesObj)},
        {"sockets", std::move(SocketsArr)},
        {"expressions", std::move(ExpressionsArr)},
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
    Parsed.SkeletonLogicalPath = JsonStringOr(Root, "skeleton_path");
    Parsed.ReferenceHipsHeightM = std::max(0.10f, JsonFloatOr(Root, "reference_hips_height_m", 0.94f));
    Parsed.TotalHeightM = std::max(0.20f, JsonFloatOr(Root, "total_height_m", 1.72f));
    Parsed.NormalizedFromNegativeZ = JsonBoolOr(Root, "normalized_from_negative_z", false);

    if (!std::isfinite(Parsed.ReferenceHipsHeightM) || !std::isfinite(Parsed.TotalHeightM)) {
        return false;
    }

    if (Root.contains("bones") && Root["bones"].is_object()) {
        for (const auto& [Key, Val] : Root["bones"].items()) {
            const HumanoidBoneId BoneId = ParseHumanoidBoneId(Key);
            if (BoneId == HumanoidBoneId::Invalid) {
                continue;
            }
            HumanoidBoneMapping& Entry = Parsed.Bones[static_cast<usize>(BoneId)];
            if (Val.is_string()) {
                Entry.JointName = Val.get<std::string>();
            } else if (Val.is_object()) {
                Entry.JointIndex = JsonIntOr(Val, "joint_index", -1);
                Entry.JointName = JsonStringOr(Val, "joint_name");
                if (Val.contains("bind_model_rotation")) {
                    ParseQuatWxyzJson(Val["bind_model_rotation"], Entry.BindModelRotation);
                }
                if (Val.contains("tpose_model_rotation")) {
                    ParseQuatWxyzJson(Val["tpose_model_rotation"], Entry.TPoseModelRotation);
                } else {
                    Entry.TPoseModelRotation = Entry.BindModelRotation;
                }
            }
        }
    }

    if (Root.contains("sockets") && Root["sockets"].is_array()) {
        for (const auto& SockJson : Root["sockets"]) {
            if (!SockJson.is_object()) {
                continue;
            }
            BoneSocketDesc Sock{};
            Sock.Name = JsonStringOr(SockJson, "name");
            if (Sock.Name.empty()) {
                continue;
            }
            Sock.ParentBone = ParseHumanoidBoneId(JsonStringOr(SockJson, "parent_bone"));
            Sock.JointName = JsonStringOr(SockJson, "joint_name");
            Sock.JointIndex = JsonIntOr(SockJson, "joint_index", -1);
            if (SockJson.contains("local_offset")) {
                ParseVec3Json(SockJson["local_offset"], Sock.LocalOffset);
            }
            if (SockJson.contains("local_rotation")) {
                ParseQuatWxyzJson(SockJson["local_rotation"], Sock.LocalRotation);
            }
            if (SockJson.contains("local_scale")) {
                ParseVec3Json(SockJson["local_scale"], Sock.LocalScale);
            }
            Parsed.Sockets.push_back(std::move(Sock));
        }
    }

    if (Root.contains("expressions") && Root["expressions"].is_array()) {
        for (const auto& ExpJson : Root["expressions"]) {
            if (!ExpJson.is_object()) {
                continue;
            }
            ExpressionBindingDesc Exp{};
            const std::string PresetStr = JsonStringOr(ExpJson, "preset");
            Exp.Preset = ParseExpressionPresetId(PresetStr);
            Exp.CustomName = PresetStr;
            Exp.IsBinary = JsonBoolOr(ExpJson, "is_binary", false);
            if (ExpJson.contains("morph_binds") && ExpJson["morph_binds"].is_array()) {
                for (const auto& BindJson : ExpJson["morph_binds"]) {
                    if (!BindJson.is_object()) {
                        continue;
                    }
                    MorphTargetBindDesc Bind{};
                    Bind.MeshLogicalPath = JsonStringOr(BindJson, "mesh");
                    Bind.MorphTargetName = JsonStringOr(BindJson, "morph_name");
                    Bind.MorphTargetIndex = JsonIntOr(BindJson, "morph_index", -1);
                    Bind.WeightScale = JsonFloatOr(BindJson, "weight_scale", 1.0f);
                    if (!std::isfinite(Bind.WeightScale)) {
                        Bind.WeightScale = 1.0f;
                    }
                    Exp.MorphBinds.push_back(std::move(Bind));
                }
            }
            Parsed.Expressions.push_back(std::move(Exp));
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
