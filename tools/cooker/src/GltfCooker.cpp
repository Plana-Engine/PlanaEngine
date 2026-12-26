#include "plana/cooker/GltfCooker.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "FbxToGltf.h"
#include "GltfBufferData.h"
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

[[nodiscard]] std::vector<std::string> ListBuffersAndImages(
    const core::Json& RawGltfJson,
    const std::filesystem::path& ModelDirectory
) {
    std::vector<std::string> Files;
    for (const std::string_view List : {std::string_view("buffers"), std::string_view("images")}) {
        for (const core::Json& Item : RawGltfJson[List].Elements()) {
            const std::string Uri = Item.StringOr("uri");
            if (!Uri.empty() && !Uri.starts_with("data:")) {
                Files.push_back(PathToUtf8(ModelDirectory / fastgltf::URI(std::string_view(Uri)).fspath()));
            }
        }
    }
    return Files;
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
    Summary.ManifestPath = PathToUtf8(ManifestPathIn(OutputDirectory));
    if (core::Result<void> Step = CookMaterials(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = ReadMeshes(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = CookSkeletonAndAvatar(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = SaveMeshes(); !Step) {
        return Step;
    }
    if (core::Result<void> Step = CookAnimations(); !Step) {
        return Step;
    }
    BuildCookedModel();
    return WriteModelEntryAndManifest();
}

core::Result<WrittenCook> GltfCookJob::WriteContainer(
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes
) const {
    const core::Result<CookedFileWrite> Write =
        WriteCookedFile(OutputDirectory, ContentHash, ContainerBytes, Options.ForceRecook);
    if (!Write) {
        return core::Fail(Write.error().WithContext("Failed writing cooked file"));
    }
    return WrittenCook{.ContentHash = ContentHash, .SkippedUpToDate = *Write == CookedFileWrite::SkippedUpToDate};
}

void GltfCookJob::RecordArtifact(const std::string& LogicalKey, asset::AssetKind Kind, const WrittenCook& Written) {
    if (Written.SkippedUpToDate) {
        ++Summary.SkippedUpToDateCount;
    }
    Summary.Artifacts.push_back(
        CookedArtifactRecord{
            .LogicalKey = LogicalKey,
            .CookedRelativePath = "cooked/" + CookedFileName(Written.ContentHash),
            .ContentHash = Written.ContentHash,
            .Kind = Kind,
            .SkippedUpToDate = Written.SkippedUpToDate,
        }
    );
    CookedEntries["assets"][LogicalKey] = ManifestAssetEntry(Written.ContentHash, Kind);
}

core::Result<void> GltfCookJob::SaveCookedContainer(
    const std::string& LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes
) {
    const core::Result<WrittenCook> Written = WriteContainer(ContentHash, ContainerBytes);
    if (!Written) {
        return core::Fail(Written.error());
    }
    RecordArtifact(LogicalKey, Kind, *Written);
    return {};
}

void GltfCookJob::AppendModelNode(usize NodeIndex) {
    const fastgltf::Node& Node = Gltf.nodes[NodeIndex];
    if (!Node.meshIndex.has_value() || *Node.meshIndex >= CookedMeshes.size() ||
        CookedMeshes[*Node.meshIndex].LogicalPath.empty()) {
        return;
    }
    asset::CookedModelNodeDescription Description{};
    Description.Name = NodeNames[NodeIndex];
    Description.MeshLogicalPath = CookedMeshes[*Node.meshIndex].LogicalPath;
    if (Node.skinIndex.has_value() && !Summary.Model.SkeletonLogicalPath.empty()) {
        // Per glTF 2.0 §3.7.3.3, skinned mesh nodes ignore their own node transform.
        Description.SkeletonLogicalPath = Summary.Model.SkeletonLogicalPath;
    } else {
        const core::Mat4& Global = NodeGlobalBindMatrices[NodeIndex];
        Description.LocalToModel = TurnedToEngineForward ? CoordinateFix * Global * CoordinateFix : Global;
    }
    Summary.Model.Nodes.push_back(std::move(Description));
}

void GltfCookJob::BuildCookedModel() {
    Summary.Model.SourceLogicalPath = Prefix;
    std::vector<usize> Remaining;
    if (!Gltf.scenes.empty()) {
        const usize SceneIndex = std::min<usize>(Gltf.defaultScene.value_or(0), Gltf.scenes.size() - 1u);
        const auto& SceneNodes = Gltf.scenes[SceneIndex].nodeIndices;
        Remaining.assign(SceneNodes.rbegin(), SceneNodes.rend());
    } else {
        for (usize NodeIndex = Gltf.nodes.size(); NodeIndex-- > 0;) {
            if (Nodes.Parents[NodeIndex] < 0) {
                Remaining.push_back(NodeIndex);
            }
        }
    }
    // Each node before its children, siblings in file order.
    while (!Remaining.empty()) {
        const usize NodeIndex = Remaining.back();
        Remaining.pop_back();
        if (NodeIndex >= Gltf.nodes.size()) {
            continue;
        }
        AppendModelNode(NodeIndex);
        const auto& Children = Gltf.nodes[NodeIndex].children;
        Remaining.insert(Remaining.end(), Children.rbegin(), Children.rend());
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
    if (Summary.Model.Nodes.size() == 1 && !Summary.Model.Nodes[0].MeshLogicalPath.empty()) {
        const std::string& PrimaryMeshKey = Summary.Model.Nodes[0].MeshLogicalPath;
        if (CookedEntries["assets"].Contains(PrimaryMeshKey)) {
            CookedEntries["assets"][Prefix] = CookedEntries["assets"][PrimaryMeshKey];
        }
    }

    core::Json NodesJson = core::Json::MakeArray();
    for (const asset::CookedModelNodeDescription& Node : Summary.Model.Nodes) {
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
    if (!Summary.Model.SkeletonLogicalPath.empty()) {
        ModelEntryJson["skeleton"] = Summary.Model.SkeletonLogicalPath;
    }
    if (!Summary.Model.AvatarLogicalPath.empty()) {
        ModelEntryJson["avatar"] = Summary.Model.AvatarLogicalPath;
    }
    if (!Summary.Model.AnimationLogicalPaths.empty()) {
        ModelEntryJson["animations"] = Summary.Model.AnimationLogicalPaths;
    }
    CookedEntries["models"][Prefix] = std::move(ModelEntryJson);

    const core::Result<void> Updated = UpdateManifest(OutputDirectory, [&](core::Json& Manifest) {
        EraseAssetsOfModel(Manifest, Prefix);
        for (const std::string_view Section : {std::string_view("assets"), std::string_view("models")}) {
            for (const auto& [Key, Entry] : CookedEntries[Section].Members()) {
                Manifest[Section][Key] = Entry;
            }
        }
    });
    if (!Updated) {
        return core::Fail(Updated.error().WithContext("Failed writing asset_manifest.json"));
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
    if (core::Result<void> Fits = CheckAccessorsFitTheirData(Gltf); !Fits) {
        return core::Fail(std::move(Fits).error());
    }
    core::Result<core::Json> RawGltfJson = ExtractRawGltfJson(*GltfBytes);
    if (!RawGltfJson) {
        return core::Fail(RawGltfJson.error().WithContext("glTF JSON"));
    }
    Summary.CompanionFiles = ListBuffersAndImages(*RawGltfJson, BaseDirectory);

    GltfCookJob Job(Gltf, std::move(RawGltfJson).value(), GltfPath, BaseDirectory, OutputDirectory, Options, Summary);
    if (core::Result<void> Cooked = Job.Run(); !Cooked) {
        return core::Fail(std::move(Cooked).error());
    }
    return Summary;
}

}  // namespace plana::cooker
