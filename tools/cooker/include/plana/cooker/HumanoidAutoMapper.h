#pragma once

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct VrmMaterialHint {
    bool IsMToon = false;
    bool OverrideAlphaMode = false;
    asset::MaterialAlphaMode AlphaMode = asset::MaterialAlphaMode::Opaque;
    f32 AlphaCutoff = 0.5f;
    bool OverrideDoubleSided = false;
    bool DoubleSided = false;
    f32 ShadingShift = 0.0f;
    f32 ShadingToony = 0.0f;
    f32 ShadeLuminance = 0.0f;
    bool HasShadeColor = false;
    std::array<f32, 3> ShadeColor{1.0f, 1.0f, 1.0f};
    i32 ShadeMultiplyTextureIndex = -1;
};

struct VrmRawMorphBind {
    i32 NodeIndex = -1;
    i32 MeshIndex = -1;
    i32 MorphTargetIndex = -1;
    f32 WeightScale = 1.0f;
};

struct VrmRawExpressionHint {
    asset::ExpressionPresetId Preset = asset::ExpressionPresetId::Invalid;
    std::string CustomName;
    bool IsBinary = false;
    std::vector<VrmRawMorphBind> MorphBinds;
};

struct VrmExtractedMetadata {
    bool IsVrm0 = false;
    bool IsVrm1 = false;
    std::array<i32, asset::HumanoidBoneCount> ExplicitBoneNodeIndices{};
    std::vector<VrmMaterialHint> MaterialHints;
    std::vector<std::vector<std::string>> MeshMorphTargetNames;
    std::vector<std::vector<f32>> MeshDefaultMorphWeights;
    std::vector<VrmRawExpressionHint> Expressions;

    VrmExtractedMetadata() {
        ExplicitBoneNodeIndices.fill(-1);
    }
};

// A mesh without triangles has no path.
struct CookedGltfMesh {
    std::string LogicalPath;
    std::vector<std::string> MorphNames;
};

// The model's own joint for a standard bone; an empty JointName leaves the bone out.
struct HumanoidBoneOverride {
    asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Invalid;
    std::string JointName;
};

[[nodiscard]] core::Result<core::Json> ExtractRawGltfJsonFromFile(const std::filesystem::path& FilePath);

// Reads morph target names and default weights from glTF meshes[], MToon hints from materials[], and the humanoid
// bones and expressions of VRM 1.0 (`extensions.VRMC_vrm`) or VRM 0.x (`extensions.VRM`). A wrong type in the parts
// read fails with an error naming the JSON path.
[[nodiscard]] core::Result<VrmExtractedMetadata> ExtractVrmAndMorphMetadata(const core::Json& RawGltfJson);

// Detects whether a humanoid skeleton's global bind positions face -Z (e.g. VRM 0.x or -Z Mixamo
// exports where LeftArm/LeftLeg lie on -X instead of +X). Such a model already faces the engine's forward; every
// other glTF model faces +Z and the cooker turns it (conventions::TurnToEngineForward).
[[nodiscard]] bool HumanoidFacesNegativeZ(
    const VrmExtractedMetadata& VrmMeta,
    std::span<const HumanoidBoneOverride> BoneOverrides,
    std::span<const std::string> NodeNames,
    std::span<const core::Mat4> NodeGlobalBindMatrices
);

// Bones come from BoneOverrides, else the VRM humanoid, else joint names. Fails when an override names no joint.
[[nodiscard]] core::Result<asset::HumanoidAvatarData> BuildCookedHumanoidAvatar(
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const VrmExtractedMetadata& VrmMeta,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    std::span<const CookedGltfMesh> Meshes,
    std::span<const i32> NodeToMeshIndex,
    bool TurnedToEngineForward,
    std::span<const HumanoidBoneOverride> BoneOverrides
);

}  // namespace plana::cooker
