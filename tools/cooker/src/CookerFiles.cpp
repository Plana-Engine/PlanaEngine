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

// In the temporary folder: everything inside a cooked directory ships with the game.
[[nodiscard]] std::filesystem::path WaitingEntriesFolder(const std::filesystem::path& OutputDirectory) {
    std::error_code Ec;
    const std::string Directory = PathToUtf8(std::filesystem::weakly_canonical(OutputDirectory, Ec));
    return std::filesystem::temp_directory_path(Ec) / std::format("plana_cook_{:016x}", core::HashString64(Directory));
}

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

void AddEntries(core::Json& Manifest, const core::Json& Entries) {
    for (const auto& [ModelKey, Model] : Entries["models"].Members()) {
        EraseAssetsOfModel(Manifest, ModelKey);
    }
    for (const std::string_view Section : {std::string_view("assets"), std::string_view("models")}) {
        for (const auto& [Key, Entry] : Entries[Section].Members()) {
            Manifest[Section][Key] = Entry;
        }
    }
}

[[nodiscard]] std::vector<std::filesystem::path> ListWaitingEntries(const std::filesystem::path& Folder) {
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> Found;
    std::error_code Ec;
    for (const std::filesystem::directory_entry& File : std::filesystem::directory_iterator(Folder, Ec)) {
        if (File.path().extension() == ".json") {
            Found.emplace_back(File.last_write_time(Ec), File.path());
        }
    }
    std::ranges::sort(Found);
    std::vector<std::filesystem::path> Files;
    Files.reserve(Found.size());
    for (auto& [WriteTime, File] : Found) {
        Files.push_back(std::move(File));
    }
    return Files;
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

core::Result<void> AddToManifest(const std::filesystem::path& OutputDirectory, const core::Json& Entries) {
    // The build runs one cooker process per file, all adding to one manifest. Whichever gets the lock adds what every
    // process has waiting, so that a large manifest is written a few times instead of once per file.
    const std::filesystem::path Folder = WaitingEntriesFolder(OutputDirectory);
    const std::filesystem::path Mine = Folder / (core::Uuid::NewRandom().ToString() + ".json");
    if (core::Result<void> Written = WriteFileAtomic(Mine, core::TextBytes(core::ToCanonicalJsonText(Entries)));
        !Written) {
        return core::Fail(Written.error().WithContext("failed writing the entries for the manifest"));
    }
    std::error_code Ec;
    const auto GiveUp = [&](const core::Error& Error, std::string_view Context) {
        std::filesystem::remove(Mine, Ec);
        return core::Fail(Error.WithContext(Context));
    };
    const core::Result<platform::ExclusiveFileLock> Lock =
        platform::ExclusiveFileLock::Acquire(Folder / "manifest.lock");
    if (!Lock) {
        return GiveUp(Lock.error(), "failed locking manifest");
    }
    if (!std::filesystem::exists(Mine, Ec)) {
        return {};
    }
    const std::filesystem::path ManifestFile = ManifestPathIn(OutputDirectory);
    core::Result<core::Json> Manifest = LoadManifest(ManifestFile);
    if (!Manifest) {
        return GiveUp(Manifest.error(), "failed reading manifest");
    }
    const std::vector<std::filesystem::path> Waiting = ListWaitingEntries(Folder);
    for (const std::filesystem::path& File : Waiting) {
        const core::Result<std::string> Text = platform::ReadFileText(File);
        if (!Text) {
            return GiveUp(Text.error(), "failed reading the entries for the manifest");
        }
        const core::Result<core::Json> Added = core::Json::Parse(*Text);
        if (!Added) {
            return GiveUp(Added.error(), std::format("'{}' is not valid JSON", PathToUtf8(File)));
        }
        AddEntries(*Manifest, *Added);
    }
    const std::string NewText = core::ToCanonicalJsonText(*Manifest);
    // A running engine reads the manifest again whenever the file changes.
    const core::Result<std::string> Current = platform::ReadFileText(ManifestFile);
    if (!Current || *Current != NewText) {
        if (core::Result<void> Written = WriteFileAtomic(ManifestFile, core::TextBytes(NewText)); !Written) {
            return GiveUp(Written.error(), "failed writing manifest");
        }
    }
    for (const std::filesystem::path& File : Waiting) {
        std::filesystem::remove(File, Ec);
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
    core::Json Entries;
    Entries["assets"][std::string(LogicalKey)] = ManifestAssetEntry(ContentHash, Kind);
    if (const core::Result<void> Added = AddToManifest(OutputDirectory, Entries); !Added) {
        return core::Fail(Added.error());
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
    const std::string* CookedPath = (*Manifest)["assets"][std::string(Key)]["cooked_path"].AsString();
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
