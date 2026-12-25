#pragma once

#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {

enum class HumanoidBoneId : u8 {
    Hips = 0,
    Spine = 1,
    Chest = 2,
    UpperChest = 3,
    Neck = 4,
    Head = 5,
    LeftEye = 6,
    RightEye = 7,
    Jaw = 8,

    LeftUpperLeg = 9,
    LeftLowerLeg = 10,
    LeftFoot = 11,
    LeftToes = 12,

    RightUpperLeg = 13,
    RightLowerLeg = 14,
    RightFoot = 15,
    RightToes = 16,

    LeftShoulder = 17,
    LeftUpperArm = 18,
    LeftLowerArm = 19,
    LeftHand = 20,

    RightShoulder = 21,
    RightUpperArm = 22,
    RightLowerArm = 23,
    RightHand = 24,

    LeftThumbMetacarpal = 25,
    LeftThumbProximal = 26,
    LeftThumbDistal = 27,
    LeftIndexProximal = 28,
    LeftIndexIntermediate = 29,
    LeftIndexDistal = 30,
    LeftMiddleProximal = 31,
    LeftMiddleIntermediate = 32,
    LeftMiddleDistal = 33,
    LeftRingProximal = 34,
    LeftRingIntermediate = 35,
    LeftRingDistal = 36,
    LeftLittleProximal = 37,
    LeftLittleIntermediate = 38,
    LeftLittleDistal = 39,

    RightThumbMetacarpal = 40,
    RightThumbProximal = 41,
    RightThumbDistal = 42,
    RightIndexProximal = 43,
    RightIndexIntermediate = 44,
    RightIndexDistal = 45,
    RightMiddleProximal = 46,
    RightMiddleIntermediate = 47,
    RightMiddleDistal = 48,
    RightRingProximal = 49,
    RightRingIntermediate = 50,
    RightRingDistal = 51,
    RightLittleProximal = 52,
    RightLittleIntermediate = 53,
    RightLittleDistal = 54,

    Count = 55,
    Invalid = 0xFF,
};

inline constexpr usize HumanoidBoneCount = static_cast<usize>(HumanoidBoneId::Count);

enum class ExpressionPresetId : u8 {
    Neutral = 0,
    Happy = 1,
    Angry = 2,
    Sad = 3,
    Relaxed = 4,
    Surprised = 5,
    Blink = 6,
    BlinkLeft = 7,
    BlinkRight = 8,
    Aa = 9,
    Ih = 10,
    Ou = 11,
    Ee = 12,
    Oh = 13,
    LookUp = 14,
    LookDown = 15,
    LookLeft = 16,
    LookRight = 17,
    Count = 18,
    Invalid = 0xFF,
};

inline constexpr usize ExpressionPresetCount = static_cast<usize>(ExpressionPresetId::Count);

struct MorphTargetBindDescription {
    std::string MeshLogicalPath;
    std::string MorphTargetName;
    i32 MorphTargetIndex = -1;
    f32 WeightScale = 1.0f;
};

struct ExpressionBindingDescription {
    ExpressionPresetId Preset = ExpressionPresetId::Invalid;
    std::string CustomName;
    bool IsBinary = false;
    std::vector<MorphTargetBindDescription> MorphBinds;
};

struct BoneSocketDescription {
    std::string Name;
    HumanoidBoneId ParentBone = HumanoidBoneId::Invalid;
    std::string JointName;
    i32 JointIndex = -1;
    core::Vec3 LocalOffset{0.0f, 0.0f, 0.0f};
    core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 LocalScale{1.0f, 1.0f, 1.0f};
};

struct HumanoidBoneMapping {
    i32 JointIndex = -1;
    std::string JointName;
    core::Quat BindModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat TPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] constexpr bool IsMapped() const noexcept {
        return JointIndex >= 0;
    }
};

enum class SpringBoneColliderShape : u8 {
    Sphere = 0,
    Capsule = 1,
};

struct SpringBoneColliderDescription {
    std::string JointName;
    i32 JointIndex = -1;
    SpringBoneColliderShape Shape = SpringBoneColliderShape::Sphere;
    core::Vec3 Offset{0.0f, 0.0f, 0.0f};
    core::Vec3 Tail{0.0f, 0.0f, 0.0f};
    f32 Radius = 0.0f;
};

struct SpringBoneColliderGroupDescription {
    std::string Name;
    std::vector<u32> ColliderIndices;
};

struct SpringBoneJointDescription {
    std::string JointName;
    i32 JointIndex = -1;
    f32 HitRadius = 0.0f;
    f32 Stiffness = 1.0f;
    f32 GravityPower = 0.0f;
    core::Vec3 GravityDirection = -core::Axis::Up;
    f32 DragForce = 0.5f;
    f32 MaxAngleRad = 0.0f;
    bool TurnsWithParent = false;
    f32 PullTowardPose = 0.0f;
    std::vector<std::string> SideJointNames;
};

struct SpringBoneSpringDescription {
    std::string Name;
    std::vector<SpringBoneJointDescription> Joints;
    std::vector<u32> ColliderGroupIndices;
    std::string CenterJointName;
    i32 CenterJointIndex = -1;
    core::Vec3 EndTailLocalOffset{0.0f, 0.0f, 0.0f};
};

struct SpringBoneSetDescription {
    std::vector<SpringBoneColliderDescription> Colliders;
    std::vector<SpringBoneColliderGroupDescription> ColliderGroups;
    std::vector<SpringBoneSpringDescription> Springs;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Springs.empty();
    }
    [[nodiscard]] u32 TotalJointCount() const noexcept;
};

// A capsule on a bone, in the space of the bone's joint, that stands for the body and its clothes around it. It may be
// thicker at one end, like a skirt.
struct BodyShapeDescription {
    HumanoidBoneId Bone = HumanoidBoneId::Invalid;
    core::Vec3 StartM{0.0f, 0.0f, 0.0f};
    core::Vec3 EndM{0.0f, 0.0f, 0.0f};
    f32 StartRadiusM = 0.0f;
    f32 EndRadiusM = 0.0f;
    // The ends bulge only a little, so that a wide skirt does not reach far past its hem.
    bool FlatEnds = false;
};

struct HumanoidAvatarData {
    std::string LogicalPath;
    std::string SkeletonLogicalPath;
    f32 ReferenceHipsHeightM = 0.94f;
    f32 TotalHeightM = 1.72f;
    bool TurnedToEngineForward = false;
    // How far retargeted motion holds the arms away from the body, for hips or clothes wider than the clip's body.
    f32 ArmSpreadDeg = 0.0f;
    std::array<HumanoidBoneMapping, HumanoidBoneCount> Bones{};
    std::vector<BoneSocketDescription> Sockets;
    std::vector<ExpressionBindingDescription> Expressions;
    SpringBoneSetDescription SpringBones;
    std::vector<BodyShapeDescription> BodyShapes;

    [[nodiscard]] u32 MappedBoneCount() const noexcept;
    [[nodiscard]] bool HasRequiredHumanoidBones() const noexcept;
    [[nodiscard]] std::vector<std::string> ListMissingRequiredBones() const;
    // Whether a bone names a joint that no skeleton has given an index yet.
    [[nodiscard]] bool HasUnresolvedJoint() const noexcept;
    [[nodiscard]] i32 FindJointIndex(HumanoidBoneId Bone) const noexcept;
    [[nodiscard]] HumanoidBoneId FindBoneByJointIndex(u32 JointIndex) const noexcept;
    [[nodiscard]] const BoneSocketDescription* FindSocket(std::string_view SocketName) const noexcept;
    [[nodiscard]] const ExpressionBindingDescription* FindExpressionPreset(ExpressionPresetId Preset) const noexcept;

    void ResolveJointIndices(const SkeletonAssetData& Skeleton);
};

using HumanoidAvatarPtr = std::shared_ptr<const HumanoidAvatarData>;

[[nodiscard]] const char* HumanoidBoneIdToVrmName(HumanoidBoneId Bone) noexcept;
[[nodiscard]] HumanoidBoneId ParseHumanoidBoneId(std::string_view Name) noexcept;
[[nodiscard]] HumanoidBoneId ParseVrm0HumanoidBoneId(std::string_view Name) noexcept;
[[nodiscard]] bool IsUpperBodyHumanoidBone(HumanoidBoneId Bone) noexcept;

[[nodiscard]] std::string_view ExpressionPresetIdToString(ExpressionPresetId Preset) noexcept;
[[nodiscard]] ExpressionPresetId ParseExpressionPresetId(std::string_view Name) noexcept;

void ComputeSkeletonBindModelMatrices(const SkeletonAssetData& Skeleton, std::vector<core::Mat4>& OutBindModelMatrices);

void CalibrateHumanoidTPoseRotations(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar);

// The hips and total heights, from the lowest foot joint up. A missing bone leaves its height as it was.
void MeasureHumanoidHeights(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar);

void PopulateDefaultHumanoidSockets(HumanoidAvatarData& Avatar);

[[nodiscard]] HumanoidAvatarData BuildHeuristicAvatarFromSkeleton(const SkeletonAssetData& Skeleton);

[[nodiscard]] std::string HumanoidAvatarToJsonText(const HumanoidAvatarData& Avatar);
[[nodiscard]] core::Result<HumanoidAvatarData> HumanoidAvatarFromJsonText(
    std::string_view JsonText,
    const SkeletonAssetData* OptionalSkeleton = nullptr
);

}  // namespace plana::asset
