#pragma once

#include "SkeletonJointOrder.h"
#include "plana/cooker/BodyShapes.h"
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
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace plana::cooker {

void DecomposeTrs(const core::Mat4& Matrix, core::Vec3& OutT, core::Quat& OutR, core::Vec3& OutS);

struct MeshCookWork;

// A texture that a material names: an image of the glTF, two packed into one, or an image file that the sidecar names.
// The materials are read first, so that all their textures are cooked at the same time.
struct TextureRequest {
    std::string LogicalPath;
    TextureSemantic Semantic = TextureSemantic::BaseColorSrgb;
    bool GenerateMipmaps = true;
    std::string ErrorContext;
    std::string SidecarFile;
    DecodedImageRgba DrawnMap;
    std::optional<usize> Image;
    bool IsOrm = false;
    std::optional<usize> OcclusionImage;
};

struct WrittenCook {
    core::Uuid ContentHash{};
    bool SkippedUpToDate = false;
};

// The emission of a mesh added up over its area, triangle by triangle.
struct EmissionSum {
    core::Vec3 NitsM2{0.0f, 0.0f, 0.0f};
    f32 SquaredLuminanceM2 = 0.0f;
};

// A glTF skin on the model's one skeleton.
struct SkinBinding {
    // The skeleton joint of each entry of the skin's joints list.
    std::vector<u16> SkeletonJoints;
    // Per skeleton joint: from the skin's own vertex space to the model space that the skeleton's inverse bind matrices
    // start from. Empty when the vertices are already there.
    std::vector<core::Mat4> JointToModel;
};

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

// One CookGltfFile call. The stages run in Run() order and share the state below; a stage's failure stops the cook.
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
    void PlaceSkinsInModelSpace();
    [[nodiscard]] core::Result<void> SaveCookedContainer(
        const std::string& LogicalKey,
        asset::AssetKind Kind,
        const core::Uuid& ContentHash,
        std::span<const u8> ContainerBytes
    );
    [[nodiscard]] core::Result<WrittenCook> WriteContainer(
        const core::Uuid& ContentHash,
        std::span<const u8> ContainerBytes
    ) const;
    void RecordArtifact(const std::string& LogicalKey, asset::AssetKind Kind, const WrittenCook& Written);
    // Nothing for a texture without an image of its own (one that only an unread extension gives), which is left out.
    [[nodiscard]] core::Result<std::optional<usize>> FindTextureImage(usize GltfTextureIndex) const;
    [[nodiscard]] core::Result<DecodedImageRgba> DecodeGltfImage(usize ImageIndex) const;
    // The image of a texture, noted for DecodeRequestedImages.
    [[nodiscard]] core::Result<std::optional<usize>> RequestImage(usize GltfTextureIndex, std::string_view Role);
    [[nodiscard]] std::string AddTextureRequest(TextureRequest Request, std::string_view What);
    [[nodiscard]] core::Result<void> RequestGltfTexture(
        usize GltfTextureIndex,
        TextureSemantic Semantic,
        std::string_view RoleSuffix,
        std::string& OutLogicalPath
    );
    [[nodiscard]] core::Result<void> DecodeRequestedImages();
    // Null for a texture without an image of its own.
    [[nodiscard]] core::Result<const DecodedImageRgba*> FindDecodedImage(usize GltfTextureIndex) const;
    [[nodiscard]] core::Result<void> CookRequestedTextures();
    [[nodiscard]] core::Result<WrittenCook> CookRequestedTexture(const TextureRequest& Request) const;
    // Optional `<model file>.cook.json` sidecar. The skeleton stages read its humanoid bones, so it loads first.
    [[nodiscard]] core::Result<void> LoadCookSidecar();
    void RequestSidecarTexture(
        const std::string& RelativeFile,
        TextureSemantic Semantic,
        bool AllowMipmaps,
        std::string& OutLogicalPath
    );
    // A rule applies to materials whose name contains "Match" (case-insensitive, "*" = all) or equals "Name"
    // exactly (case-insensitive; what material_inspect reports as SourceName). Look fields use the shared
    // asset::ApplyMaterialRuleFields vocabulary; texture keys are cooked here.
    [[nodiscard]] core::Result<void> ApplySidecarMaterialOverrides(
        usize MaterialIndex,
        asset::MaterialAssetData& MaterialData
    );
    [[nodiscard]] core::Result<void> RequestDrawnMap(
        core::Result<DecodedImageRgba> Map,
        std::string_view Name,
        usize MaterialIndex,
        std::string& OutLogicalPath
    );
    [[nodiscard]] std::vector<UvVertex> ReadTriangles(usize MaterialIndex) const;

    [[nodiscard]] core::Result<void> CookMaterials();
    [[nodiscard]] core::Result<void> ReadMaterial(usize MaterialIndex, asset::MaterialAssetData& MaterialData);
    [[nodiscard]] core::Result<void> SaveMaterial(const asset::MaterialAssetData& MaterialData);
    [[nodiscard]] core::Result<void> ApplyVrmMaterialHint(
        const VrmMaterialHint& Hint,
        asset::MaterialAssetData& MaterialData
    );
    [[nodiscard]] core::Result<void> RequestOrmTexture(
        const fastgltf::Material& SourceMaterial,
        usize MaterialIndex,
        asset::MaterialAssetData& MaterialData
    );
    [[nodiscard]] core::Result<std::string> EnsureDefaultMaterialPath();

    // Read before the skeleton and saved after it: the avatar and the cloth are measured from the meshes, and the cloth
    // changes what moves their vertices.
    [[nodiscard]] core::Result<void> ReadMeshes();
    [[nodiscard]] core::Result<void> ReadMesh(usize MeshIndex);
    [[nodiscard]] core::Result<void> SaveMeshes();
    void NameMorphTargets(usize MeshIndex, usize MorphTargetCount, RawMeshCookInput& Mesh) const;
    // How much of each triangle the alpha cutout leaves.
    [[nodiscard]] core::Result<std::vector<f32>> DrawnShares(
        const fastgltf::Primitive& Primitive,
        std::span<const asset::PbrStaticVertex> Vertices,
        std::span<const u32> Indices
    );
    [[nodiscard]] core::Result<void> AppendPrimitive(const fastgltf::Primitive& Primitive, MeshCookWork& Work);
    [[nodiscard]] bool IsIris(const fastgltf::Primitive& Primitive) const;
    [[nodiscard]] core::Result<u32> AddMaterialSlot(const fastgltf::Primitive& Primitive, MeshCookWork& Work);
    [[nodiscard]] core::Result<void> AddEmission(
        const fastgltf::Primitive& Primitive,
        std::span<const asset::PbrStaticVertex> Vertices,
        std::span<const u32> Indices,
        EmissionSum& Sum
    );

    [[nodiscard]] core::Result<void> CookSkeletonAndAvatar();
    [[nodiscard]] core::Result<asset::SkeletonAssetData> BuildSkeleton();
    void MakeCloth(asset::SkeletonAssetData& InOutSkeleton);
    [[nodiscard]] core::Result<void> SaveSkeleton(const asset::SkeletonAssetData& Skeleton);
    [[nodiscard]] asset::SkeletonJointDescription MakeJoint(usize NodeIndex) const;
    [[nodiscard]] core::Result<void> CookAvatar(const asset::SkeletonAssetData& Skeleton);
    [[nodiscard]] core::Result<void> CookAnimations();
    [[nodiscard]] core::Result<void> CookAnimation(
        usize AnimationIndex,
        std::unordered_map<std::string, u32>& UsedClipIds
    );
    void WarnAboutUnplayedNodes(const fastgltf::Animation& SourceAnimation, const std::string& ClipPath) const;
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
    std::vector<std::optional<usize>> MeshToSkinIndex;
    std::vector<core::Mat4> NodeGlobalBindMatrices;
    bool TurnedToEngineForward = false;
    core::Mat4 CoordinateFix{1.0f};
    std::vector<usize> UnifiedJointNodes;
    std::unordered_map<usize, u32> UnifiedNodeToJointIndex;
    std::unordered_map<usize, core::Mat4> NodeInverseBindMatrices;
    std::vector<SkinBinding> SkinBindings;

    // This model's own manifest entries. The manifest is read only when they are written into it, so that what another
    // cook wrote meanwhile stays.
    core::Json CookedEntries{{"Assets", core::Json::MakeObject()}, {"Models", core::Json::MakeObject()}};

    std::map<usize, DecodedImageRgba> DecodedImages;
    // "material 0 ('Paint')" of the material being read, for the errors of what it asks for.
    std::string MaterialBeingRead;
    // Each image to decode, with what asked for it first.
    std::map<usize, std::string> RequestedImages;
    std::vector<TextureRequest> TextureRequests;
    std::map<std::pair<usize, u8>, std::string> RequestedGltfTextures;
    CookSidecar Sidecar;
    std::map<std::pair<std::string, u8>, std::string> RequestedSidecarTextures;

    struct CookedGltfMaterial {
        std::string LogicalPath;
        bool IsToon = false;
        bool IsIris = false;
        // The base color alpha below which nothing is drawn. Absent when the material cuts nothing away.
        std::optional<f32> AlphaCutoff;
    };
    std::vector<CookedGltfMaterial> CookedMaterials;
    std::string DefaultMaterialPath;

    std::vector<CookedGltfMesh> CookedMeshes;
    std::vector<RawMeshCookInput> RawMeshes;
    std::vector<BodyPoint> BodyPoints;

    // For each root joint, what stands above it: its non-joint ancestors and the turn to the engine's forward.
    std::unordered_map<usize, core::Mat4> RootJointAncestorPrefix;
    asset::HumanoidAvatarData CookedAvatar{};
    bool HasCookedAvatar = false;
};

}  // namespace plana::cooker
