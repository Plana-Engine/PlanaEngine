#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct VrmRawSpringCollider {
    i32 NodeIndex = -1;
    asset::SpringBoneColliderShape Shape = asset::SpringBoneColliderShape::Sphere;
    core::Vec3 Offset{0.0f, 0.0f, 0.0f};
    core::Vec3 Tail{0.0f, 0.0f, 0.0f};
    f32 Radius = 0.0f;
};

struct VrmRawSpringColliderGroup {
    std::string Name;
    std::vector<u32> ColliderIndices;
};

struct VrmRawSpringJoint {
    i32 NodeIndex = -1;
    f32 HitRadius = 0.0f;
    f32 Stiffness = 1.0f;
    f32 GravityPower = 0.0f;
    core::Vec3 GravityDirection{0.0f, -1.0f, 0.0f};
    f32 DragForce = 0.5f;
    // Plana extension (`extras.plana.maxAngle`, radians, VRM 1.0 joints only); 0 = unlimited.
    f32 MaxAngleRad = 0.0f;
    // Plana extension (`extras.plana.rigid`, VRM 1.0 joints only): the joint cannot swing (see
    // SpringBoneJointDescription).
    bool Rigid = false;
    // Plana extension (`extras.plana.posePull`, VRM 1.0 joints only): see SpringBoneJointDescription::PosePull.
    f32 PosePull = 0.0f;
    // Plana extension (`extras.plana.sideJoints`, glTF nodes, VRM 1.0 joints only): see SpringBoneJointDescription.
    std::vector<i32> SideNodeIndices;
    // glTF node local translation (used when a VRM 1.0 tail node is not part of the cooked skeleton).
    core::Vec3 NodeLocalTranslation{0.0f, 0.0f, 0.0f};
};

struct VrmRawSpring {
    std::string Name;
    // VRM 1.0: explicit root -> tip joint chain. VRM 0.x: chain root bones sharing one parameter set
    // (ExpandDescendants == true) whose descendant hierarchies become individual chains when cooked.
    std::vector<VrmRawSpringJoint> Joints;
    std::vector<u32> ColliderGroupIndices;
    i32 CenterNodeIndex = -1;
    bool ExpandDescendants = false;
};

// Raw (glTF node-index based) SpringBone description shared by VRM 1.0 and VRM 0.x sources.
struct VrmRawSpringBoneData {
    bool FromVrm0 = false;
    std::vector<VrmRawSpringCollider> Colliders;
    std::vector<VrmRawSpringColliderGroup> ColliderGroups;
    std::vector<VrmRawSpring> Springs;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Springs.empty();
    }
};

// Extracts VRM 1.0 `extensions.VRMC_springBone` or (fallback) VRM 0.x `extensions.VRM.secondaryAnimation`.
// VRM 0.x Unity left-handed values (collider offsets, gravity directions) are converted to glTF
// right-handed conventions here so both sources share VRM 1.0 semantics afterwards.
// A glTF without either extension gives empty data. A wrong type in the parts read fails with OutError naming the
// JSON path; Out is then left empty.
[[nodiscard]] bool ExtractVrmSpringBones(
    const nlohmann::json& RawGltfJson,
    VrmRawSpringBoneData& Out,
    std::string& OutError
);

// Resolves raw node indices against the cooked unified skeleton and produces the normalized
// `.avatar.json` SpringBone description (joints referenced by skeleton joint name). When the cooker turns the model
// to face the engine's forward (TurnedToEngineForward, 180 degrees around +Y), model-space gravity directions turn
// with it; joint-local collider offsets are invariant under that turn.
[[nodiscard]] asset::SpringBoneSetDescription BuildCookedSpringBones(
    const VrmRawSpringBoneData& Raw,
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    bool TurnedToEngineForward
);

}  // namespace plana::cooker
