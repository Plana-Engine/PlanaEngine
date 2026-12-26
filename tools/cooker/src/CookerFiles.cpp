#include "CookerFiles.h"

#include <algorithm>
#include <chrono>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"

namespace plana::cooker {

namespace {

// The build cooks files in parallel, one cooker process each, and all of them add to one manifest.
[[nodiscard]] core::Result<platform::ExclusiveFileLock> WaitForManifestLock(
    const std::filesystem::path& OutputDirectory
) {
    // In the temporary folder: everything inside a cooked directory ships with the game.
    std::error_code Ec;
    const std::string Directory = PathToUtf8(std::filesystem::weakly_canonical(OutputDirectory, Ec));
    const std::filesystem::path LockFile = std::filesystem::temp_directory_path(Ec) /
        std::format("plana_cook_{:016x}.lock", core::HashString64(Directory));
    constexpr std::chrono::milliseconds RetryInterval{5};
    constexpr std::chrono::seconds GiveUpAfter{60};
    const std::chrono::steady_clock::time_point Deadline = std::chrono::steady_clock::now() + GiveUpAfter;
    while (true) {
        core::Result<platform::ExclusiveFileLock> Lock = platform::ExclusiveFileLock::TryAcquire(LockFile);
        const bool HeldByAnother = !Lock && Lock.error().Code == core::ErrorCode::Refused;
        if (!HeldByAnother || std::chrono::steady_clock::now() >= Deadline) {
            return Lock;
        }
        std::this_thread::sleep_for(RetryInterval);
    }
}

}  // namespace

bool HasContentRoot(std::string_view Key) noexcept {
    return ((Key.starts_with("engine://") && Key.size() > 9u) || (Key.starts_with("game://") && Key.size() > 7u)) &&
        Key.find('\\') == std::string_view::npos;
}

std::string MissingContentRootError(std::string_view Key) {
    return std::format(
        "asset key '{}' must name its content root, e.g. 'engine://models/<file>' or 'game://models/<file>'",
        Key
    );
}

std::string ResolveModelPrefix(std::string_view Requested, const std::filesystem::path& ModelPath) {
    std::string Prefix =
        Requested.empty() ? ("engine://models/" + PathToUtf8(ModelPath.filename())) : std::string(Requested);
    while (!Prefix.empty() && Prefix.back() == '/') {
        Prefix.pop_back();
    }
    return Prefix;
}

std::filesystem::path SidecarPathOf(std::filesystem::path Source) {
    Source += ".cook.json";
    return Source;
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
        {"SchemaVersion", asset::AssetManifestSchemaVersion},
        {"Assets", core::Json::MakeObject()},
        {"Models", core::Json::MakeObject()},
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
    Reader.Read("SchemaVersion", SchemaVersion);
    if (!Reader.HasError() && SchemaVersion != asset::AssetManifestSchemaVersion) {
        PLANA_LOG_WARN(
            "'{}' has schema version {} instead of {}; it starts empty and every asset has to be cooked again",
            PathToUtf8(ManifestFile),
            SchemaVersion,
            asset::AssetManifestSchemaVersion
        );
        return Manifest;
    }
    Reader.Read("Assets", Assets);
    Reader.Read("Models", Models);
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    if (!Assets.IsObject() || !Models.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "asset manifest: 'Assets' and 'Models' must be objects");
    }
    Manifest["Assets"] = std::move(Assets);
    Manifest["Models"] = std::move(Models);
    return Manifest;
}

core::Json ManifestAssetEntry(const core::Uuid& ContentHash, asset::AssetKind Kind) {
    return {
        {"CookedPath", "cooked/" + CookedFileName(ContentHash)},
        {"ContentHash", ContentHash.ToString()},
        {"Kind", core::EnumName(Kind)},
    };
}

std::string CookedPathOf(const core::Json& ManifestAsset) {
    const std::string* const Path = ManifestAsset.AsString();
    return Path != nullptr ? *Path : ManifestAsset.StringOr("CookedPath");
}

core::Result<void> UpdateManifest(
    const std::filesystem::path& OutputDirectory,
    const std::function<void(core::Json& Manifest)>& Change
) {
    const core::Result<platform::ExclusiveFileLock> Lock = WaitForManifestLock(OutputDirectory);
    if (!Lock) {
        return core::Fail(Lock.error().WithContext("failed locking manifest"));
    }
    const std::filesystem::path ManifestFile = ManifestPathIn(OutputDirectory);
    core::Result<core::Json> Manifest = LoadManifest(ManifestFile);
    if (!Manifest) {
        return core::Fail(Manifest.error().WithContext("failed reading manifest"));
    }
    Change(*Manifest);
    const std::string Text = core::ToCanonicalJsonText(*Manifest);
    // A running engine reads the manifest again whenever the file changes.
    const core::Result<std::vector<u8>> Current = platform::ReadFileBytes(ManifestFile);
    if (Current && std::ranges::equal(*Current, core::TextBytes(Text))) {
        return {};
    }
    if (core::Result<void> Written = WriteFileAtomic(ManifestFile, core::TextBytes(Text)); !Written) {
        return core::Fail(Written.error().WithContext("failed writing manifest"));
    }
    return {};
}

core::Result<void> WriteCookStamp(const std::filesystem::path& Stamp, std::span<const std::string> SourceFiles) {
    const auto AppendEscaped = [](std::string& Out, std::string_view Path) {
        for (const char Character : Path) {
            if (Character == ' ' || Character == '#') {
                Out += '\\';
            } else if (Character == '$') {
                Out += '$';
            }
            Out += Character;
        }
    };
    std::string Rule;
    AppendEscaped(Rule, PathToUtf8(Stamp));
    Rule += ":";
    for (const std::string& SourceFile : SourceFiles) {
        Rule += " \\\n  ";
        AppendEscaped(Rule, SourceFile);
    }
    Rule += "\n";
    std::error_code Ec;
    std::filesystem::create_directories(Stamp.parent_path(), Ec);
    std::filesystem::path RuleFile = Stamp;
    RuleFile += ".d";
    if (core::Result<void> Written = WriteFileAtomic(RuleFile, core::TextBytes(Rule)); !Written) {
        return Written;
    }
    return WriteFileAtomic(Stamp, {});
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

    Result.ManifestPath = PathToUtf8(ManifestPathIn(OutputDirectory));
    const core::Result<void> Updated = UpdateManifest(OutputDirectory, [&](core::Json& Manifest) {
        Manifest["Assets"][std::string(LogicalKey)] = ManifestAssetEntry(ContentHash, Kind);
    });
    if (!Updated) {
        return core::Fail(Updated.error());
    }
    return Result;
}

std::optional<std::string> FindCookedPathMadeFrom(
    const std::filesystem::path& OutputDirectory,
    std::string_view Key,
    asset::AssetKind Kind,
    const core::Uuid& SourceHash
) {
    const core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(OutputDirectory));
    if (!Manifest) {
        return std::nullopt;
    }
    const std::string* CookedPath = (*Manifest)["Assets"][std::string(Key)]["CookedPath"].AsString();
    if (CookedPath == nullptr) {
        return std::nullopt;
    }
    std::ifstream In(OutputDirectory / Utf8ToPath(*CookedPath).filename(), std::ios::binary);
    std::array<char, sizeof(asset::AssetContainerHeader)> HeaderText{};
    if (!In.read(HeaderText.data(), HeaderText.size())) {
        return std::nullopt;
    }
    const auto HeaderBytes = std::bit_cast<std::array<u8, sizeof(asset::AssetContainerHeader)>>(HeaderText);
    const std::optional<asset::AssetContainerHeader> Header = core::ReadPod<asset::AssetContainerHeader>(HeaderBytes);
    if (!Header || Header->Kind != Kind || Header->SourceHashHigh != SourceHash.High ||
        Header->SourceHashLow != SourceHash.Low) {
        return std::nullopt;
    }
    return *CookedPath;
}

}  // namespace plana::cooker
