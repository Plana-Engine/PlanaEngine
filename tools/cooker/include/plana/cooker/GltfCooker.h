#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

struct RawSubmeshInput {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    u32 MaterialSlot = 0;
};

struct RawMeshCookInput {
    std::vector<asset::PbrStaticVertex> Vertices;
    std::vector<asset::ExtraMeshVertex> ExtraVertices;
    std::vector<asset::SkinnedVertexBinary> SkinVertices;
    std::vector<std::string> MorphTargetNames;
    std::vector<f32> DefaultMorphWeights;
    // Target-major layout: MorphDeltas[TargetIndex * Vertices.size() + VertexIndex].
    std::vector<asset::MorphDeltaVertexBinary> MorphDeltas;
    u32 VertexFlags = asset::MeshVertexFlags::None;
    std::vector<u32> Indices;
    std::vector<RawSubmeshInput> Submeshes;
    std::vector<std::string> MaterialSlotPaths;
};

struct MeshCookResult {
    bool Success = false;
    core::Uuid ContentHash{};
    asset::MeshHeaderBinaryDescription Header{};
    std::vector<asset::SubmeshBinaryDescription> Submeshes;
    std::vector<u8> ContainerBytes;
    std::string ErrorMessage;
};

struct MaterialCookResult {
    bool Success = false;
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
    std::string ErrorMessage;
};

struct SkeletonCookResult {
    bool Success = false;
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
    std::string ErrorMessage;
};

struct AnimationCookResult {
    bool Success = false;
    core::Uuid ContentHash{};
    std::vector<u8> ContainerBytes;
    std::string ErrorMessage;
};

struct GltfCookOptions {
    bool GenerateLods = true;
    bool GenerateMipmaps = true;
    bool ForceRecook = false;
    // Key prefix of the model's assets ("engine://models/<name>"); empty: "engine://models/<file stem>".
    std::string LogicalPrefix;
};

struct CookedArtifactRecord {
    std::string LogicalKey;
    std::string CookedRelativePath;
    core::Uuid ContentHash{};
    asset::AssetKind Kind = asset::AssetKind::Unknown;
    bool SkippedUpToDate = false;
};

struct GltfCookSummary {
    bool Success = false;
    u32 MeshesCooked = 0;
    u32 TexturesCooked = 0;
    u32 MaterialsCooked = 0;
    u32 SkeletonsCooked = 0;
    u32 AnimationsCooked = 0;
    u32 SkippedUpToDateCount = 0;
    std::vector<CookedArtifactRecord> Artifacts;
    asset::CookedModelEntry ModelPrefab{};
    std::string ManifestPath;
    std::string ErrorMessage;
};

// Runs meshoptimizer vertex deduplication, cache/overdraw/fetch optimization, optional LOD1..LOD3
// simplification, bounding sphere/AABB calculation, and serializes a Mesh .passet container.
[[nodiscard]] MeshCookResult CookMeshData(
    const RawMeshCookInput& Input,
    const core::Uuid& SourceHash,
    bool GenerateLods = true
);

[[nodiscard]] MaterialCookResult CookMaterialData(
    const asset::MaterialAssetData& Material,
    const core::Uuid& SourceHash
);

[[nodiscard]] SkeletonCookResult CookSkeletonData(
    const asset::SkeletonAssetData& Skeleton,
    const core::Uuid& SourceHash
);

[[nodiscard]] AnimationCookResult CookAnimationData(
    const asset::AnimationAssetData& Animation,
    const core::Uuid& SourceHash
);

// Infers the Toon character part role from a VRM / glTF material name (VRoid `_SKIN` / `_HAIR` /
// `_EYE` / `_FACE` / `_CLOTH` suffix convention plus generic lower-case keywords).
[[nodiscard]] asset::MaterialPartRole InferMaterialPartRole(std::string_view MaterialName);

// Computes position-welded, angle-weighted smoothed normals for inverted-hull outlines and stores
// them octahedral-encoded in ExtraMeshVertex::CustomFlags (sets HasExtraStream | HasOutlineNormal).
void ComputeSmoothedOutlineNormals(RawMeshCookInput& MeshIn);

[[nodiscard]] u32 EncodeOctahedralNormal(const core::Vec3& Normal) noexcept;
[[nodiscard]] core::Vec3 DecodeOctahedralNormal(u32 Packed) noexcept;

// Cooks a glTF 2.0 (.gltf or .glb) file into Content-Addressed .passet containers inside
// OutputCookedDirectory and merges/writes deterministic asset_manifest.json.
[[nodiscard]] GltfCookSummary CookGltfFile(
    std::string_view InputGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const GltfCookOptions& Options = {}
);

}  // namespace plana::cooker
