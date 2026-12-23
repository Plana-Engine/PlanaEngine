#pragma once

#include "SkeletonJointOrder.h"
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

void DecomposeTrs(const core::Mat4& Matrix, core::Vec3& OutT, core::Quat& OutR, core::Vec3& OutS);

struct MeshCookWork;

// The emission of a mesh added up over its area, triangle by triangle.
struct EmissionSum {
    core::Vec3 NitsM2{0.0f, 0.0f, 0.0f};
    f32 SquaredLuminanceM2 = 0.0f;
};

// One CookGltfFile call. The stages run in Run() order and share the state below; a stage's failure stops the cook.
// CookGltfTexture and CookSidecarTexture leave a texture that does not cook out: they warn and write no output.
struct AnimationChannelSource {
    usize TargetNode = 0;
    const fastgltf::Accessor& Times;
    const fastgltf::Accessor& Values;
    fastgltf::AnimationInterpolation Interpolation = fastgltf::AnimationInterpolation::Linear;

    [[nodiscard]] bool IsCubic() const {
        return Interpolation == fastgltf::AnimationInterpolation::CubicSpline;
    }
    // A cubic spline stores an in-tangent, the value and an out-tangent per key.
    [[nodiscard]] usize ValuesPerKey() const {
        return IsCubic() ? 3u : 1u;
    }
};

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
    [[nodiscard]] core::Result<void> ReadNodes();
    [[nodiscard]] core::Result<void> MergeSkinsIntoOneSkeleton();
    void ReadInverseBindMatrices(const fastgltf::Skin& Skin);
    [[nodiscard]] core::Result<void> SaveCookedContainer(
        const std::string& LogicalKey,
        asset::AssetKind Kind,
        const core::Uuid& ContentHash,
        std::span<const u8> ContainerBytes
    );
    const DecodedImageRgba* TryGetDecodedGltfTextureImage(usize GltfTextureIndex);
    [[nodiscard]] core::Result<core::Uuid> CookAndSaveTexture(
        const DecodedImageRgba& Image,
        TextureSemantic Semantic,
        const std::string& LogicalPath,
        bool GenerateMipmaps
    );
    [[nodiscard]] core::Result<core::Uuid> SaveCookedTexture(
        const std::string& LogicalPath,
        const core::Result<CookedTexture>& Cooked
    );
    void CookGltfTexture(
        usize GltfTextureIndex,
        TextureSemantic Semantic,
        std::string_view RoleSuffix,
        std::string& OutLogicalPath,
        std::array<u64, 2>& OutHash
    );
    // Optional `<model>.cook.json` sidecar. The skeleton stages read its humanoid bones, so it loads first.
    [[nodiscard]] core::Result<void> LoadCookSidecar();
    void CookSidecarTexture(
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

    [[nodiscard]] core::Result<void> CookMaterials();
    [[nodiscard]] core::Result<void> CookMaterial(usize MaterialIndex);
    void ApplyVrmMaterialHint(const VrmMaterialHint& Hint, asset::MaterialAssetData& MaterialData);
    void CookOrmTexture(
        const fastgltf::Material& SourceMaterial,
        usize MaterialIndex,
        asset::MaterialAssetData& MaterialData
    );
    [[nodiscard]] core::Result<std::string> EnsureDefaultMaterialPath();

    [[nodiscard]] core::Result<void> CookMeshes();
    [[nodiscard]] core::Result<void> CookMesh(usize MeshIndex);
    void NameMorphTargets(usize MeshIndex, usize MorphTargetCount, RawMeshCookInput& Mesh) const;
    [[nodiscard]] core::Result<void> AppendPrimitive(const fastgltf::Primitive& Primitive, MeshCookWork& Work);
    [[nodiscard]] core::Result<u32> AddMaterialSlot(const fastgltf::Primitive& Primitive, MeshCookWork& Work);
    void AddEmission(
        const fastgltf::Primitive& Primitive,
        std::span<const asset::PbrStaticVertex> Vertices,
        std::span<const u32> Indices,
        EmissionSum& Sum
    );

    [[nodiscard]] core::Result<void> CookSkeletonAndAvatar();
    [[nodiscard]] core::Result<asset::SkeletonAssetData> CookSkeleton();
    [[nodiscard]] asset::SkeletonJointDescription MakeJoint(usize NodeIndex) const;
    [[nodiscard]] core::Result<void> CookAvatar(const asset::SkeletonAssetData& Skeleton);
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
    void AppendJointChannel(
        const AnimationChannelSource& Source,
        fastgltf::AnimationPath Path,
        asset::AnimationAssetData& AnimationData
    );
    void AppendMorphWeightChannel(const AnimationChannelSource& Source, asset::AnimationAssetData& AnimationData);

    void AppendModelNode(usize NodeIndex);
    void BuildCookedModel();
    [[nodiscard]] core::Result<void> WriteModelEntryAndManifest();

    const fastgltf::Asset& Gltf;
    const core::Json RawGltfJson;
    const VrmExtractedMetadata VrmMeta;
    const std::filesystem::path GltfPath;
    const std::filesystem::path BaseDirectory;
    const std::filesystem::path OutputDirectory;
    const GltfCookOptions& Options;
    GltfCookSummary& Summary;
    const std::string Prefix;

    NodeTree Nodes;
    std::vector<std::string> NodeNames;
    std::vector<core::Mat4> NodeLocalBindMatrices;
    std::vector<i32> NodeToMeshIndex;
    std::vector<i32> MeshToSkinIndex;
    std::vector<core::Mat4> NodeGlobalBindMatrices;
    bool TurnedToEngineForward = false;
    core::Mat4 CoordinateFix{1.0f};
    std::vector<usize> UnifiedJointNodes;
    std::unordered_map<usize, u32> UnifiedNodeToJointIndex;
    std::unordered_map<usize, core::Mat4> NodeInverseBindMatrices;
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
    // For each root joint, what stands above it: its non-joint ancestors and the turn to the engine's forward.
    std::unordered_map<usize, core::Mat4> RootJointAncestorPrefix;
    asset::HumanoidAvatarData CookedAvatar{};
    bool HasCookedAvatar = false;
};

}  // namespace plana::cooker
