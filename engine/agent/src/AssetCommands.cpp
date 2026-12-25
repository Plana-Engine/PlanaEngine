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

#include "EditorCommandGroups.h"
#include "plana/agent/AssetImport.h"
#include "plana/agent/EditorCommandRegistry.h"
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
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr std::string_view GamePrefix = "game://";
constexpr std::array<std::string_view, 4> ImageExtensions = {".png", ".jpg", ".jpeg", ".tga"};
constexpr std::array<std::string_view, 3> SoundExtensions = {".wav", ".mp3", ".flac"};
constexpr std::array<std::string_view, 1> ModelFolders = {"models"};
constexpr std::array<std::string_view, 3> ImageFolders = {"materials", "ui", "particles"};
constexpr std::array<std::string_view, 2> SoundFolders = {"audio", "music"};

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

// The files a .gltf needs beside it.
[[nodiscard]] core::Result<std::vector<std::string>> ListGltfCompanions(const std::filesystem::path& Source) {
    core::Result<std::vector<std::string>> Files = runtime::ListGltfFiles(Source);
    if (!Files) {
        return Files;
    }
    for (const std::string& File : *Files) {
        const std::filesystem::path RelativePath = platform::Utf8ToPath(File);
        const bool LeavesFolder = std::ranges::any_of(RelativePath, [](const std::filesystem::path& Part) {
            return Part == "..";
        });
        if (RelativePath.is_absolute() || RelativePath.has_root_name() || LeavesFolder ||
            File.find("://") != std::string::npos) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                std::format(
                    "the .gltf names '{}' outside its own folder; export it as .glb (one file) or keep its files "
                    "beside or below it",
                    File
                )
            );
        }
    }
    return Files;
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

[[nodiscard]] core::Json MakeModelPrefab(std::string_view Name, std::string_view Key, bool Skinned) {
    core::Json Components{
        {"Transform", core::Json::MakeObject()},
        {"Mesh", {{"mesh_asset_path", Key}}},
    };
    if (Skinned) {
        // The skeleton leads to the humanoid avatar cooked with it.
        Components["SkinnedMesh"] = core::Json{{"skeleton_asset_path", std::format("{}/skeleton", Key)}};
        Components["Animator"] = core::Json::MakeObject();
    } else {
        Components["Collider"] = core::Json{{"shape", "StaticTriangleMesh"}, {"mesh_asset_path", Key}};
    }
    return core::Json{
        {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", Name},
        {"entities", core::Json::MakeArray({core::Json{{"name", Name}, {"components", std::move(Components)}}})},
    };
}

class ImportedFiles {
public:
    ImportedFiles() = default;
    ImportedFiles(const ImportedFiles&) = delete;
    ImportedFiles& operator=(const ImportedFiles&) = delete;
    ~ImportedFiles() {
        if (Kept) {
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

    void Add(std::filesystem::path Path) {
        Written.push_back(std::move(Path));
    }
    [[nodiscard]] core::Result<void> KeepContentOf(std::filesystem::path Path) {
        std::error_code Error;
        if (!std::filesystem::exists(Path, Error)) {
            Add(std::move(Path));
            return {};
        }
        core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Path);
        if (!Bytes) {
            return core::Fail(std::move(Bytes).error());
        }
        Overwritten.emplace_back(std::move(Path), *std::move(Bytes));
        return {};
    }
    void Keep() noexcept {
        Kept = true;
    }

private:
    std::vector<std::filesystem::path> Written;
    std::vector<std::pair<std::filesystem::path, std::vector<u8>>> Overwritten;
    bool Kept = false;
};

struct AssetImportJob {
    std::string SourcePath;
    std::string Extension;
    AssetImportKind Kind = AssetImportKind::Model;
    std::string Name;
    std::string Key;
    std::string ContentPath;
    std::string AssetPhysical;
    std::string CookedManifest;
    std::string PrefabPath;
    std::string PrefabPhysical;
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> Copies;
};

struct AssetImportParams {
    std::string SourcePath;
    std::string Target;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<AssetImportParams>()
                .Field("SourcePath", &AssetImportParams::SourcePath)
                .Required()
                .Describe(
                    "Absolute path of the file on this computer (.gltf/.glb/.vrm/.fbx, .png/.jpg/.jpeg/.tga, "
                    ".wav/.mp3/.flac)"
                )
                .Field("Target", &AssetImportParams::Target)
                .Describe(
                    "game://<folder>/<name> without an extension (folders: models; materials, ui or particles for "
                    "images; "
                    "audio or music for sounds); default: the first folder and the file name"
                )
                .Build();
        return Descriptor;
    }
};

struct ContentCheckParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentCheckParams>().Build();
        return Descriptor;
    }
};

struct ContentReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentReloadParams>().Build();
        return Descriptor;
    }
};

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
    Job.Extension = core::ToLowerAscii(platform::PathToUtf8(Source.extension()));
    const std::optional<AssetImportKind> Found = FindAssetImportKind(Job.Extension);
    if (!Found.has_value()) {
        return core::Fail(core::ErrorCode::Unsupported, ExplainRefusedImport(Job.Extension));
    }
    Job.Kind = *Found;
    const std::string Target =
        Params.Target.empty() ? MakeDefaultImportTarget(Params.SourcePath, Job.Kind) : Params.Target;
    if (core::Result<void> Checked = CheckImportTarget(Target, Job.Kind); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    Job.Name = LastSegment(Target);

    const bool HasCompanions = Job.Extension == ".gltf" || Job.Extension == ".fbx";
    const std::string AssetFile = HasCompanions ? std::format("{}/{}{}", Target, Job.Name, Job.Extension)
                                                : std::format("{}{}", Target, Job.Extension);
    Job.ContentPath = AssetFile.substr(GamePrefix.size());
    Job.Key = runtime::FindGameCookKey(Job.ContentPath).value_or(Target);
    Job.AssetPhysical = Vfs.ResolveMountedWritePath(AssetFile);
    Job.CookedManifest = Vfs.ResolveMountedWritePath(runtime::GameAssetManifestPath);
    if (Job.AssetPhysical.empty() || Job.CookedManifest.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "no game content is open: asset_import writes into a game's content (game://), so open the Editor from a "
            "game project"
        );
    }

    Job.Copies.emplace_back(Source, platform::Utf8ToPath(Job.AssetPhysical));
    if (Job.Extension == ".fbx") {
        const core::Result<std::vector<std::filesystem::path>> Textures = ListFbxTextures(Source);
        if (!Textures) {
            return core::Fail(Textures.error());
        }
        const std::filesystem::path TextureFolder = platform::Utf8ToPath(Job.AssetPhysical).parent_path() / "textures";
        for (const std::filesystem::path& Texture : *Textures) {
            Job.Copies.emplace_back(Texture, TextureFolder / Texture.filename());
        }
    }
    if (Job.Extension == ".gltf") {
        core::Result<std::vector<std::string>> Companions = ListGltfCompanions(Source);
        if (!Companions) {
            return core::Fail(std::move(Companions).error());
        }
        const std::filesystem::path TargetFolder = platform::Utf8ToPath(Job.AssetPhysical).parent_path();
        for (const std::string& Companion : *Companions) {
            const std::filesystem::path Relative = platform::Utf8ToPath(Companion);
            Job.Copies.emplace_back(Source.parent_path() / Relative, TargetFolder / Relative);
        }
    }
    if (Job.Kind == AssetImportKind::Model) {
        Job.PrefabPath = std::format("game://prefabs/{}{}", Job.Name, core::PrefabFileSuffix);
        Job.PrefabPhysical = Vfs.ResolveMountedWritePath(Job.PrefabPath);
    }
    return Job;
}

// Files that differ only in their extension (rock.png, rock.jpg, rock.material.json) are cooked under one key.
[[nodiscard]] std::vector<std::filesystem::path> ListFilesCookedAs(const AssetImportJob& Job) {
    const std::string ContentFolder = Job.ContentPath.substr(0, Job.ContentPath.rfind('/') + 1u);
    std::vector<std::filesystem::path> Files;
    std::error_code Error;
    for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(
             platform::Utf8ToPath(Job.AssetPhysical).parent_path(),
             std::filesystem::directory_options::skip_permission_denied,
             Error
         )) {
        if (runtime::FindGameCookKey(ContentFolder + platform::PathToUtf8(Entry.path().filename())) == Job.Key) {
            Files.push_back(Entry.path());
        }
    }
    return Files;
}

core::Result<void> CheckImportIsNew(const AssetImportJob& Job) {
    std::error_code Error;
    std::vector<std::filesystem::path> MustBeNew = ListFilesCookedAs(Job);
    for (const auto& [From, To] : Job.Copies) {
        if (!std::filesystem::is_regular_file(From, Error)) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("'{}' names '{}', which is not there", Job.SourcePath, platform::PathToUtf8(From))
            );
        }
        MustBeNew.push_back(To);
    }
    if (!Job.PrefabPhysical.empty()) {
        MustBeNew.emplace_back(platform::Utf8ToPath(Job.PrefabPhysical));
    }
    for (const std::filesystem::path& Path : MustBeNew) {
        if (std::filesystem::exists(Path, Error)) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format("'{}' already exists; pick another target name", platform::PathToUtf8(Path))
            );
        }
    }
    return {};
}

core::Result<core::Json> CopyImportFiles(const AssetImportJob& Job, ImportedFiles& Written) {
    std::error_code Error;
    core::Json Files = core::Json::MakeArray();
    for (const auto& [From, To] : Job.Copies) {
        std::filesystem::create_directories(To.parent_path(), Error);
        if (!std::filesystem::copy_file(From, To, Error)) {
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
        Written.Add(To);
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

core::Result<void> WriteModelPrefab(
    const AssetImportJob& Job,
    const core::Json& Cooked,
    runtime::Runtime& TargetRuntime,
    ImportedFiles& Written
) {
    const core::Json* const Skeletons = Cooked.Find("skeletons_cooked");
    const bool Skinned = Skeletons != nullptr && Skeletons->AsU64().value_or(0) > 0;
    const core::Json Prefab = MakeModelPrefab(Job.Name, Job.Key, Skinned);
    if (core::Result<void> Saved =
            TargetRuntime.GetVfs().WriteTextAtomic(Job.PrefabPath, core::ToCanonicalJsonText(Prefab));
        !Saved) {
        return core::Fail(std::move(Saved).error().WithContext("prefab"));
    }
    Written.Add(platform::Utf8ToPath(Job.PrefabPhysical));
    world::World& WorldRef = TargetRuntime.GetWorld();
    if (const auto ReadBack =
            WorldRef.GetPrefabs().GetOrLoad(WorldRef, core::PrefabPath(core::PathText{Job.PrefabPath}));
        !ReadBack) {
        return core::Fail(ReadBack.error().WithContext("the new prefab does not read back, so nothing was imported"));
    }
    return {};
}

core::Result<core::Json> HandleAssetImport(EditorCommandRegistry& Commands, const AssetImportParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    core::Result<AssetImportJob> Planned = PlanAssetImport(TargetRuntime.GetVfs(), Params);
    if (!Planned) {
        return core::Fail(std::move(Planned).error());
    }
    const AssetImportJob& Job = *Planned;
    if (core::Result<void> New = CheckImportIsNew(Job); !New) {
        return core::Fail(std::move(New).error());
    }
    ImportedFiles Written;
    core::Result<core::Json> Files = CopyImportFiles(Job, Written);
    if (!Files) {
        return core::Fail(std::move(Files).error());
    }
    core::Json Result{
        {"kind", AssetImportKindName(Job.Kind)},
        {"asset", Job.Key},
        {"files", *std::move(Files)},
    };
    if (core::Result<void> Noted = Written.KeepContentOf(platform::Utf8ToPath(Job.CookedManifest)); !Noted) {
        return core::Fail(std::move(Noted).error());
    }
    core::Result<core::Json> Report = WaitForReport(
        runtime::CookProcess::Start(
            platform::Utf8ToPath(Job.AssetPhysical),
            platform::Utf8ToPath(Job.CookedManifest).parent_path(),
            Job.Key
        )
    );
    if (!Report) {
        return core::Fail(std::move(Report).error());
    }
    Result["cooked"] = *std::move(Report);
    // A file of motion alone has nothing to place in a scene.
    if (Job.Kind == AssetImportKind::Model && Result["cooked"]["meshes_cooked"].AsU64().value_or(0) > 0) {
        if (core::Result<void> Prefab = WriteModelPrefab(Job, Result["cooked"], TargetRuntime, Written); !Prefab) {
            return core::Fail(std::move(Prefab).error());
        }
        Result["prefab"] = Job.PrefabPath;
    }
    WarnOfMissingHumanoidBones(Job, Result["cooked"]);
    if (core::Result<void> Reloaded = TargetRuntime.LoadAssetManifest(runtime::GameAssetManifestPath); !Reloaded) {
        return core::Fail(std::move(Reloaded).error().WithContext("the cooked asset does not load"));
    }
    Written.Keep();
    PLANA_LOG_INFO("Imported '{}' as {}", Params.SourcePath, Job.Key);
    return Result;
}

core::Result<core::Json> HandleContentCheck(EditorCommandRegistry& Commands, const ContentCheckParams&) {
    const runtime::ContentCheck Check = Commands.CheckContent();
    core::Json Problems = core::Json::MakeArray();
    for (const runtime::ContentProblem& Problem : Check.Problems) {
        Problems.PushBack(core::Json{{"path", Problem.Path}, {"error", Problem.Message}});
    }
    return core::Json{{"checked_files", Check.CheckedFiles}, {"problems", std::move(Problems)}};
}

core::Result<core::Json> HandleContentReload(EditorCommandRegistry& Commands, const ContentReloadParams&) {
    Commands.GetRuntime().RequestFullReload();
    return core::Json{{"requested", true}};
}

}  // namespace

std::optional<AssetImportKind> FindAssetImportKind(std::string_view Extension) {
    const std::string Lower = core::ToLowerAscii(Extension);
    if (std::ranges::contains(runtime::ModelExtensions, Lower)) {
        return AssetImportKind::Model;
    }
    if (std::ranges::find(ImageExtensions, Lower) != ImageExtensions.end()) {
        return AssetImportKind::Image;
    }
    if (std::ranges::find(SoundExtensions, Lower) != SoundExtensions.end()) {
        return AssetImportKind::Sound;
    }
    return std::nullopt;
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
    return std::format(
        "'{}' files are not imported: models are .gltf/.glb/.vrm/.fbx, images .png/.jpg/.jpeg/.tga and sounds "
        ".wav/.mp3/.flac.{}",
        Extension.empty() ? std::string_view("(no extension)") : Extension,
        Hint
    );
}

std::string_view ListAssetImportExtensions() noexcept {
    return "gltf;glb;vrm;fbx;png;jpg;jpeg;tga;wav;mp3;flac";
}

std::span<const std::string_view> ListAssetImportFolders(AssetImportKind Kind) noexcept {
    switch (Kind) {
        case AssetImportKind::Model:
            return ModelFolders;
        case AssetImportKind::Image:
            return ImageFolders;
        case AssetImportKind::Sound:
            return SoundFolders;
    }
    return ModelFolders;
}

std::string_view AssetImportKindName(AssetImportKind Kind) noexcept {
    switch (Kind) {
        case AssetImportKind::Model:
            return "model";
        case AssetImportKind::Image:
            return "image";
        case AssetImportKind::Sound:
            return "sound";
    }
    return "model";
}

std::string MakeDefaultImportTarget(std::string_view SourcePath, AssetImportKind Kind) {
    const std::string Stem = platform::PathToUtf8(platform::Utf8ToPath(SourcePath).stem());
    std::string Name;
    for (const char Character : core::ToLowerAscii(Stem)) {
        const char Kept = IsNameCharacter(Character) ? Character : '_';
        if (Kept != '_' || (!Name.empty() && Name.back() != '_')) {
            Name.push_back(Kept);
        }
    }
    while (!Name.empty() && Name.back() == '_') {
        Name.pop_back();
    }
    if (Name.empty()) {
        Name = "imported";
    }
    return std::format("{}{}/{}", GamePrefix, ListAssetImportFolders(Kind).front(), Name);
}

std::vector<EditorCommand> ListAssetCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleAssetImport>(
            "asset_import",
            "Import a file from this computer into the open game's content: copies it to target (game://<folder>/"
            "<name>), cooks models (.gltf/.glb/.vrm/.fbx) and images (.png/.jpg/.jpeg/.tga) with plana_cooker to the "
            "asset key the game's build gives them, and copies sounds (.wav/.mp3/.flac) as they are. A model also "
            "gets game://prefabs/<name>.prefab.json (one entity showing it) to place with prefab_spawn. Existing "
            "files are refused, nothing is left behind on failure, and the new assets load at once. Returns the "
            "asset key, the files written, the cook report and the prefab"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleContentCheck>(
            "content_check",
            "Read every JSON file of engine:// and game:// (scenes, prefabs, UI screens and styles, animation graphs, "
            "behaviors, particles, sequences, sound cues, tunings, string tables, playtests) as the game would, and "
            "return the wrong ones: the file, the field and the names it may have. Run it after writing such files; "
            "the running scene does not change"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleContentReload>(
            "content_reload",
            "Re-read every watched file and the asset manifest on the next frame, for a change hot reload "
            "missed. The scene keeps running; scene_reload restarts it"
        ),
    };
}

}  // namespace plana::agent
