#include "CookerFiles.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"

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

core::Result<core::Json> LoadManifest(const std::filesystem::path& ManifestFile) {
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
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(ManifestFile);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    const core::Result<core::Json> Parsed =
        core::Json::Parse({reinterpret_cast<const char*>(Bytes->data()), Bytes->size()});
    if (!Parsed) {
        return core::Fail(Parsed.error().WithContext(
            std::format("'{}' is not valid JSON; delete its folder and cook again", PathToUtf8(ManifestFile))
        ));
    }
    core::JsonObjectReader Reader(*Parsed, "asset manifest");
    u32 SchemaVersion = 0;
    core::Json Assets = core::Json::MakeObject();
    core::Json Models = core::Json::MakeObject();
    Reader.Read("schema_version", SchemaVersion);
    Reader.Read("assets", Assets);
    Reader.Read("models", Models);
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    if (!Assets.IsObject() || !Models.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "asset manifest: 'assets' and 'models' must be objects");
    }
    if (SchemaVersion != asset::AssetManifestSchemaVersion) {
        PLANA_LOG_WARN(
            "'{}' has schema version {} instead of {}; it starts empty and every asset has to be cooked again",
            PathToUtf8(ManifestFile),
            SchemaVersion,
            asset::AssetManifestSchemaVersion
        );
        return Manifest;
    }
    Manifest["assets"] = std::move(Assets);
    Manifest["models"] = std::move(Models);
    return Manifest;
}

core::Json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind) {
    return {
        {"cooked_path", "cooked/" + CookedFileName(ContentHash)},
        {"content_hash", ContentHash.ToString()},
        {"kind", core::EnumName(Kind)},
    };
}

std::string CookedPathOf(const core::Json& ManifestAsset) {
    const std::string* const Path = ManifestAsset.AsString();
    return Path != nullptr ? *Path : ManifestAsset.StringOr("cooked_path");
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
    core::Result<core::Json> Manifest = LoadManifest(ManifestFile);
    if (!Manifest) {
        return core::Fail(Manifest.error().WithContext("failed reading manifest"));
    }
    (*Manifest)["assets"][std::string(LogicalKey)] = ManifestAssetEntry(ContentHash, Kind);
    if (core::Result<void> Written = WriteManifest(ManifestFile, *Manifest); !Written) {
        return core::Fail(Written.error().WithContext("failed writing manifest"));
    }
    return Result;
}

}  // namespace plana::cooker
