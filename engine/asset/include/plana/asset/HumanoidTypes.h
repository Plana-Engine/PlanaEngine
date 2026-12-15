#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {

// Standard 55-bone Humanoid specification aligned 1:1 with VRM 1.0 (VRMC_vrm).
// Coordinate convention: the engine axes (core::Axis: forward -Z, right +X, up +Y), feet at Y=0, T-Pose reference.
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

// Bone-attached SpringBone collider (VRM 1.0 `VRMC_springBone` semantics). Offset / Tail are expressed in
// the local space of the owning skeleton joint.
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
    // Model-space gravity direction (already turned into the cooked model frame, core::Axis).
    core::Vec3 GravityDirection{0.0f, -1.0f, 0.0f};
    f32 DragForce = 0.5f;
    // Largest swing (radians) of the tail away from its animated rest direction; 0 = unlimited. Set from
    // MMD joint rotation limits by the PMX converter (`extras.plana.maxAngle` on the VRMC_springBone joint).
    f32 MaxAngleRad = 0.0f;
    // The joint cannot swing (an MMD joint with no rotation range, `extras.plana.rigid`): it stays fixed to its
    // parent, so the previous swinging joint of the chain carries it and aims at the next swinging joint instead.
    bool Rigid = false;
    // Share of the way back to the animated pose the tail closes per 60 Hz step, in [0, 1] (KawaiiPhysics'
    // Stiffness, `extras.plana.posePull`); 0 = off. Unlike Stiffness (a fixed push along the rest direction), it
    // scales with how far the tail swung, so short and long bones settle alike.
    f32 PosePull = 0.0f;
    // Joints of the neighboring strands at the same height (MMD's sideways skirt joints, `extras.plana.sideJoints`):
    // the strands share their swing, so a leg lifts a panel of cloth instead of slipping between single strands.
    std::vector<std::string> SideJointNames;
};

// One linear chain of spring joints (root -> tip). Joint[i] swings toward Joint[i + 1]; the last joint
// is only a tail unless EndTailLocalOffset is non-zero (VRM 0.x leaf bones / non-skinned VRM 1.0 tail
// nodes), in which case it swings toward that virtual tail expressed in its own local space.
struct SpringBoneSpringDescription {
    std::string Name;
    std::vector<SpringBoneJointDescription> Joints;
    std::vector<u32> ColliderGroupIndices;
    std::string CenterJointName;
    i32 CenterJointIndex = -1;
    core::Vec3 EndTailLocalOffset{0.0f, 0.0f, 0.0f};
};

// Normalized VRM 1.0 `VRMC_springBone` / VRM 0.x `secondaryAnimation` secondary physics description.
struct SpringBoneSetDescription {
    std::vector<SpringBoneColliderDescription> Colliders;
    std::vector<SpringBoneColliderGroupDescription> ColliderGroups;
    std::vector<SpringBoneSpringDescription> Springs;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Springs.empty();
    }
    [[nodiscard]] u32 TotalJointCount() const noexcept;
};

struct HumanoidAvatarData {
    std::string LogicalPath;
    std::string SkeletonLogicalPath;
    f32 ReferenceHipsHeightM = 0.94f;
    f32 TotalHeightM = 1.72f;
    bool TurnedToEngineForward = false;
    std::array<HumanoidBoneMapping, HumanoidBoneCount> Bones{};
    std::vector<BoneSocketDescription> Sockets;
    std::vector<ExpressionBindingDescription> Expressions;
    SpringBoneSetDescription SpringBones;

    [[nodiscard]] u32 MappedBoneCount() const noexcept;
    [[nodiscard]] bool HasRequiredHumanoidBones() const noexcept;
    [[nodiscard]] i32 FindJointIndex(HumanoidBoneId Bone) const noexcept;
    [[nodiscard]] HumanoidBoneId FindBoneByJointIndex(u32 JointIndex) const noexcept;
    [[nodiscard]] const BoneSocketDescription* FindSocket(std::string_view SocketName) const noexcept;
    [[nodiscard]] const ExpressionBindingDescription* FindExpressionPreset(ExpressionPresetId Preset) const noexcept;

    void ResolveJointIndices(const SkeletonAssetData& Skeleton);
};

using HumanoidAvatarPtr = std::shared_ptr<const HumanoidAvatarData>;

[[nodiscard]] const char* HumanoidBoneIdToVrmName(HumanoidBoneId Bone) noexcept;
[[nodiscard]] const char* HumanoidBoneIdToPascalName(HumanoidBoneId Bone) noexcept;
[[nodiscard]] HumanoidBoneId ParseHumanoidBoneId(std::string_view Name) noexcept;
[[nodiscard]] HumanoidBoneId ParseVrm0HumanoidBoneId(std::string_view Name) noexcept;
[[nodiscard]] bool IsUpperBodyHumanoidBone(HumanoidBoneId Bone) noexcept;

[[nodiscard]] const char* ExpressionPresetIdToString(ExpressionPresetId Preset) noexcept;
[[nodiscard]] ExpressionPresetId ParseExpressionPresetId(std::string_view Name) noexcept;

// Computes bind-pose model-space matrices for all joints in a skeleton.
void ComputeSkeletonBindModelMatrices(const SkeletonAssetData& Skeleton, std::vector<core::Mat4>& OutBindModelMatrices);

// Calibrates A-pose limb chains (including hands, all 30 finger bones, feet, and toes) to
// canonical T-pose model-space reference rotations.
void CalibrateHumanoidTPoseRotations(std::span<const core::Mat4> BindModelMatrices, HumanoidAvatarData& InOutAvatar);

// Populates the 5 standard humanoid sockets (RightHandSocket, LeftHandSocket, BackSocket,
// HeadSocket, PelvisSocket) for any mapped bones not already present in Avatar.Sockets.
void PopulateDefaultHumanoidSockets(HumanoidAvatarData& Avatar);

// Maps a skeleton's joints to humanoid bones by name: the cooker's first guess before calibration and overrides, and
// the runtime's fallback for a skeleton without a cooked .avatar.json.
[[nodiscard]] HumanoidAvatarData BuildHeuristicAvatarFromSkeleton(const SkeletonAssetData& Skeleton);

[[nodiscard]] std::string HumanoidAvatarToJsonText(const HumanoidAvatarData& Avatar);
// InvalidData names the entry ("avatar.sockets[2].name: is required") when the file is not a valid avatar.
[[nodiscard]] core::Result<HumanoidAvatarData> HumanoidAvatarFromJsonText(
    std::string_view JsonText,
    const SkeletonAssetData* OptionalSkeleton = nullptr
);

}  // namespace plana::asset
