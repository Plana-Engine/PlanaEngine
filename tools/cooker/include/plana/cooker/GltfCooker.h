#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

struct RawSubmeshInput {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    u32 MaterialSlot = 0;
    // The source file has no tangents: CookMeshData makes them.
    bool NeedsTangents = false;
};

struct RawMeshCookInput {
    std::vector<asset::PbrStaticVertex> Vertices;
    std::vector<asset::ExtraMeshVertex> ExtraVertices;
    std::vector<asset::SkinnedVertexBinary> SkinVertices;
    std::vector<std::string> MorphTargetNames;
    std::vector<f32> DefaultMorphWeights;
    std::vector<asset::MorphDeltaVertexBinary> MorphDeltas;
    u32 VertexFlags = asset::MeshVertexFlags::None;
    std::vector<u32> Indices;
    std::vector<RawSubmeshInput> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
    asset::MeshEmissionBinary Emission{};
};

struct CookedMesh {
    core::Uuid ContentHash{};
    asset::MeshHeaderBinaryDescription Header{};
    std::vector<asset::SubmeshBinaryDescription> Submeshes;
    std::vector<u8> ContainerBytes;
};

struct CookedMaterial {
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
};

struct CookedSkeleton {
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
};

struct CookedAnimation {
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
};

struct GltfCookOptions {
    bool GenerateLods = true;
    bool GenerateMipmaps = true;
    bool ForceRecook = false;
    bool CompressTextures = false;
    std::string LogicalPrefix;
};

struct CookedArtifactRecord {
    std::string LogicalKey;
    std::string CookedRelativePath;
    core::Uuid ContentHash{};
    asset::AssetKind Kind = asset::AssetKind::Unknown;
    bool SkippedUpToDate = false;
};

struct HumanoidCookSummary {
    std::string Model;
    u32 MappedBones = 0;
    std::vector<std::string> MissingRequiredBones;
};

struct GltfCookSummary {
    u32 MeshesCooked = 0;
    u32 TexturesCooked = 0;
    u32 MaterialsCooked = 0;
    u32 SkeletonsCooked = 0;
    u32 AnimationsCooked = 0;
    u32 SkippedUpToDateCount = 0;
    std::vector<CookedArtifactRecord> Artifacts;
    asset::CookedModelEntry Model{};
    std::optional<HumanoidCookSummary> Humanoid;
    std::string ManifestPath;
    // The files read besides the model itself.
    std::vector<std::string> CompanionFiles;
};

[[nodiscard]] core::Result<CookedMesh> CookMeshData(
    const RawMeshCookInput& Input,
    const core::Uuid& SourceHash,
    bool GenerateLods = true
);

[[nodiscard]] core::Result<CookedMaterial> CookMaterialData(
    const asset::MaterialAssetData& Material,
    const core::Uuid& SourceHash
);

[[nodiscard]] core::Result<CookedSkeleton> CookSkeletonData(
    const asset::SkeletonAssetData& Skeleton,
    const core::Uuid& SourceHash
);

[[nodiscard]] core::Result<CookedAnimation> CookAnimationData(
    const asset::AnimationAssetData& Animation,
    const core::Uuid& SourceHash
);

// Infers the Toon character part role from a VRM / glTF material name (VRoid `_SKIN` / `_HAIR` /
// `_EYE` / `_FACE` / `_CLOTH` suffix convention plus generic lower-case keywords).
[[nodiscard]] asset::MaterialPartRole InferMaterialPartRole(std::string_view MaterialName);

void ComputeSmoothedOutlineNormals(RawMeshCookInput& MeshIn);

[[nodiscard]] u32 EncodeOctahedralNormal(const core::Vec3& Normal) noexcept;
[[nodiscard]] core::Vec3 DecodeOctahedralNormal(u32 Packed) noexcept;

[[nodiscard]] core::Result<GltfCookSummary> CookGltfFile(
    std::string_view InputGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const GltfCookOptions& Options = {}
);

}  // namespace plana::cooker
