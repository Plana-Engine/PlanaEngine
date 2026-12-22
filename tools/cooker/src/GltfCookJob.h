#pragma once

// The state of one CookGltfFile call, shared by its stage files: GltfCooker.cpp runs the stages and writes the
// model entry and manifest, GltfSkinCooker.cpp reads the node hierarchy and cooks the skeleton and avatar,
// GltfMaterialCooker.cpp the materials and textures, GltfMeshCooker.cpp the meshes, GltfAnimationCooker.cpp the
// animation clips. MeshCooker.cpp holds CookMeshData, which the mesh stage calls.

#include "plana/cooker/CookSidecar.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"

// fastgltf/glm_element_traits.hpp needs glm declared first (plana/core/Math.h).
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wall"
#pragma clang diagnostic ignored "-Wextra"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#include <fastgltf/core.hpp>
#include <fastgltf/glm_element_traits.hpp>
#include <fastgltf/tools.hpp>
#include <fastgltf/types.hpp>

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <array>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace plana::cooker {

// Splits an affine matrix into translation, rotation and (possibly mirrored on X) scale.
void DecomposeTrs(const core::Mat4& Matrix, core::Vec3& OutT, core::Quat& OutR, core::Vec3& OutS);

// Morph deltas of one triangle primitive, target-major, before they are packed per mesh.
struct PendingPrimitiveMorph {
    usize VertexCount = 0;
    std::vector<asset::MorphDeltaVertexBinary> TargetMajorDeltas;
};

// One CookGltfFile call. The stages run in Run() order and share the state below; a stage's failure stops the cook.
// CookSingleTextureSlot and CookSidecarTexture return false to leave an optional texture out (with a warning).
class GltfCookJob {
public:
    GltfCookJob(
        const fastgltf::Asset& InGltf,
        core::Json InRawGltfJson,
        std::filesystem::path InGltfPath,
        std::filesystem::path InBaseDirectory,
        std::filesystem::path InOutputDirectory,
        const GltfCookOptions& InOptions,
        GltfCookSummary& OutSummary
    );

    [[nodiscard]] core::Result<void> Run();

private:
    // Node hierarchy, bind matrices and the unified character skeleton: multi-skin models (e.g. VRoid / VRM 1.0 /
    // Mixamo) remap into one skeleton, and +Z facing models (glTF, VRM 1.0) turn to the engine's -Z forward.
    [[nodiscard]] core::Result<void> AnalyzeNodesAndSkins();
    [[nodiscard]] core::Result<void> SaveCookedContainer(
        const std::string& LogicalKey,
        asset::AssetKind Kind,
        const core::Uuid& ContentHash,
        std::span<const u8> ContainerBytes
    );
    // Decodes a glTF texture's image on first use and caches the RGBA8 pixels.
    const DecodedImageRgba* TryGetDecodedGltfTextureImage(usize GltfTextureIndex);
    [[nodiscard]] bool CookSingleTextureSlot(
        usize GltfTextureIndex,
        TextureSemantic Semantic,
        std::string_view RoleSuffix,
        std::string& OutLogicalPath,
        core::Uuid& OutHash
    );
    // Optional `<model>.cook.json` sidecar: per-material Toon role / texture overrides (FaceSdf, Ramp, MatCap)
    // and outline options that plain glTF / VRM cannot express.
    [[nodiscard]] core::Result<void> LoadCookSidecar();
    [[nodiscard]] bool CookSidecarTexture(
        const std::string& RelativeFile,
        TextureSemantic Semantic,
        bool AllowMipmaps,
        std::string& OutLogicalPath,
        std::array<u64, 2>& OutHash
    );
    // A rule applies to materials whose name contains "match" (case-insensitive, "*" = all) or equals "name"
    // exactly (case-insensitive; what material_inspect reports as source_name). Look fields use the shared
    // asset::ApplyMaterialRuleFields vocabulary; texture keys are cooked here.
    void ApplySidecarMaterialOverrides(std::string_view MaterialName, asset::MaterialAssetData& MaterialData);

    // Step 1: every glTF material (+ a default material when there are none).
    [[nodiscard]] core::Result<void> CookMaterials();
    [[nodiscard]] core::Result<void> CookMaterial(usize MaterialIndex);
    [[nodiscard]] core::Result<std::string> EnsureDefaultMaterialPath();

    // Step 2: every glTF mesh (keeping optional COLOR_0, TEXCOORD_1, JOINTS_0/WEIGHTS_0 and morph targets).
    [[nodiscard]] core::Result<void> CookMeshes();
    [[nodiscard]] core::Result<void> CookMesh(usize MeshIndex);
    // Appends one triangle primitive to MeshIn (other primitive types are skipped).
    [[nodiscard]] core::Result<void> AppendPrimitive(
        const fastgltf::Primitive& Primitive,
        bool UseExtraStream,
        bool AnyHasSkin,
        usize MaxMorphTargets,
        i32 EffectiveSkinIndex,
        RawMeshCookInput& MeshIn,
        std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,
        bool& MeshUsesToonMaterial
    );
    void ReadPrimitiveAttributes(
        const fastgltf::Primitive& Primitive,
        const fastgltf::Accessor& PositionAccessor,
        bool UseExtraStream,
        std::vector<asset::PbrStaticVertex>& PrimitiveVertices,
        std::vector<asset::ExtraMeshVertex>& PrimitiveExtra,
        bool& HasNormals,
        bool& HasTangents
    ) const;
    void ReadPrimitiveSkin(
        const fastgltf::Primitive& Primitive,
        const fastgltf::Accessor& PositionAccessor,
        i32 EffectiveSkinIndex,
        std::vector<asset::SkinnedVertexBinary>& PrimitiveSkin
    ) const;
    void ReadPrimitiveMorphs(
        const fastgltf::Primitive& Primitive,
        const fastgltf::Accessor& PositionAccessor,
        usize MaxMorphTargets,
        std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks
    ) const;

    // Step 3: unified character skeleton, humanoid avatar (.avatar.json) and animations.
    [[nodiscard]] core::Result<void> CookSkeletonAndAvatar();
    [[nodiscard]] core::Result<void> CookAnimations();
    [[nodiscard]] core::Result<void> CookAnimation(
        usize AnimationIndex,
        std::unordered_map<std::string, u32>& UsedClipIds
    );
    void AppendAnimationChannel(
        const fastgltf::Animation& SourceAnimation,
        const fastgltf::AnimationChannel& SourceChannel,
        asset::AnimationAssetData& AnimationData
    );
    // Morph target weights channel (AnimationPath::Weights).
    void AppendMorphWeightChannel(
        usize TargetNode,
        const fastgltf::AnimationSampler& SourceSampler,
        const fastgltf::Accessor& TimeAccessor,
        const fastgltf::Accessor& OutAccessor,
        bool IsCubic,
        asset::AnimationAssetData& AnimationData
    );

    // Step 4: scene hierarchy -> CookedModelEntry prefab metadata (with cycle guard), then the manifest.
    void BuildModelPrefab();
    [[nodiscard]] core::Result<void> WriteModelEntryAndManifest();

    const fastgltf::Asset& Gltf;
    const core::Json RawGltfJson;
    const VrmExtractedMetadata VrmMeta;
    const std::filesystem::path GltfPath;
    const std::filesystem::path BaseDirectory;
    const std::filesystem::path OutputDirectory;
    const GltfCookOptions& Options;
    GltfCookSummary& Summary;
    const std::string Stem;
    const std::string Prefix;

    std::vector<i32> NodeParentIndices;
    std::vector<std::string> NodeNames;
    std::vector<core::Mat4> NodeLocalBindMatrices;
    std::vector<i32> NodeToMeshIndex;
    std::vector<i32> MeshToSkinIndex;
    std::vector<core::Mat4> NodeGlobalBindMatrices;
    bool TurnedToEngineForward = false;
    core::Mat4 CoordinateFix{1.0f};
    std::vector<usize> UnifiedJointNodes;
    std::unordered_map<usize, u32> UnifiedNodeToJointIndex;
    std::unordered_map<usize, core::Mat4> NodeRawInverseBind;
    std::vector<std::vector<u16>> SkinJointRemap;

    // This model's own manifest entries. The manifest is read only when they are written into it, so that what another
    // cook wrote meanwhile stays.
    std::filesystem::path ManifestFile;
    core::Json CookedEntries{{"assets", core::Json::MakeObject()}, {"models", core::Json::MakeObject()}};

    std::unordered_map<usize, DecodedImageRgba> DecodedImages;
    std::map<std::pair<usize, u8>, std::pair<std::string, core::Uuid>> CookedTextureCache;
    CookSidecar Sidecar;
    std::map<std::pair<std::string, u8>, std::pair<std::string, core::Uuid>> CookedSidecarTextureCache;

    std::vector<std::string> MaterialResultPaths;
    std::vector<bool> MaterialResultIsToon;
    std::string DefaultMaterialPath;

    std::vector<std::string> CookedMeshPaths;
    std::vector<std::vector<std::string>> CookedMeshMorphNames;

    std::vector<std::string> CookedSkinPaths;
    std::unordered_map<usize, core::Mat4> RootJointAncestorPrefix;
    asset::HumanoidAvatarData CookedAvatar{};
    bool HasCookedAvatar = false;
};

}  // namespace plana::cooker
