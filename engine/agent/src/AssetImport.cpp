#include "plana/agent/AssetImport.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/AssetCooking.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr std::string_view GamePrefix = "game://";

struct ImportKindFiles {
    AssetImportKind Kind;
    std::string_view Name;
    std::span<const std::string_view> Extensions;
    // Of the game's content; the first one is the usual place.
    std::span<const std::string_view> Folders;
};

constexpr std::array<std::string_view, 6> ImageExtensions = {".png", ".jpg", ".jpeg", ".tga", ".hdr", ".ies"};
constexpr std::array<std::string_view, 3> SoundExtensions = {".wav", ".mp3", ".flac"};
constexpr std::array<std::string_view, 4> VideoExtensions = {".mp4", ".mov", ".webm", ".mkv"};
constexpr std::array<std::string_view, 1> ModelFolders = {"models"};
constexpr std::array<std::string_view, 5> ImageFolders = {"materials", "ui", "particles", "skies", "lights"};
constexpr std::array<std::string_view, 2> SoundFolders = {"audio", "music"};
constexpr std::array<std::string_view, 1> VideoFolders = {"videos"};

constexpr std::array ImportKinds = {
    ImportKindFiles{
        .Kind = AssetImportKind::Model,
        .Name = "model",
        .Extensions = runtime::ModelExtensions,
        .Folders = ModelFolders
    },
    ImportKindFiles{
        .Kind = AssetImportKind::Image,
        .Name = "image",
        .Extensions = ImageExtensions,
        .Folders = ImageFolders
    },
    ImportKindFiles{
        .Kind = AssetImportKind::Sound,
        .Name = "sound",
        .Extensions = SoundExtensions,
        .Folders = SoundFolders
    },
    ImportKindFiles{
        .Kind = AssetImportKind::Video,
        .Name = "video",
        .Extensions = VideoExtensions,
        .Folders = VideoFolders
    },
};

[[nodiscard]] const ImportKindFiles& FilesOf(AssetImportKind Kind) noexcept {
    return *std::ranges::find(ImportKinds, Kind, &ImportKindFiles::Kind);
}

[[nodiscard]] bool IsNameCharacter(char Character) noexcept {
    return core::IsAsciiLower(Character) || core::IsAsciiDigit(Character) || Character == '_' || Character == '-';
}

[[nodiscard]] core::Result<void> CheckImportTarget(std::string_view Target, AssetImportKind Kind) {
    const std::span<const std::string_view> Folders = ListAssetImportFolders(Kind);
    std::string FolderList;
    for (const std::string_view Folder : Folders) {
        FolderList += FolderList.empty() ? "" : ", ";
        FolderList += Folder;
    }
    const auto Refuse = [&](std::string_view Why) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "target '{}' {}: give 'game://<folder>/<name>' without an extension, the folder one of {} for {} "
                "files and the name of lower-case letters, digits, '_' and '-'",
                Target,
                Why,
                FolderList,
                AssetImportKindName(Kind)
            )
        );
    };
    if (!Target.starts_with(GamePrefix)) {
        return Refuse("is not a game:// path");
    }
    const std::string_view Rest = Target.substr(GamePrefix.size());
    const usize Slash = Rest.find('/');
    if (Slash == std::string_view::npos || Slash + 1u == Rest.size()) {
        return Refuse("has no name after the folder");
    }
    if (std::ranges::find(Folders, Rest.substr(0, Slash)) == Folders.end()) {
        return Refuse("is not in a folder for this kind of file");
    }
    usize SegmentLength = 0;
    for (const char Character : Rest) {
        if (Character == '/') {
            if (SegmentLength == 0) {
                return Refuse("has an empty folder name");
            }
            SegmentLength = 0;
        } else if (!IsNameCharacter(Character)) {
            return Refuse("has a character other than a-z, 0-9, '_', '-' and '/'");
        } else {
            ++SegmentLength;
        }
    }
    if (SegmentLength == 0) {
        return Refuse("ends with '/'");
    }
    return {};
}

[[nodiscard]] std::string LastSegment(std::string_view Path) {
    const usize Slash = Path.rfind('/');
    return std::string(Slash == std::string_view::npos ? Path : Path.substr(Slash + 1u));
}

[[nodiscard]] core::Result<core::Json> WaitForReport(core::Result<runtime::CookProcess> Cook) {
    if (!Cook) {
        return core::Fail(std::move(Cook).error());
    }
    std::optional<core::Result<core::Json>> Report = Cook->TryGetReport();
    while (!Report.has_value()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        Report = Cook->TryGetReport();
    }
    return *std::move(Report);
}

// The image files an .fbx needs. Their paths are those of the computer that saved it, so all go into one folder.
[[nodiscard]] core::Result<std::vector<std::filesystem::path>> ListFbxTextures(const std::filesystem::path& Source) {
    const core::Result<core::Json> Report = WaitForReport(runtime::CookProcess::StartFbxTextureList(Source));
    if (!Report) {
        return core::Fail(Report.error());
    }
    std::vector<std::filesystem::path> Files;
    for (const core::Json& File : (*Report)["found"].Elements()) {
        if (const std::string* const Path = File.AsString()) {
            Files.push_back(platform::Utf8ToPath(*Path));
        }
    }
    for (const core::Json& File : (*Report)["missing"].Elements()) {
        if (const std::string* const Name = File.AsString()) {
            PLANA_LOG_WARN(
                "'{}' names the image '{}', which is neither beside it nor in it: put the image beside the .fbx and "
                "import again, or export the .fbx with its textures embedded",
                platform::PathToUtf8(Source),
                *Name
            );
        }
    }
    return Files;
}

[[nodiscard]] core::Json MakeModelPrefab(
    std::string_view Name,
    std::string_view Key,
    const asset::CookedModelEntry& Model
) {
    const core::Json Root{{"name", Name}, {"components", MakeModelComponents(Key, Model)}};
    return core::Json{
        {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", Name},
        {"entities", core::Json::MakeArray({Root})},
    };
}

class ImportRollback {
public:
    ImportRollback() = default;
    ImportRollback(const ImportRollback&) = delete;
    ImportRollback& operator=(const ImportRollback&) = delete;
    ~ImportRollback() {
        if (Committed) {
            return;
        }
        std::error_code Error;
        for (const std::filesystem::path& Path : Written | std::views::reverse) {
            std::filesystem::remove(Path, Error);
        }
        for (const auto& [Path, Before] : Overwritten) {
            if (const core::Result<void> Restored = platform::WriteFileAtomic(Path, Before); !Restored) {
                PLANA_LOG_ERROR(
                    "A failed import left '{}' changed: {}",
                    platform::PathToUtf8(Path),
                    Restored.error().Message
                );
            }
        }
    }

    void RemoveOnFailure(std::filesystem::path Path) {
        Written.push_back(std::move(Path));
    }
    [[nodiscard]] core::Result<void> RestoreOnFailure(std::filesystem::path Path) {
        std::error_code Error;
        if (!std::filesystem::exists(Path, Error)) {
            RemoveOnFailure(std::move(Path));
            return {};
        }
        core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Path);
        if (!Bytes) {
            return core::Fail(std::move(Bytes).error());
        }
        Overwritten.emplace_back(std::move(Path), *std::move(Bytes));
        return {};
    }
    void Commit() noexcept {
        Committed = true;
    }

private:
    std::vector<std::filesystem::path> Written;
    std::vector<std::pair<std::filesystem::path, std::vector<u8>>> Overwritten;
    bool Committed = false;
};

struct AssetImportJob {
    AssetImportKind Kind{};
    std::string SourcePath;
    bool Replaces = false;
    std::string Key;
    std::filesystem::path AssetPhysical;
    std::filesystem::path CookedManifest;
    std::string PrefabPath;
    // None for a file that is in the game's content already.
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> Copies;
};

// The prefab of the model named ModelTarget has the same folders and name below prefabs/.
[[nodiscard]] std::string PrefabPathOf(std::string_view ModelTarget) {
    std::string_view Below = ModelTarget.substr(GamePrefix.size());
    if (constexpr std::string_view Models = "models/"; Below.starts_with(Models)) {
        Below.remove_prefix(Models.size());
    }
    // A model with files of its own is in a folder of its name.
    const std::string Name = LastSegment(Below);
    if (Below.ends_with(std::format("{0}/{0}", Name))) {
        Below.remove_suffix(Name.size() + 1u);
    }
    return std::format("game://prefabs/{}{}", Below, core::PrefabFileSuffix);
}

core::Result<AssetImportJob> PlanAssetImport(platform::VirtualFileSystem& Vfs, const AssetImportParams& Params) {
    const std::filesystem::path Source = platform::Utf8ToPath(Params.SourcePath);
    std::error_code Error;
    if (!Source.is_absolute() || !std::filesystem::is_regular_file(Source, Error)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("'{}' is not a file (source_path must be an absolute path)", Params.SourcePath)
        );
    }
    AssetImportJob Job;
    Job.SourcePath = Params.SourcePath;
    Job.Replaces = Params.Replace;
    const std::string Extension = core::ToLowerAscii(platform::PathToUtf8(Source.extension()));
    const std::optional<AssetImportKind> Found = FindAssetImportKind(Extension);
    if (!Found.has_value()) {
        return core::Fail(core::ErrorCode::Unsupported, ExplainRefusedImport(Extension));
    }
    const AssetImportKind Kind = *Found;
    Job.Kind = Kind;
    const std::string ManifestPhysical = Vfs.ResolveMountedWritePath(runtime::GameAssetManifestPath);
    if (ManifestPhysical.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "no game content is open: asset_import writes into a game's content (game://), so open the Editor from a "
            "game project"
        );
    }
    Job.CookedManifest = platform::Utf8ToPath(ManifestPhysical);
    if (std::optional<std::string> InGame = Vfs.FindContentPath(Params.SourcePath);
        InGame.has_value() && InGame->starts_with(GamePrefix)) {
        // The file is the game's already: only its cook and its prefab are missing.
        Job.Key = *std::move(InGame);
        Job.AssetPhysical = Source;
        if (!runtime::IsCookedGameFile(std::string_view(Job.Key).substr(GamePrefix.size()))) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' is in a folder whose files are not cooked", Params.SourcePath)
            );
        }
        if (Kind == AssetImportKind::Model) {
            Job.PrefabPath = PrefabPathOf(Job.Key.substr(0, Job.Key.rfind('.')));
        }
        return Job;
    }
    const std::string Target = Params.Target.empty() ? MakeDefaultImportTarget(Params.SourcePath, Kind) : Params.Target;
    if (core::Result<void> Checked = CheckImportTarget(Target, Kind); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    Job.Key = MakeImportedAssetPath(Params.SourcePath, Target);
    Job.AssetPhysical = platform::Utf8ToPath(Vfs.ResolveMountedWritePath(Job.Key));

    Job.Copies.emplace_back(Source, Job.AssetPhysical);
    if (Extension == ".fbx") {
        const core::Result<std::vector<std::filesystem::path>> Textures = ListFbxTextures(Source);
        if (!Textures) {
            return core::Fail(Textures.error());
        }
        const std::filesystem::path TextureFolder = Job.AssetPhysical.parent_path() / "textures";
        for (const std::filesystem::path& Texture : *Textures) {
            Job.Copies.emplace_back(Texture, TextureFolder / Texture.filename());
        }
    }
    if (Extension == ".gltf") {
        core::Result<std::vector<std::string>> Companions = ListGltfCompanions(Source);
        if (!Companions) {
            return core::Fail(std::move(Companions).error());
        }
        const std::filesystem::path TargetFolder = Job.AssetPhysical.parent_path();
        for (const std::string& Companion : *Companions) {
            const std::filesystem::path Relative = platform::Utf8ToPath(Companion);
            Job.Copies.emplace_back(Source.parent_path() / Relative, TargetFolder / Relative);
        }
    }
    if (Kind == AssetImportKind::Model) {
        Job.PrefabPath = PrefabPathOf(Target);
    }
    return Job;
}

// Every missing and every taken file at once, so a person need not try again for each.
core::Result<void> CheckImportFiles(const AssetImportJob& Job) {
    std::error_code Error;
    std::string Missing;
    std::string Taken;
    for (const auto& [From, To] : Job.Copies) {
        if (!std::filesystem::is_regular_file(From, Error)) {
            Missing += std::format("{}'{}'", Missing.empty() ? "" : ", ", platform::PathToUtf8(From));
        }
        if (std::filesystem::exists(To, Error)) {
            Taken += std::format("{}'{}'", Taken.empty() ? "" : ", ", platform::PathToUtf8(To));
        }
    }
    if (!Missing.empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("'{}' names files that are not there: {}", Job.SourcePath, Missing)
        );
    }
    if (!Taken.empty() && !Job.Replaces) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("{} already exists; pick another target name, or replace it", Taken)
        );
    }
    return {};
}

core::Result<core::Json> CopyImportFiles(const AssetImportJob& Job, ImportRollback& Rollback) {
    std::error_code Error;
    core::Json Files = core::Json::MakeArray();
    for (const auto& [From, To] : Job.Copies) {
        if (core::Result<void> Noted = Rollback.RestoreOnFailure(To); !Noted) {
            return core::Fail(std::move(Noted).error());
        }
        std::filesystem::create_directories(To.parent_path(), Error);
        if (!std::filesystem::copy_file(From, To, std::filesystem::copy_options::overwrite_existing, Error)) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format(
                    "could not copy '{}' to '{}': {}",
                    platform::PathToUtf8(From),
                    platform::PathToUtf8(To),
                    Error.message()
                )
            );
        }
        Files.PushBack(platform::PathToUtf8(To));
    }
    return Files;
}

void WarnOfMissingHumanoidBones(const AssetImportJob& Job, const core::Json& Cooked) {
    const core::Json* const Humanoids = Cooked.Find("humanoids");
    if (Humanoids == nullptr) {
        return;
    }
    for (const core::Json& Humanoid : Humanoids->Elements()) {
        std::string Names;
        for (const core::Json& Bone : Humanoid["missing_required_bones"].Elements()) {
            if (const std::string* const Name = Bone.AsString()) {
                Names += std::format("{}{}", Names.empty() ? "" : ", ", *Name);
            }
        }
        if (!Names.empty()) {
            PLANA_LOG_WARN(
                "'{}' has no bone found for {}, so humanoid clips do not play right on it. If it is a person, name "
                "its bones with humanoid_save, or in {}.cook.json: {{\"humanoid_bones\": {{\"leftHand\": "
                "\"<joint>\"}}}}",
                Job.Key,
                Names,
                Job.Key
            );
        }
    }
}

// Writes the model's prefab unless there is one, which a person may have changed.
core::Result<void> WriteModelPrefab(
    const AssetImportJob& Job,
    runtime::Runtime& TargetRuntime,
    ImportRollback& Rollback
) {
    platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    if (Vfs.Exists(Job.PrefabPath)) {
        return {};
    }
    const asset::CookedModelEntry* const Model = TargetRuntime.GetAssetManager().FindCookedModel(Job.Key);
    std::string Name = LastSegment(Job.PrefabPath);
    Name.resize(Name.size() - core::PrefabFileSuffix.size());
    const core::Json Prefab = MakeModelPrefab(Name, Job.Key, Model != nullptr ? *Model : asset::CookedModelEntry{});
    Rollback.RemoveOnFailure(platform::Utf8ToPath(Vfs.ResolveMountedWritePath(Job.PrefabPath)));
    if (core::Result<void> Saved = Vfs.WriteTextAtomic(Job.PrefabPath, core::ToCanonicalJsonText(Prefab)); !Saved) {
        return core::Fail(std::move(Saved).error().WithContext("prefab"));
    }
    world::World& WorldRef = TargetRuntime.GetWorld();
    if (const auto ReadBack =
            WorldRef.GetPrefabs().GetOrLoad(WorldRef, core::PrefabPath(core::PathText{Job.PrefabPath}));
        !ReadBack) {
        return core::Fail(ReadBack.error().WithContext("the new prefab does not read back, so nothing was imported"));
    }
    return {};
}

}  // namespace

struct AssetImport::State {
    runtime::Runtime& TargetRuntime;
    AssetImportJob Job;
    ImportRollback Rollback{};
    core::Json Files = core::Json::MakeArray();
    std::optional<runtime::CookProcess> Cook{};

    // Loads what the cooker made and writes the prefab.
    [[nodiscard]] core::Result<core::Json> Finish(core::Json Cooked) {
        if (core::Result<void> Loaded = TargetRuntime.LoadAssetManifest(runtime::GameAssetManifestPath); !Loaded) {
            return core::Fail(std::move(Loaded).error().WithContext("the cooked asset does not load"));
        }
        core::Json Result{
            {"kind", AssetImportKindName(Job.Kind)},
            {"asset", Job.Key},
            {"files", Files},
        };
        // A file of motion alone has nothing to place in a scene.
        if (!Job.PrefabPath.empty() && Cooked["meshes_cooked"].AsU64().value_or(0) > 0) {
            if (core::Result<void> Prefab = WriteModelPrefab(Job, TargetRuntime, Rollback); !Prefab) {
                return core::Fail(std::move(Prefab).error());
            }
            Result["prefab"] = Job.PrefabPath;
        }
        WarnOfMissingHumanoidBones(Job, Cooked);
        Result["cooked"] = std::move(Cooked);
        Rollback.Commit();
        PLANA_LOG_INFO("Imported '{}' as {}", Job.SourcePath, Job.Key);
        return Result;
    }
};

AssetImport::AssetImport(std::unique_ptr<State> InSelf)
    : Self(std::move(InSelf)) {}
AssetImport::AssetImport(AssetImport&&) noexcept = default;
AssetImport& AssetImport::operator=(AssetImport&&) noexcept = default;
AssetImport::~AssetImport() = default;

core::Result<AssetImport> AssetImport::Start(runtime::Runtime& TargetRuntime, const AssetImportParams& Params) {
    core::Result<AssetImportJob> Planned = PlanAssetImport(TargetRuntime.GetVfs(), Params);
    if (!Planned) {
        return core::Fail(std::move(Planned).error());
    }
    if (core::Result<void> Checked = CheckImportFiles(*Planned); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    auto Self = std::make_unique<State>(TargetRuntime, *std::move(Planned));
    if (core::Result<void> Noted = Self->Rollback.RestoreOnFailure(Self->Job.CookedManifest); !Noted) {
        return core::Fail(std::move(Noted).error());
    }
    core::Result<core::Json> Files = CopyImportFiles(Self->Job, Self->Rollback);
    if (!Files) {
        return core::Fail(std::move(Files).error());
    }
    Self->Files = *std::move(Files);
    core::Result<runtime::CookProcess> Cook =
        runtime::CookProcess::Start(Self->Job.AssetPhysical, Self->Job.CookedManifest.parent_path(), Self->Job.Key);
    if (!Cook) {
        return core::Fail(std::move(Cook).error());
    }
    Self->Cook.emplace(*std::move(Cook));
    return AssetImport(std::move(Self));
}

std::optional<core::Result<core::Json>> AssetImport::TryFinish() {
    std::optional<core::Result<core::Json>> Report = Self->Cook.has_value() ? Self->Cook->TryGetReport() : std::nullopt;
    if (!Report.has_value()) {
        return std::nullopt;
    }
    return *Report ? Self->Finish(**std::move(Report)) : core::Fail(std::move(*Report).error());
}

const core::TypeDescriptor& AssetImportParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AssetImportParams>()
            .Field("SourcePath", &AssetImportParams::SourcePath)
            .Required()
            .Describe(
                "Absolute path of the file on this computer (.gltf/.glb/.vrm/.fbx, .png/.jpg/.jpeg/.tga/.hdr/.ies, "
                ".wav/.mp3/.flac, .mp4/.mov/.webm/.mkv). One inside the game's content is not copied"
            )
            .Field("Target", &AssetImportParams::Target)
            .Describe(
                "game://<folder>/<name> without an extension (folders: models; materials, ui, particles, "
                "skies or lights for images; audio or music for sounds; videos); default: the usual folder and the "
                "file name"
            )
            .Field("Replace", &AssetImportParams::Replace)
            .Describe("Overwrite the files of an earlier import; the model's prefab stays as it is")
            .Build();
    return Descriptor;
}

std::optional<AssetImportKind> FindAssetImportKind(std::string_view Extension) {
    const std::string Lower = core::ToLowerAscii(Extension);
    const auto Found = std::ranges::find_if(ImportKinds, [&Lower](const ImportKindFiles& Files) {
        return std::ranges::contains(Files.Extensions, Lower);
    });
    return Found != ImportKinds.end() ? std::optional(Found->Kind) : std::nullopt;
}

std::string ExplainRefusedImport(std::string_view Extension) {
    const std::string Lower = core::ToLowerAscii(Extension);
    std::string Hint;
    if (Lower == ".obj" || Lower == ".blend" || Lower == ".dae") {
        Hint = " Export it from Blender (or your DCC tool) as glTF Binary (.glb).";
    } else if (Lower == ".ogg") {
        Hint = " The runtime does not play OGG files; convert it to WAV, MP3 or FLAC.";
    } else if (Lower == ".pmx" || Lower == ".vmd") {
        Hint = " Convert PMX models with scripts/content/convert_pmx_to_gltf.py first.";
    }
    std::string Taken;
    for (const ImportKindFiles& Files : ImportKinds) {
        Taken += std::format("{}{}s ", Taken.empty() ? "" : ", ", Files.Name);
        for (const std::string_view Known : Files.Extensions) {
            Taken += std::format("{}{}", Known == Files.Extensions.front() ? "" : "/", Known);
        }
    }
    return std::format(
        "'{}' files are not imported; these are: {}.{}",
        Extension.empty() ? std::string_view("(no extension)") : Extension,
        Taken,
        Hint
    );
}

std::string ListAssetImportExtensions() {
    std::string All;
    for (const ImportKindFiles& Files : ImportKinds) {
        for (const std::string_view Extension : Files.Extensions) {
            All += std::format("{}{}", All.empty() ? "" : ";", Extension.substr(1u));
        }
    }
    return All;
}

std::string MakeImportedAssetPath(std::string_view SourcePath, std::string_view Target) {
    const std::string Extension =
        core::ToLowerAscii(platform::PathToUtf8(platform::Utf8ToPath(SourcePath).extension()));
    // The files these name go beside them, in a folder of their own.
    const bool HasCompanions = Extension == ".gltf" || Extension == ".fbx";
    return HasCompanions ? std::format("{}/{}{}", Target, LastSegment(Target), Extension)
                         : std::format("{}{}", Target, Extension);
}

core::Result<std::vector<std::string>> ListGltfCompanions(const std::filesystem::path& Source) {
    core::Result<std::vector<std::string>> Files = runtime::ListGltfFiles(Source);
    if (!Files) {
        return Files;
    }
    std::string Outside;
    for (const std::string& File : *Files) {
        const std::filesystem::path RelativePath = platform::Utf8ToPath(File);
        const bool LeavesFolder = std::ranges::contains(RelativePath, std::filesystem::path(".."));
        if (RelativePath.is_absolute() || RelativePath.has_root_name() || LeavesFolder || File.contains("://")) {
            Outside += std::format("{}'{}'", Outside.empty() ? "" : ", ", File);
        }
    }
    if (!Outside.empty()) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            std::format(
                "the .gltf names {} outside its own folder; export it as .glb (one file) or keep its files beside or "
                "below it",
                Outside
            )
        );
    }
    return Files;
}

std::span<const std::string_view> ListAssetImportFolders(AssetImportKind Kind) noexcept {
    return FilesOf(Kind).Folders;
}

core::Json MakeModelComponents(std::string_view Key, const asset::CookedModelEntry& Model) {
    core::Json Components{
        {"Transform", core::Json::MakeObject()},
        {"Mesh", {{"mesh_asset_path", Key}}},
    };
    if (Model.SkeletonLogicalPath.empty()) {
        Components["Collider"] = core::Json{{"shape", "StaticTriangleMesh"}, {"mesh_asset_path", Key}};
        return Components;
    }
    // The skeleton leads to the humanoid avatar cooked with it.
    Components["SkinnedMesh"] = core::Json{{"skeleton_asset_path", Model.SkeletonLogicalPath}};
    Components["Animator"] = core::Json::MakeObject();
    if (!Model.AnimationLogicalPaths.empty()) {
        Components["AnimationClipPlayer"] = core::Json{{"clip_asset_path", Model.AnimationLogicalPaths.front()}};
    }
    return Components;
}

std::string_view AssetImportKindName(AssetImportKind Kind) noexcept {
    return FilesOf(Kind).Name;
}

std::string MakeDefaultImportTarget(std::string_view SourcePath, AssetImportKind Kind) {
    const std::string Stem = platform::PathToUtf8(platform::Utf8ToPath(SourcePath).stem());
    std::string Name;
    for (const char Character : core::ToLowerAscii(Stem)) {
        const char Committed = IsNameCharacter(Character) ? Character : '_';
        if (Committed != '_' || (!Name.empty() && Name.back() != '_')) {
            Name.push_back(Committed);
        }
    }
    while (!Name.empty() && Name.back() == '_') {
        Name.pop_back();
    }
    if (Name.empty()) {
        Name = "imported";
    }
    const std::string Path = core::ToLowerAscii(SourcePath);
    std::string_view Folder = ListAssetImportFolders(Kind).front();
    if (Path.ends_with(".hdr")) {
        Folder = "skies";
    } else if (Path.ends_with(".ies")) {
        Folder = "lights";
    }
    return std::format("{}{}/{}", GamePrefix, Folder, Name);
}

}  // namespace plana::agent
