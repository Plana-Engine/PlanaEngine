#include "CookerFiles.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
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

constexpr std::string_view SidecarSuffix = ".cook.json";

using FileClock = std::filesystem::file_time_type::clock;

// The time of a cooked file that the manifest does not list says when it was last needed.
bool MarkAsNeededNow(const std::filesystem::path& File) {
    std::error_code Ec;
    std::filesystem::last_write_time(File, FileClock::now(), Ec);
    return !Ec;
}

[[nodiscard]] bool IsOlderThan(const std::filesystem::path& File, FileClock::duration Age) {
    std::error_code Ec;
    const std::filesystem::file_time_type Time = std::filesystem::last_write_time(File, Ec);
    return !Ec && FileClock::now() - Time > Age;
}

// "<content hash>.passet", also with what WriteFileAtomic adds until such a file is whole.
[[nodiscard]] bool IsNameOfCookedFile(std::string_view Name) {
    constexpr usize HashLength = 36;
    return Name.size() > HashLength && Name.substr(HashLength).starts_with(".passet") &&
        core::Uuid::Parse(Name.substr(0, HashLength)).has_value();
}

// For the holder of the manifest's lock. A file that is in use on Windows stays until the next time.
void RemoveOldUnlistedFiles(const std::filesystem::path& OutputDirectory, const std::set<std::string>& Listed) {
    std::vector<std::filesystem::path> Old;
    std::error_code Ec;
    for (std::filesystem::directory_iterator It(OutputDirectory, Ec), End; !Ec && It != End; It.increment(Ec)) {
        const std::string Name = PathToUtf8(It->path().filename());
        if (IsNameOfCookedFile(Name) && !Listed.contains("cooked/" + Name) && IsOlderThan(It->path(), MinUnlistedAge)) {
            Old.push_back(It->path());
        }
    }
    u32 RemovedCount = 0;
    for (const std::filesystem::path& File : Old) {
        std::error_code RemoveEc;
        RemovedCount += std::filesystem::remove(File, RemoveEc) ? 1u : 0u;
    }
    if (RemovedCount > 0) {
        PLANA_LOG_INFO("Removed {} old cooked files from {}", RemovedCount, PathToUtf8(OutputDirectory));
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
    Source += SidecarSuffix;
    return Source;
}

core::Result<std::optional<std::string>> ReadSidecarOf(const std::filesystem::path& Source) {
    std::error_code Ec;
    for (const std::filesystem::directory_entry& Entry :
         std::filesystem::directory_iterator(Source.has_parent_path() ? Source.parent_path() : ".", Ec)) {
        const std::string File = PathToUtf8(Entry.path().filename());
        if (!File.ends_with(SidecarSuffix)) {
            continue;
        }
        const std::string Described = File.substr(0, File.size() - SidecarSuffix.size());
        if (!std::filesystem::exists(Entry.path().parent_path() / Utf8ToPath(Described), Ec)) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format(
                    "'{}' describes the file '{}', which is not beside it. Name it after the whole file, such as "
                    "hero.glb{} (scripts/content/migrate_scenes.py renames old ones)",
                    PathToUtf8(Entry.path()),
                    Described,
                    SidecarSuffix
                )
            );
        }
    }
    const std::filesystem::path Sidecar = SidecarPathOf(Source);
    if (!std::filesystem::exists(Sidecar, Ec)) {
        return std::nullopt;
    }
    core::Result<std::string> Text = platform::ReadFileText(Sidecar);
    if (!Text) {
        return core::Fail(std::move(Text).error());
    }
    return *std::move(Text);
}

std::string CookedMeshKey(std::string_view ModelPrefix, usize MeshIndex) {
    return std::format("{}/mesh_{}", ModelPrefix, MeshIndex);
}

std::filesystem::path ManifestLockFile(const std::filesystem::path& OutputDirectory) {
    // In the temporary folder: everything inside a cooked directory ships with the game.
    std::error_code Ec;
    const std::string Directory = PathToUtf8(std::filesystem::weakly_canonical(OutputDirectory, Ec));
    return std::filesystem::temp_directory_path(Ec) /
        std::format("plana_cook_{:016x}.lock", core::HashString64(Directory));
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
        if (!IsOlderThan(PhysicalOut, MinUnlistedAge / 2)) {
            return CookedFileWrite::SkippedUpToDate;
        }
        // Another cooker could be about to remove it.
        const core::Result<platform::ExclusiveFileLock> Lock =
            platform::ExclusiveFileLock::Acquire(ManifestLockFile(OutputDirectory));
        if (!Lock) {
            return core::Fail(Lock.error().WithContext("failed locking manifest"));
        }
        if (MarkAsNeededNow(PhysicalOut)) {
            return CookedFileWrite::SkippedUpToDate;
        }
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

std::set<std::string> ListCookedPaths(const core::Json& Manifest) {
    std::set<std::string> Paths;
    if (const core::Json* const Assets = Manifest.Find("Assets"); Assets != nullptr) {
        for (const auto& [Key, Asset] : Assets->Members()) {
            Paths.insert(CookedPathOf(Asset));
        }
    }
    return Paths;
}

core::Result<void> UpdateManifest(
    const std::filesystem::path& OutputDirectory,
    const std::function<void(core::Json& Manifest)>& Change
) {
    // The build cooks files in parallel, one cooker process each, and all of them add to one manifest.
    const std::filesystem::path LockFile = ManifestLockFile(OutputDirectory);
    const core::Result<platform::ExclusiveFileLock> Lock = platform::ExclusiveFileLock::Acquire(LockFile);
    if (!Lock) {
        return core::Fail(Lock.error().WithContext("failed locking manifest"));
    }
    const std::filesystem::path ManifestFile = ManifestPathIn(OutputDirectory);
    core::Result<core::Json> Manifest = LoadManifest(ManifestFile);
    if (!Manifest) {
        return core::Fail(Manifest.error().WithContext("failed reading manifest"));
    }
    const std::set<std::string> ListedBefore = ListCookedPaths(*Manifest);
    Change(*Manifest);
    const std::string Text = core::ToCanonicalJsonText(*Manifest);
    // A running engine reads the manifest again whenever the file changes.
    const core::Result<std::vector<u8>> Current = platform::ReadFileBytes(ManifestFile);
    if (!Current || !std::ranges::equal(*Current, core::TextBytes(Text))) {
        if (core::Result<void> Written = WriteFileAtomic(ManifestFile, core::TextBytes(Text)); !Written) {
            return core::Fail(Written.error().WithContext("failed writing manifest"));
        }
    }

    const std::set<std::string> Listed = ListCookedPaths(*Manifest);
    for (const std::string& Path : ListedBefore) {
        if (!Listed.contains(Path)) {
            MarkAsNeededNow(OutputDirectory / Utf8ToPath(Path).filename());
        }
    }
    // The time of the lock file says when old files were last removed.
    if (IsOlderThan(LockFile, MinUnlistedAge) && MarkAsNeededNow(LockFile)) {
        RemoveOldUnlistedFiles(OutputDirectory, Listed);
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
