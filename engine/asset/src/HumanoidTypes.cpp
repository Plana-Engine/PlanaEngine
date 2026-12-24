#include "plana/asset/HumanoidTypes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/AsciiText.h"

namespace plana::asset {

namespace {

struct BoneMetaEntry {
    HumanoidBoneId Id;
    const char* VrmName;
    bool Required;

    constexpr BoneMetaEntry(HumanoidBoneId InId, const char* InVrmName, bool InRequired) noexcept
        : Id(InId)
        , VrmName(InVrmName)
        , Required(InRequired) {}
};

constexpr std::array<BoneMetaEntry, HumanoidBoneCount> BoneTable = {{
    {HumanoidBoneId::Hips, "hips", true},
    {HumanoidBoneId::Spine, "spine", true},
    {HumanoidBoneId::Chest, "chest", false},
    {HumanoidBoneId::UpperChest, "upperChest", false},
    {HumanoidBoneId::Neck, "neck", false},
    {HumanoidBoneId::Head, "head", true},
    {HumanoidBoneId::LeftEye, "leftEye", false},
    {HumanoidBoneId::RightEye, "rightEye", false},
    {HumanoidBoneId::Jaw, "jaw", false},

    {HumanoidBoneId::LeftUpperLeg, "leftUpperLeg", true},
    {HumanoidBoneId::LeftLowerLeg, "leftLowerLeg", true},
    {HumanoidBoneId::LeftFoot, "leftFoot", true},
    {HumanoidBoneId::LeftToes, "leftToes", false},

    {HumanoidBoneId::RightUpperLeg, "rightUpperLeg", true},
    {HumanoidBoneId::RightLowerLeg, "rightLowerLeg", true},
    {HumanoidBoneId::RightFoot, "rightFoot", true},
    {HumanoidBoneId::RightToes, "rightToes", false},

    {HumanoidBoneId::LeftShoulder, "leftShoulder", false},
    {HumanoidBoneId::LeftUpperArm, "leftUpperArm", true},
    {HumanoidBoneId::LeftLowerArm, "leftLowerArm", true},
    {HumanoidBoneId::LeftHand, "leftHand", true},

    {HumanoidBoneId::RightShoulder, "rightShoulder", false},
    {HumanoidBoneId::RightUpperArm, "rightUpperArm", true},
    {HumanoidBoneId::RightLowerArm, "rightLowerArm", true},
    {HumanoidBoneId::RightHand, "rightHand", true},

    {HumanoidBoneId::LeftThumbMetacarpal, "leftThumbMetacarpal", false},
    {HumanoidBoneId::LeftThumbProximal, "leftThumbProximal", false},
    {HumanoidBoneId::LeftThumbDistal, "leftThumbDistal", false},
    {HumanoidBoneId::LeftIndexProximal, "leftIndexProximal", false},
    {HumanoidBoneId::LeftIndexIntermediate, "leftIndexIntermediate", false},
    {HumanoidBoneId::LeftIndexDistal, "leftIndexDistal", false},
    {HumanoidBoneId::LeftMiddleProximal, "leftMiddleProximal", false},
    {HumanoidBoneId::LeftMiddleIntermediate, "leftMiddleIntermediate", false},
    {HumanoidBoneId::LeftMiddleDistal, "leftMiddleDistal", false},
    {HumanoidBoneId::LeftRingProximal, "leftRingProximal", false},
    {HumanoidBoneId::LeftRingIntermediate, "leftRingIntermediate", false},
    {HumanoidBoneId::LeftRingDistal, "leftRingDistal", false},
    {HumanoidBoneId::LeftLittleProximal, "leftLittleProximal", false},
    {HumanoidBoneId::LeftLittleIntermediate, "leftLittleIntermediate", false},
    {HumanoidBoneId::LeftLittleDistal, "leftLittleDistal", false},

    {HumanoidBoneId::RightThumbMetacarpal, "rightThumbMetacarpal", false},
    {HumanoidBoneId::RightThumbProximal, "rightThumbProximal", false},
    {HumanoidBoneId::RightThumbDistal, "rightThumbDistal", false},
    {HumanoidBoneId::RightIndexProximal, "rightIndexProximal", false},
    {HumanoidBoneId::RightIndexIntermediate, "rightIndexIntermediate", false},
    {HumanoidBoneId::RightIndexDistal, "rightIndexDistal", false},
    {HumanoidBoneId::RightMiddleProximal, "rightMiddleProximal", false},
    {HumanoidBoneId::RightMiddleIntermediate, "rightMiddleIntermediate", false},
    {HumanoidBoneId::RightMiddleDistal, "rightMiddleDistal", false},
    {HumanoidBoneId::RightRingProximal, "rightRingProximal", false},
    {HumanoidBoneId::RightRingIntermediate, "rightRingIntermediate", false},
    {HumanoidBoneId::RightRingDistal, "rightRingDistal", false},
    {HumanoidBoneId::RightLittleProximal, "rightLittleProximal", false},
    {HumanoidBoneId::RightLittleIntermediate, "rightLittleIntermediate", false},
    {HumanoidBoneId::RightLittleDistal, "rightLittleDistal", false},
}};

using ExpressionPresetName = std::pair<std::string_view, ExpressionPresetId>;

// The VRM 1.0 name of each preset comes first, then the VRM 0.x names that are read as well.
constexpr std::array<ExpressionPresetName, 28> ExpressionPresetNames = {{
    {"neutral", ExpressionPresetId::Neutral},
    {"happy", ExpressionPresetId::Happy},
    {"angry", ExpressionPresetId::Angry},
    {"sad", ExpressionPresetId::Sad},
    {"relaxed", ExpressionPresetId::Relaxed},
    {"surprised", ExpressionPresetId::Surprised},
    {"blink", ExpressionPresetId::Blink},
    {"blinkLeft", ExpressionPresetId::BlinkLeft},
    {"blinkRight", ExpressionPresetId::BlinkRight},
    {"aa", ExpressionPresetId::Aa},
    {"ih", ExpressionPresetId::Ih},
    {"ou", ExpressionPresetId::Ou},
    {"ee", ExpressionPresetId::Ee},
    {"oh", ExpressionPresetId::Oh},
    {"lookUp", ExpressionPresetId::LookUp},
    {"lookDown", ExpressionPresetId::LookDown},
    {"lookLeft", ExpressionPresetId::LookLeft},
    {"lookRight", ExpressionPresetId::LookRight},
    {"joy", ExpressionPresetId::Happy},
    {"sorrow", ExpressionPresetId::Sad},
    {"fun", ExpressionPresetId::Relaxed},
    {"blink_l", ExpressionPresetId::BlinkLeft},
    {"blink_r", ExpressionPresetId::BlinkRight},
    {"a", ExpressionPresetId::Aa},
    {"i", ExpressionPresetId::Ih},
    {"u", ExpressionPresetId::Ou},
    {"e", ExpressionPresetId::Ee},
    {"o", ExpressionPresetId::Oh},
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

}  // namespace

const char* HumanoidBoneIdToVrmName(HumanoidBoneId Bone) noexcept {
    const auto Index = static_cast<usize>(Bone);
    if (Index < BoneTable.size()) {
        return BoneTable[Index].VrmName;
    }
    return "invalid";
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
    const bool IsLegBone = Bone >= HumanoidBoneId::LeftUpperLeg && Bone <= HumanoidBoneId::RightToes;
    return Bone < HumanoidBoneId::Count && Bone != HumanoidBoneId::Hips && !IsLegBone;
}

std::string_view ExpressionPresetIdToString(ExpressionPresetId Preset) noexcept {
    const auto Found = std::ranges::find(ExpressionPresetNames, Preset, &ExpressionPresetName::second);
    return Found != ExpressionPresetNames.end() ? Found->first : "invalid";
}

ExpressionPresetId ParseExpressionPresetId(std::string_view Name) noexcept {
    const auto Found = std::ranges::find_if(ExpressionPresetNames, [Name](const ExpressionPresetName& Entry) {
        return EqualsAlnumIgnoreCase(Entry.first, Name);
    });
    return Found != ExpressionPresetNames.end() ? Found->second : ExpressionPresetId::Invalid;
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

std::vector<std::string> HumanoidAvatarData::ListMissingRequiredBones() const {
    std::vector<std::string> Missing;
    for (const BoneMetaEntry& Entry : BoneTable) {
        if (Entry.Required && !Bones[static_cast<usize>(Entry.Id)].IsMapped()) {
            Missing.emplace_back(Entry.VrmName);
        }
    }
    return Missing;
}

bool HumanoidAvatarData::HasUnresolvedJoint() const noexcept {
    return std::ranges::any_of(Bones, [](const HumanoidBoneMapping& Bone) {
        return !Bone.JointName.empty() && !Bone.IsMapped();
    });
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

namespace {

[[nodiscard]] i32 IndexInside(const SkeletonAssetData& Skeleton, i32 JointIndex) noexcept {
    return JointIndex >= 0 && std::cmp_less(JointIndex, Skeleton.Joints.size()) ? JointIndex : -1;
}

// The joint with that name, or the index it already had when it has no name.
[[nodiscard]] i32 ResolveJoint(const SkeletonAssetData& Skeleton, const std::string& Name, i32 JointIndex) {
    return IndexInside(Skeleton, Name.empty() ? JointIndex : Skeleton.FindJointIndexByName(Name));
}

void ResolveSpringBoneJoints(const SkeletonAssetData& Skeleton, SpringBoneSetDescription& SpringBones) {
    for (SpringBoneColliderDescription& Collider : SpringBones.Colliders) {
        Collider.JointIndex = ResolveJoint(Skeleton, Collider.JointName, Collider.JointIndex);
    }
    for (SpringBoneSpringDescription& Spring : SpringBones.Springs) {
        Spring.CenterJointIndex = ResolveJoint(Skeleton, Spring.CenterJointName, Spring.CenterJointIndex);
        for (SpringBoneJointDescription& Joint : Spring.Joints) {
            Joint.JointIndex = ResolveJoint(Skeleton, Joint.JointName, Joint.JointIndex);
        }
    }
}

}  // namespace

void HumanoidAvatarData::ResolveJointIndices(const SkeletonAssetData& Skeleton) {
    ResolveSpringBoneJoints(Skeleton, SpringBones);
    for (HumanoidBoneMapping& Bone : Bones) {
        // A name that the skeleton lacks keeps the index the file gave.
        const i32 Named = Bone.JointName.empty() ? -1 : Skeleton.FindJointIndexByName(Bone.JointName);
        Bone.JointIndex = IndexInside(Skeleton, Named >= 0 ? Named : Bone.JointIndex);
        if (Bone.JointIndex >= 0 && Bone.JointName.empty()) {
            Bone.JointName = Skeleton.Joints[static_cast<usize>(Bone.JointIndex)].Name;
        }
    }
    for (BoneSocketDescription& Socket : Sockets) {
        Socket.JointIndex = ResolveJoint(Skeleton, Socket.JointName, Socket.JointIndex);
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
    OutBindModelMatrices.clear();
    OutBindModelMatrices.reserve(Skeleton.Joints.size());
    for (const SkeletonJointDescription& Joint : Skeleton.Joints) {
        const core::Mat4 LocalMatrix = glm::translate(core::Mat4{1.0f}, Joint.BindTranslation) *
            glm::mat4_cast(Joint.BindRotation) * glm::scale(core::Mat4{1.0f}, Joint.BindScale);
        OutBindModelMatrices.push_back(
            Joint.ParentIndex >= 0 ? OutBindModelMatrices[static_cast<usize>(Joint.ParentIndex)] * LocalMatrix
                                   : LocalMatrix
        );
    }
}

void CalibrateHumanoidTPoseRotations(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar) {
    auto CalibrateLimbSegment = [&](HumanoidBoneId ParentBone,
                                    HumanoidBoneId ChildBone,
                                    const core::Vec3& IdealDirectionModel,
                                    core::Quat AccumulatedParentSwing) -> core::Quat {
        const i32 ParentJoint = InOutAvatar.FindJointIndex(ParentBone);
        const i32 ChildJoint = InOutAvatar.FindJointIndex(ChildBone);
        if (ParentJoint < 0 || ChildJoint < 0 || std::cmp_greater_equal(ParentJoint, BindModelMatrices.size()) ||
            std::cmp_greater_equal(ChildJoint, BindModelMatrices.size())) {
            return AccumulatedParentSwing;
        }
        HumanoidBoneMapping& Parent = InOutAvatar.Bones[static_cast<usize>(ParentBone)];
        const core::Vec3 ParentPosition{BindModelMatrices[static_cast<usize>(ParentJoint)][3]};
        const core::Vec3 ChildPosition{BindModelMatrices[static_cast<usize>(ChildJoint)][3]};
        const core::Vec3 RawSegment = ChildPosition - ParentPosition;
        const f32 SegmentLength = glm::length(RawSegment);
        if (SegmentLength <= 1e-4f) {
            Parent.TPoseModelRotation = glm::normalize(AccumulatedParentSwing * Parent.BindModelRotation);
            return AccumulatedParentSwing;
        }
        const core::Vec3 RotatedSegmentDirection =
            glm::normalize(AccumulatedParentSwing * (RawSegment / SegmentLength));
        const f32 CosAngle = glm::clamp(glm::dot(RotatedSegmentDirection, IdealDirectionModel), -1.0f, 1.0f);
        core::Quat TotalSwing = AccumulatedParentSwing;
        if (CosAngle < std::cos(glm::radians(4.0f))) {
            const core::Quat ExtraSwing = core::ShortestArcRotation(RotatedSegmentDirection, IdealDirectionModel);
            TotalSwing = glm::normalize(ExtraSwing * AccumulatedParentSwing);
        }
        Parent.TPoseModelRotation = glm::normalize(TotalSwing * Parent.BindModelRotation);
        return TotalSwing;
    };

    const auto ApplySwingIfMapped = [&](HumanoidBoneId Bone, const core::Quat& Swing) {
        HumanoidBoneMapping& Slot = InOutAvatar.Bones[static_cast<usize>(Bone)];
        if (Slot.IsMapped()) {
            Slot.TPoseModelRotation = glm::normalize(Swing * Slot.BindModelRotation);
        }
    };

    const core::Quat IdentityQ{1.0f, 0.0f, 0.0f, 0.0f};

    const auto CalibrateArm = [&](HumanoidBoneId UpperArm,
                                  HumanoidBoneId LowerArm,
                                  HumanoidBoneId Hand,
                                  HumanoidBoneId FirstFingerBone,
                                  HumanoidBoneId LastFingerBone,
                                  const core::Vec3& ArmAxis) {
        const core::Quat UpperSwing = CalibrateLimbSegment(UpperArm, LowerArm, ArmAxis, IdentityQ);
        const core::Quat LowerSwing = CalibrateLimbSegment(LowerArm, Hand, ArmAxis, UpperSwing);
        ApplySwingIfMapped(Hand, LowerSwing);
        for (auto Bone = static_cast<usize>(FirstFingerBone); Bone <= static_cast<usize>(LastFingerBone); ++Bone) {
            ApplySwingIfMapped(static_cast<HumanoidBoneId>(Bone), LowerSwing);
        }
    };
    CalibrateArm(
        HumanoidBoneId::LeftUpperArm,
        HumanoidBoneId::LeftLowerArm,
        HumanoidBoneId::LeftHand,
        HumanoidBoneId::LeftThumbMetacarpal,
        HumanoidBoneId::LeftLittleDistal,
        -core::Axis::Right
    );
    CalibrateArm(
        HumanoidBoneId::RightUpperArm,
        HumanoidBoneId::RightLowerArm,
        HumanoidBoneId::RightHand,
        HumanoidBoneId::RightThumbMetacarpal,
        HumanoidBoneId::RightLittleDistal,
        core::Axis::Right
    );

    const auto CalibrateLeg = [&](HumanoidBoneId UpperLeg, HumanoidBoneId LowerLeg, HumanoidBoneId Foot) {
        const core::Quat ThighSwing = CalibrateLimbSegment(UpperLeg, LowerLeg, -core::Axis::Up, IdentityQ);
        CalibrateLimbSegment(LowerLeg, Foot, -core::Axis::Up, ThighSwing);
    };
    CalibrateLeg(HumanoidBoneId::LeftUpperLeg, HumanoidBoneId::LeftLowerLeg, HumanoidBoneId::LeftFoot);
    CalibrateLeg(HumanoidBoneId::RightUpperLeg, HumanoidBoneId::RightLowerLeg, HumanoidBoneId::RightFoot);
}

void MeasureHumanoidHeights(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar) {
    const auto JointHeightM = [&](HumanoidBoneId Bone) -> std::optional<f32> {
        const i32 JointIndex = InOutAvatar.FindJointIndex(Bone);
        return JointIndex >= 0 ? std::optional(BindModelMatrices[static_cast<usize>(JointIndex)][3].y) : std::nullopt;
    };
    f32 GroundY = 0.0f;
    for (const HumanoidBoneId Foot :
         {HumanoidBoneId::LeftToes, HumanoidBoneId::RightToes, HumanoidBoneId::LeftFoot, HumanoidBoneId::RightFoot}) {
        GroundY = std::min(GroundY, JointHeightM(Foot).value_or(0.0f));
    }
    if (const std::optional<f32> HipsY = JointHeightM(HumanoidBoneId::Hips)) {
        InOutAvatar.ReferenceHipsHeightM = std::max(0.15f, *HipsY - GroundY);
    }
    if (const std::optional<f32> HeadY = JointHeightM(HumanoidBoneId::Head)) {
        constexpr f32 HeadJointToCrownM = 0.18f;
        InOutAvatar.TotalHeightM =
            std::max(InOutAvatar.ReferenceHipsHeightM + 0.3f, *HeadY + HeadJointToCrownM - GroundY);
    }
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
        core::Vec3{0.06f, 0.0f, -0.02f}
    );
    EnsureSocket(
        "LeftHandSocket",
        HumanoidBoneId::LeftHand,
        HumanoidBoneId::LeftLowerArm,
        core::Vec3{-0.06f, 0.0f, -0.02f}
    );
    EnsureSocket("BackSocket", HumanoidBoneId::Chest, HumanoidBoneId::Spine, core::Vec3{0.0f, 0.12f, 0.14f});
    EnsureSocket("HeadSocket", HumanoidBoneId::Head, HumanoidBoneId::Neck, core::Vec3{0.0f, 0.12f, 0.0f});
    EnsureSocket("PelvisSocket", HumanoidBoneId::Hips, HumanoidBoneId::Invalid, core::Vec3{0.0f, 0.0f, 0.0f});
}

}  // namespace plana::asset
