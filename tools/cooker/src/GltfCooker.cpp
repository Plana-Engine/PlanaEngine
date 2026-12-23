#include "plana/cooker/GltfCooker.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "FbxToGltf.h"
#include "GltfCookJob.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

// A model whose VRM or morph metadata has a wrong type still cooks, without that metadata.
VrmExtractedMetadata ReadVrmMetadataOrWarn(const core::Json& RawGltfJson) {
    core::Result<VrmExtractedMetadata> Meta = ExtractVrmAndMorphMetadata(RawGltfJson);
    if (!Meta) {
        PLANA_LOG_WARN("VRM and morph metadata skipped: {}", Meta.error().Message);
        return {};
    }
    return std::move(Meta).value();
}

core::Mat4 NodeLocalMatrix(const fastgltf::Node& Node) {
    if (const auto* TrsPtr = std::get_if<fastgltf::TRS>(&Node.transform)) {
        const core::Vec3 Translation{TrsPtr->translation[0], TrsPtr->translation[1], TrsPtr->translation[2]};
        const core::Quat RawRotation{
            TrsPtr->rotation[3],
            TrsPtr->rotation[0],
            TrsPtr->rotation[1],
            TrsPtr->rotation[2]
        };
        const f32 RotationLengthSquared = glm::dot(RawRotation, RawRotation);
        const core::Quat Rotation = (RotationLengthSquared > 1e-8f) ? (RawRotation / std::sqrt(RotationLengthSquared))
                                                                    : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 Scale{TrsPtr->scale[0], TrsPtr->scale[1], TrsPtr->scale[2]};
        return glm::translate(core::Mat4{1.0f}, Translation) * glm::mat4_cast(Rotation) *
            glm::scale(core::Mat4{1.0f}, Scale);
    }
    if (const auto* MatrixPtr = std::get_if<fastgltf::math::nmat4x4>(&Node.transform)) {
        core::Mat4 Result{1.0f};
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                Result[Column][Row] = (*MatrixPtr)[static_cast<usize>(Column)][static_cast<usize>(Row)];
            }
        }
        return Result;
    }
    return core::Mat4{1.0f};
}

}  // namespace

GltfCookJob::GltfCookJob(
    const fastgltf::Asset& InGltf,
    core::Json InRawGltfJson,
    std::filesystem::path InGltfPath,
    std::filesystem::path InBaseDirectory,
    std::filesystem::path InOutputDirectory,
    const GltfCookOptions& InOptions,
    GltfCookSummary& OutSummary
)
    : Gltf(InGltf)
    , RawGltfJson(std::move(InRawGltfJson))
    , VrmMeta(ReadVrmMetadataOrWarn(RawGltfJson))
    , GltfPath(std::move(InGltfPath))
    , BaseDirectory(std::move(InBaseDirectory))
    , OutputDirectory(std::move(InOutputDirectory))
    , Options(InOptions)
    , Summary(OutSummary)
    , Prefix(ResolveModelPrefix(Options.LogicalPrefix, GltfPath)) {}

core::Result<void> GltfCookJob::Run() {
    if (core::Result<void> Step = LoadCookSidecar(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = AnalyzeNodesAndSkins(); !Step) {
        return Step;
    }
    ManifestFile = ManifestPathIn(OutputDirectory);
    Summary.ManifestPath = PathToUtf8(ManifestFile);
    if (core::Result<void> Step = CookMaterials(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = CookMeshes(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = CookSkeletonAndAvatar(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = CookAnimations(); !Step) {
        return Step;
    }
    BuildModelPrefab();
    return WriteModelEntryAndManifest();
}

core::Result<void> GltfCookJob::SaveCookedContainer(
    const std::string& LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes
) {
    const core::Result<CookedFileWrite> Write =
        WriteCookedFile(OutputDirectory, ContentHash, ContainerBytes, Options.ForceRecook);
    if (!Write) {
        return core::Fail(Write.error().WithContext("Failed writing cooked file"));
    }
    const bool Skipped = (*Write == CookedFileWrite::SkippedUpToDate);
    if (Skipped) {
        ++Summary.SkippedUpToDateCount;
    }

    Summary.Artifacts.push_back(
        CookedArtifactRecord{
            .LogicalKey = LogicalKey,
            .CookedRelativePath = "cooked/" + CookedFileName(ContentHash),
            .ContentHash = ContentHash,
            .Kind = Kind,
            .SkippedUpToDate = Skipped,
        }
    );

    CookedEntries["assets"][LogicalKey] = ManifestAssetEntry(ContentHash, Kind);
    return {};
}

void GltfCookJob::AppendModelNodes(
    usize NodeIndex,
    const core::Mat4& ParentTransform,
    u32 Depth,
    std::vector<u8>& ActiveAncestors
) {
    if (NodeIndex >= Gltf.nodes.size() || Depth > 256u || ActiveAncestors[NodeIndex] != 0u) {
        return;
    }
    ActiveAncestors[NodeIndex] = 1u;
    const fastgltf::Node& Node = Gltf.nodes[NodeIndex];
    const core::Mat4 WorldMatrix = ParentTransform * NodeLocalMatrix(Node);

    if (Node.meshIndex.has_value() && *Node.meshIndex < CookedMeshPaths.size() &&
        !CookedMeshPaths[*Node.meshIndex].empty()) {
        asset::CookedModelNodeDescription NodeDescription{};
        NodeDescription.Name = Node.name.empty() ? ("node_" + std::to_string(NodeIndex)) : Node.name;
        // Per glTF 2.0 §3.7.3.3, skinned mesh nodes ignore their own node transform.
        const bool IsSkinnedNode = Node.skinIndex.has_value() && *Node.skinIndex < CookedSkinPaths.size() &&
            !CookedSkinPaths[*Node.skinIndex].empty();
        NodeDescription.LocalToModel = IsSkinnedNode
            ? core::Mat4{1.0f}
            : (TurnedToEngineForward ? (CoordinateFix * WorldMatrix * CoordinateFix) : WorldMatrix);
        NodeDescription.MeshLogicalPath = CookedMeshPaths[*Node.meshIndex];
        if (IsSkinnedNode) {
            NodeDescription.SkeletonLogicalPath = CookedSkinPaths[*Node.skinIndex];
        }
        Summary.ModelPrefab.Nodes.push_back(std::move(NodeDescription));
    }

    for (usize ChildIndex : Node.children) {
        AppendModelNodes(ChildIndex, WorldMatrix, Depth + 1u, ActiveAncestors);
    }
    ActiveAncestors[NodeIndex] = 0u;
}

void GltfCookJob::BuildModelPrefab() {
    Summary.ModelPrefab.SourceLogicalPath = Prefix;
    std::vector<u8> ActiveAncestors(Gltf.nodes.size(), 0u);
    if (!Gltf.scenes.empty()) {
        const usize SceneIndex = Gltf.defaultScene.value_or(0);
        const fastgltf::Scene& Scene = Gltf.scenes[std::min(SceneIndex, Gltf.scenes.size() - 1u)];
        for (usize RootNodeIndex : Scene.nodeIndices) {
            AppendModelNodes(RootNodeIndex, core::Mat4{1.0f}, 0u, ActiveAncestors);
        }
    } else {
        std::vector<u8> HasParent(Gltf.nodes.size(), 0u);
        for (const fastgltf::Node& Node : Gltf.nodes) {
            for (usize ChildIndex : Node.children) {
                if (ChildIndex < HasParent.size()) {
                    HasParent[ChildIndex] = 1u;
                }
            }
        }
        for (usize NodeIndex = 0; NodeIndex < Gltf.nodes.size(); ++NodeIndex) {
            if (HasParent[NodeIndex] == 0u) {
                AppendModelNodes(NodeIndex, core::Mat4{1.0f}, 0u, ActiveAncestors);
            }
        }
    }
}

namespace {

void EraseAssetsOfModel(core::Json& Manifest, const std::string& ModelKey) {
    const core::Json Model = std::as_const(Manifest)["models"][ModelKey];
    if (Model.IsNull()) {
        return;
    }
    core::Json& Assets = Manifest["assets"];
    const auto EraseAsset = [&Assets](const core::Json& Key) {
        if (const std::string* const Text = Key.AsString()) {
            Assets.Erase(*Text);
        }
    };
    Assets.Erase(ModelKey);
    EraseAsset(Model["skeleton"]);
    EraseAsset(Model["avatar"]);
    for (const core::Json& Node : Model["nodes"].Elements()) {
        EraseAsset(Node["mesh"]);
        EraseAsset(Node["skeleton"]);
    }
    for (const core::Json& Animation : Model["animations"].Elements()) {
        EraseAsset(Animation);
    }
}

}  // namespace

core::Result<void> GltfCookJob::WriteModelEntryAndManifest() {
    if (Summary.ModelPrefab.Nodes.size() == 1 && !Summary.ModelPrefab.Nodes[0].MeshLogicalPath.empty()) {
        const std::string& PrimaryMeshKey = Summary.ModelPrefab.Nodes[0].MeshLogicalPath;
        if (CookedEntries["assets"].Contains(PrimaryMeshKey)) {
            CookedEntries["assets"][Prefix] = CookedEntries["assets"][PrimaryMeshKey];
        }
    }

    core::Json NodesJson = core::Json::MakeArray();
    for (const asset::CookedModelNodeDescription& Node : Summary.ModelPrefab.Nodes) {
        core::Json MatrixJsonArray = core::Json::MakeArray();
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                MatrixJsonArray.PushBack(Node.LocalToModel[Column][Row]);
            }
        }
        core::Json NodeObject{
            {"name", Node.Name},
            {"mesh", Node.MeshLogicalPath},
            {"matrix", std::move(MatrixJsonArray)},
        };
        if (!Node.SkeletonLogicalPath.empty()) {
            NodeObject["skeleton"] = Node.SkeletonLogicalPath;
        }
        NodesJson.PushBack(std::move(NodeObject));
    }
    core::Json ModelEntryJson{
        {"nodes", std::move(NodesJson)},
    };
    if (!Summary.ModelPrefab.SkeletonLogicalPath.empty()) {
        ModelEntryJson["skeleton"] = Summary.ModelPrefab.SkeletonLogicalPath;
    }
    if (!Summary.ModelPrefab.AvatarLogicalPath.empty()) {
        ModelEntryJson["avatar"] = Summary.ModelPrefab.AvatarLogicalPath;
    }
    if (!Summary.ModelPrefab.AnimationLogicalPaths.empty()) {
        ModelEntryJson["animations"] = Summary.ModelPrefab.AnimationLogicalPaths;
    }
    CookedEntries["models"][Prefix] = std::move(ModelEntryJson);

    core::Result<core::Json> Loaded = LoadManifest(ManifestFile);
    if (!Loaded) {
        return core::Fail(Loaded.error().WithContext("Failed reading asset_manifest.json"));
    }
    core::Json& Manifest = *Loaded;
    EraseAssetsOfModel(Manifest, Prefix);
    for (const std::string_view Section : {std::string_view("assets"), std::string_view("models")}) {
        for (const auto& [Key, Entry] : CookedEntries[Section].Members()) {
            Manifest[Section][Key] = Entry;
        }
    }
    if (core::Result<void> Written = WriteManifest(ManifestFile, Manifest); !Written) {
        return core::Fail(Written.error().WithContext("Failed writing asset_manifest.json"));
    }
    return {};
}

core::Result<GltfCookSummary> CookGltfFile(
    std::string_view InputGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const GltfCookOptions& Options
) {
    GltfCookSummary Summary{};
    if (!Options.LogicalPrefix.empty() && !HasContentRoot(Options.LogicalPrefix)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Options.LogicalPrefix));
    }

    std::error_code Ec;
    const std::filesystem::path GltfPath = Utf8ToPath(InputGltfPhysicalPath);
    if (!std::filesystem::exists(GltfPath, Ec)) {
        return core::Fail(core::ErrorCode::NotFound, "Input glTF file does not exist: " + PathToUtf8(GltfPath));
    }

    const std::filesystem::path OutputDirectory = Utf8ToPath(OutputCookedPhysicalDirectory);
    std::filesystem::create_directories(OutputDirectory, Ec);

    const core::Result<std::vector<u8>> GltfBytes =
        IsFbxFile(GltfPath) ? ConvertFbxToGlb(GltfPath) : platform::ReadFileBytes(GltfPath);
    if (!GltfBytes) {
        return core::Fail(GltfBytes.error());
    }
    const std::span<const std::byte> GltfView = std::as_bytes(std::span(*GltfBytes));
    auto DataBuffer = fastgltf::GltfDataBuffer::FromBytes(GltfView.data(), GltfView.size());
    if (DataBuffer.error() != fastgltf::Error::None) {
        return core::Fail(core::ErrorCode::IoFailed, "fastgltf GltfDataBuffer::FromBytes failed");
    }

    constexpr auto EnabledExtensions = fastgltf::Extensions::KHR_materials_unlit |
        fastgltf::Extensions::KHR_mesh_quantization | fastgltf::Extensions::KHR_materials_emissive_strength |
        fastgltf::Extensions::KHR_texture_transform | fastgltf::Extensions::KHR_materials_ior |
        fastgltf::Extensions::KHR_materials_specular | fastgltf::Extensions::KHR_materials_clearcoat;

    constexpr auto LoadOptions = fastgltf::Options::LoadExternalBuffers | fastgltf::Options::LoadExternalImages |
        fastgltf::Options::GenerateMeshIndices | fastgltf::Options::DecomposeNodeMatrices;

    const std::filesystem::path BaseDirectory = (GltfPath.has_parent_path() && !GltfPath.parent_path().empty())
        ? GltfPath.parent_path()
        : std::filesystem::path(".");

    fastgltf::Parser Parser(EnabledExtensions);
    auto AssetExpected = Parser.loadGltf(DataBuffer.get(), BaseDirectory, LoadOptions);
    if (AssetExpected.error() != fastgltf::Error::None) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "fastgltf Parser::loadGltf failed: " + std::string(fastgltf::getErrorMessage(AssetExpected.error()))
        );
    }

    const fastgltf::Asset& Gltf = AssetExpected.get();
    core::Result<core::Json> RawGltfJson = ExtractRawGltfJson(*GltfBytes);
    if (!RawGltfJson) {
        return core::Fail(RawGltfJson.error().WithContext("glTF JSON"));
    }

    GltfCookJob Job(Gltf, std::move(RawGltfJson).value(), GltfPath, BaseDirectory, OutputDirectory, Options, Summary);
    if (core::Result<void> Cooked = Job.Run(); !Cooked) {
        return core::Fail(std::move(Cooked).error());
    }
    return Summary;
}

}  // namespace plana::cooker
