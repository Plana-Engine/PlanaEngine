#include "CookerFiles.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <string>

#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::cooker {

bool HasContentRoot(std::string_view Key) noexcept {
    return ((Key.starts_with("engine://") && Key.size() > 9u) || (Key.starts_with("game://") && Key.size() > 7u)) &&
        Key.find('\\') == std::string_view::npos;
}

std::string MissingContentRootError(std::string_view Key) {
    return std::format(
        "asset key '{}' must name its content root, e.g. 'engine://models/<name>' or 'game://models/<name>'",
        Key
    );
}

std::string ResolveModelPrefix(std::string_view Requested, const std::filesystem::path& ModelPath) {
    std::string Prefix =
        Requested.empty() ? ("engine://models/" + PathToUtf8(ModelPath.stem())) : std::string(Requested);
    while (!Prefix.empty() && Prefix.back() == '/') {
        Prefix.pop_back();
    }
    return Prefix;
}

std::string CookedMeshKey(std::string_view ModelPrefix, usize MeshIndex) {
    return std::format("{}/mesh_{}", ModelPrefix, MeshIndex);
}

std::string CookedFileName(const core::Uuid& ContentHash) {
    return ContentHash.ToString() + ".passet";
}

core::Result<CookedFileWrite> WriteCookedFile(
    const std::filesystem::path& OutputDirectory,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
) {
    const std::filesystem::path PhysicalOut = OutputDirectory / CookedFileName(ContentHash);
    std::error_code Ec;
    if (!Force && std::filesystem::exists(PhysicalOut, Ec) &&
        std::filesystem::file_size(PhysicalOut, Ec) == ContainerBytes.size()) {
        return CookedFileWrite::SkippedUpToDate;
    }
    if (core::Result<void> Written = WriteFileAtomic(PhysicalOut, ContainerBytes); !Written) {
        return core::Fail(Written.error());
    }
    return CookedFileWrite::Written;
}

std::filesystem::path ManifestPathIn(const std::filesystem::path& OutputDirectory) {
    return OutputDirectory / "asset_manifest.json";
}

core::Json LoadManifest(const std::filesystem::path& ManifestFile) {
    core::Json Manifest{
        {"schema_version", asset::AssetManifestSchemaVersion},
        {"assets", core::Json::MakeObject()},
        {"models", core::Json::MakeObject()},
    };
    // Only a file is read: on Linux a folder of that name opens and then throws on the first read.
    std::error_code Ec;
    if (!std::filesystem::is_regular_file(ManifestFile, Ec)) {
        return Manifest;
    }
    std::ifstream Existing(ManifestFile);
    if (!Existing.is_open()) {
        return Manifest;
    }
    const std::string ExistingText{std::istreambuf_iterator<char>(Existing), std::istreambuf_iterator<char>()};
    const core::Json Parsed = core::Json::Parse(ExistingText).value_or(core::Json());
    // A manifest of another version (keys without engine:// / game://) is dropped: its assets are cooked again.
    // A broken or foreign file is dropped the same way.
    core::JsonObjectReader Reader(Parsed, "asset manifest");
    u32 SchemaVersion = 0;
    core::Json Assets = core::Json::MakeObject();
    core::Json Models = core::Json::MakeObject();
    Reader.Read("schema_version", SchemaVersion);
    Reader.ReadRaw("assets", Assets);
    Reader.ReadRaw("models", Models);
    if (Reader.Finish() && SchemaVersion == asset::AssetManifestSchemaVersion && Assets.IsObject() &&
        Models.IsObject()) {
        Manifest["assets"] = std::move(Assets);
        Manifest["models"] = std::move(Models);
    }
    return Manifest;
}

core::Json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind) {
    return {
        {"cooked_path", "cooked/" + CookedFileName(ContentHash)},
        {"content_hash", ContentHash.ToString()},
        {"kind", core::EnumName(Kind)},
    };
}

core::Result<void> WriteManifest(const std::filesystem::path& ManifestFile, const core::Json& Manifest) {
    const std::string Text = core::ToCanonicalJsonText(Manifest);
    return WriteFileAtomic(ManifestFile, core::TextBytes(Text));
}

core::Result<CookedFile> WriteCookedAsset(
    const std::filesystem::path& OutputDirectory,
    std::string_view LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes,
    bool Force
) {
    CookedFile Result{};
    const core::Result<CookedFileWrite> Write = WriteCookedFile(OutputDirectory, ContentHash, ContainerBytes, Force);
    if (!Write) {
        return core::Fail(Write.error().WithContext("failed writing cooked file"));
    }
    Result.SkippedUpToDate = (*Write == CookedFileWrite::SkippedUpToDate);
    Result.CookedRelativePath = "cooked/" + CookedFileName(ContentHash);

    const std::filesystem::path ManifestFile = ManifestPathIn(OutputDirectory);
    Result.ManifestPath = PathToUtf8(ManifestFile);
    core::Json Manifest = LoadManifest(ManifestFile);
    Manifest["assets"][std::string(LogicalKey)] = ManifestAssetEntry(ContentHash, Kind);
    if (core::Result<void> Written = WriteManifest(ManifestFile, Manifest); !Written) {
        return core::Fail(Written.error().WithContext("failed writing manifest"));
    }
    return Result;
}

}  // namespace plana::cooker
