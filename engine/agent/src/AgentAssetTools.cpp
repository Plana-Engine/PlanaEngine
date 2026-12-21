// asset_import: copies a model, image or sound file into the open game's content, cooks it with plana_cooker (the
// same cook the game's build runs, so the keys match) and gives a model a prefab to place it.

#include <algorithm>
#include <array>
#include <charconv>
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
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AssetImport.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr std::string_view GamePrefix = "game://";
constexpr std::array<std::string_view, 3> ModelExtensions = {".gltf", ".glb", ".vrm"};
constexpr std::array<std::string_view, 4> ImageExtensions = {".png", ".jpg", ".jpeg", ".tga"};
constexpr std::array<std::string_view, 3> SoundExtensions = {".wav", ".mp3", ".flac"};
constexpr std::array<std::string_view, 1> ModelFolders = {"models"};
constexpr std::array<std::string_view, 3> ImageFolders = {"materials", "ui", "particles"};
constexpr std::array<std::string_view, 2> SoundFolders = {"audio", "music"};
// A cook of one large model with 4K textures takes about a minute in a Debug build.
constexpr std::chrono::minutes CookTimeLimit{10};

[[nodiscard]] bool IsNameCharacter(char Character) noexcept {
    return (Character >= 'a' && Character <= 'z') || (Character >= '0' && Character <= '9') || Character == '_' ||
        Character == '-';
}

// "game://<folder>/<name>[/<name>...]" with lower-case name characters, the folder one this kind may go to.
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

// %XX escapes in a glTF uri, decoded to bytes.
[[nodiscard]] std::string DecodeUri(std::string_view Uri) {
    std::string Decoded;
    for (usize Index = 0; Index < Uri.size(); ++Index) {
        u8 Byte = 0;
        if (Uri[Index] == '%' && Index + 2u < Uri.size()) {
            const char* const Digits = Uri.data() + Index + 1u;
            const std::from_chars_result Read = std::from_chars(Digits, Digits + 2, Byte, 16);
            if (Read.ec == std::errc{} && Read.ptr == Digits + 2) {
                Decoded.push_back(static_cast<char>(Byte));
                Index += 2u;
                continue;
            }
        }
        Decoded.push_back(Uri[Index]);
    }
    return Decoded;
}

// The buffers and images a .gltf names by a relative uri, which must be copied beside it.
[[nodiscard]] core::Result<std::vector<std::string>> ListGltfCompanions(
    const platform::VirtualFileSystem& Vfs,
    const std::filesystem::path& Source
) {
    core::Result<std::string> Text = Vfs.ReadText(platform::PathToUtf8(Source));
    if (!Text) {
        return core::Fail(std::move(Text).error());
    }
    std::string ParseError;
    const std::optional<core::Json> Parsed = core::Json::Parse(*Text, &ParseError);
    if (!Parsed.has_value() || !Parsed->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("the .gltf is not JSON: {}", ParseError));
    }
    std::vector<std::string> Companions;
    for (const std::string_view List : {std::string_view("buffers"), std::string_view("images")}) {
        const core::Json* const Items = Parsed->Find(List);
        if (Items == nullptr || !Items->IsArray()) {
            continue;
        }
        for (const core::Json& Item : Items->Elements()) {
            const core::Json* const Uri = Item.Find("uri");
            const std::string* const UriText = Uri != nullptr ? Uri->AsString() : nullptr;
            if (UriText == nullptr || UriText->starts_with("data:")) {
                continue;
            }
            const std::string Relative = DecodeUri(*UriText);
            const std::filesystem::path RelativePath = platform::Utf8ToPath(Relative);
            const bool LeavesFolder = std::ranges::any_of(RelativePath, [](const std::filesystem::path& Part) {
                return Part == "..";
            });
            if (RelativePath.is_absolute() || RelativePath.has_root_name() || LeavesFolder ||
                Relative.find("://") != std::string::npos) {
                return core::Fail(
                    core::ErrorCode::Unsupported,
                    std::format(
                        "the .gltf names '{}' outside its own folder; export it as .glb (one file) or keep its files "
                        "beside or below it",
                        *UriText
                    )
                );
            }
            if (std::ranges::find(Companions, Relative) == Companions.end()) {
                Companions.push_back(Relative);
            }
        }
    }
    return Companions;
}

[[nodiscard]] std::filesystem::path FindCooker() {
#if defined(_WIN32)
    constexpr std::string_view CookerFileName = "plana_cooker.exe";
#else
    constexpr std::string_view CookerFileName = "plana_cooker";
#endif
    return platform::Utf8ToPath(platform::GetCurrentExecutablePath()).parent_path() /
        platform::Utf8ToPath(CookerFileName);
}

// Runs plana_cooker on one source file and waits for it; the value is its --json report.
[[nodiscard]] core::Result<core::Json> RunCooker(
    const std::filesystem::path& Source,
    const std::filesystem::path& CookedDirectory,
    std::string_view Key
) {
    const std::filesystem::path Cooker = FindCooker();
    std::error_code Error;
    if (!std::filesystem::is_regular_file(Cooker, Error)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "plana_cooker is not beside this program ({}); build it (PLANA_BUILD_COOKER) to import models and "
                "images",
                platform::PathToUtf8(Cooker)
            )
        );
    }
    platform::ChildProcess Process;
    const platform::ProcessLaunchRequest Launch{
        .ExecutablePath = platform::PathToUtf8(Cooker),
        .Arguments = {
            "--input",
            platform::PathToUtf8(Source),
            "--output",
            platform::PathToUtf8(CookedDirectory),
            "--prefix",
            std::string(Key),
            "--json",
        },
    };
    if (core::Result<void> Started = Process.Start(Launch, {}); !Started) {
        return core::Fail(std::move(Started).error().WithContext("plana_cooker did not start"));
    }
    Process.CloseInput();
    const auto Deadline = std::chrono::steady_clock::now() + CookTimeLimit;
    std::optional<i32> ExitCode = Process.GetExitCode();
    while (!ExitCode.has_value()) {
        if (std::chrono::steady_clock::now() > Deadline) {
            Process.Terminate();
            return core::Fail(core::ErrorCode::IoFailed, "plana_cooker took over 10 minutes and was stopped");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        ExitCode = Process.GetExitCode();
    }
    std::string Output;
    for (const std::string& Line : Process.TakeOutputLines()) {
        Output += Line;
        Output += '\n';
    }
    const std::vector<std::string> ErrorLines = Process.TakeErrorLines();
    if (*ExitCode != 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "plana_cooker could not cook it (exit code {}): {}",
                *ExitCode,
                ErrorLines.empty() ? std::string("no error output") : ErrorLines.back()
            )
        );
    }
    std::optional<core::Json> Report = core::Json::Parse(Output);
    return Report.has_value() ? *std::move(Report) : core::Json::MakeObject();
}

// One entity that shows the cooked model: a skinned one also gets its skeleton (and a VRM its avatar) and an Animator.
[[nodiscard]] core::Json MakeModelPrefab(std::string_view Name, std::string_view Key, bool Skinned, bool Vrm) {
    core::Json Components{
        {"Transform", core::Json::MakeObject()},
        {"Mesh", {{"mesh_asset_path", Key}}},
    };
    if (Skinned) {
        core::Json SkinnedMesh{{"skeleton_asset_path", std::format("{}/skeleton", Key)}};
        if (Vrm) {
            SkinnedMesh["avatar_asset_path"] = std::format("{}/avatar", Key);
        }
        Components["SkinnedMesh"] = std::move(SkinnedMesh);
        // Poses the skeleton (its bind pose until a clip or graph plays); without it the mesh is drawn unskinned.
        Components["Animator"] = core::Json::MakeObject();
    }
    return core::Json{
        {"schema_version", world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", Name},
        {"entities", core::Json::MakeArray({core::Json{{"name", Name}, {"components", std::move(Components)}}})},
    };
}

// The files written so far, removed again when a later step fails.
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
    }

    void Add(std::filesystem::path Path) {
        Written.push_back(std::move(Path));
    }
    void Keep() noexcept {
        Kept = true;
    }

private:
    std::vector<std::filesystem::path> Written;
    bool Kept = false;
};

}  // namespace

std::optional<AssetImportKind> FindAssetImportKind(std::string_view Extension) {
    const std::string Lower = core::ToLowerAscii(Extension);
    if (std::ranges::find(ModelExtensions, Lower) != ModelExtensions.end()) {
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
    if (Lower == ".fbx" || Lower == ".obj" || Lower == ".blend" || Lower == ".dae") {
        Hint = " Export it from Blender (or your DCC tool) as glTF Binary (.glb).";
    } else if (Lower == ".ogg") {
        Hint = " The runtime does not play OGG files; convert it to WAV, MP3 or FLAC.";
    } else if (Lower == ".pmx" || Lower == ".vmd") {
        Hint = " Convert PMX models with scripts/content/convert_pmx_to_gltf.py first.";
    }
    return std::format(
        "'{}' files are not imported: models are .gltf/.glb/.vrm, images .png/.jpg/.jpeg/.tga and sounds "
        ".wav/.mp3/.flac.{}",
        Extension.empty() ? std::string_view("(no extension)") : Extension,
        Hint
    );
}

std::string_view ListAssetImportExtensions() noexcept {
    return "gltf;glb;vrm;png;jpg;jpeg;tga;wav;mp3;flac";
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

const core::TypeDescriptor& AssetImportParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AssetImportParams>()
            .Field("SourcePath", &AssetImportParams::SourcePath)
            .Required()
            .Describe(
                "Absolute path of the file on this computer (.gltf/.glb/.vrm, .png/.jpg/.jpeg/.tga, .wav/.mp3/.flac)"
            )
            .Field("Target", &AssetImportParams::Target)
            .Describe(
                "game://<folder>/<name> without an extension (folders: models; materials, ui or particles for images; "
                "audio or music for sounds); default: the first folder and the file name"
            )
            .Build();
    return Descriptor;
}

namespace {

constexpr std::string_view CookedManifestPath = "game://cooked/asset_manifest.json";

// Where one import reads from and writes to, worked out before anything is written.
struct AssetImportJob {
    std::string SourcePath;
    std::string Extension;
    AssetImportKind Kind = AssetImportKind::Model;
    std::string Name;
    std::string Key;
    std::string AssetPhysical;
    std::string CookedManifest;
    std::string PrefabPath;
    std::string PrefabPhysical;
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> Copies;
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

    // A .gltf and the files it names go in a folder of their own; the build cooks it to the same key.
    const bool SplitGltf = Job.Extension == ".gltf";
    const std::string AssetFile = SplitGltf ? std::format("{}/{}{}", Target, Job.Name, Job.Extension)
                                            : std::format("{}{}", Target, Job.Extension);
    Job.Key = Job.Kind == AssetImportKind::Sound ? AssetFile
        : SplitGltf                              ? std::format("{}/{}", Target, Job.Name)
                                                 : Target;
    Job.AssetPhysical = Vfs.ResolveMountedWritePath(AssetFile);
    Job.CookedManifest = Vfs.ResolveMountedWritePath(CookedManifestPath);
    if (Job.AssetPhysical.empty() || Job.CookedManifest.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "no game content is open: asset_import writes into a game's content (game://), so open the Editor from a "
            "game project"
        );
    }

    Job.Copies.emplace_back(Source, platform::Utf8ToPath(Job.AssetPhysical));
    if (SplitGltf) {
        core::Result<std::vector<std::string>> Companions = ListGltfCompanions(Vfs, Source);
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

core::Result<void> CheckImportIsNew(const AssetImportJob& Job) {
    std::error_code Error;
    std::vector<std::filesystem::path> MustBeNew;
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

core::Result<void> WriteModelPrefab(
    const AssetImportJob& Job,
    const core::Json& Cooked,
    runtime::Runtime& TargetRuntime,
    ImportedFiles& Written
) {
    const core::Json* const Skeletons = Cooked.Find("skeletons_cooked");
    const bool Skinned = Skeletons != nullptr && Skeletons->AsU64().value_or(0) > 0;
    const core::Json Prefab = MakeModelPrefab(Job.Name, Job.Key, Skinned, Job.Extension == ".vrm");
    if (core::Result<void> Saved =
            TargetRuntime.GetVfs().WriteTextAtomic(Job.PrefabPath, core::ToCanonicalJsonText(Prefab));
        !Saved) {
        return core::Fail(std::move(Saved).error().WithContext("prefab"));
    }
    Written.Add(platform::Utf8ToPath(Job.PrefabPhysical));
    world::World& WorldRef = TargetRuntime.GetWorld();
    if (const auto ReadBack = WorldRef.GetPrefabs().Get(WorldRef, core::PrefabPath(Job.PrefabPath)); !ReadBack) {
        return core::Fail(ReadBack.error().WithContext("the new prefab does not read back, so nothing was imported"));
    }
    return {};
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleAssetImport(const AssetImportParams& Params) {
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
    if (Job.Kind == AssetImportKind::Sound) {
        Written.Keep();
        PLANA_LOG_INFO("Imported '{}' as {}", Params.SourcePath, Job.Key);
        return Result;
    }
    core::Result<core::Json> Report = RunCooker(
        platform::Utf8ToPath(Job.AssetPhysical),
        platform::Utf8ToPath(Job.CookedManifest).parent_path(),
        Job.Key
    );
    if (!Report) {
        return core::Fail(std::move(Report).error());
    }
    Result["cooked"] = *std::move(Report);
    if (Job.Kind == AssetImportKind::Model) {
        if (core::Result<void> Prefab = WriteModelPrefab(Job, Result["cooked"], TargetRuntime, Written); !Prefab) {
            return core::Fail(std::move(Prefab).error());
        }
        Result["prefab"] = Job.PrefabPath;
    }
    // The cooker wrote the game's manifest, which the runtime watches only when it was there at start: read it now.
    if (core::Result<void> Reloaded = TargetRuntime.GetAssetManager().ReloadManifest(CookedManifestPath); !Reloaded) {
        return core::Fail(std::move(Reloaded).error().WithContext("the cooked asset does not load"));
    }
    Written.Keep();
    PLANA_LOG_INFO("Imported '{}' as {}", Params.SourcePath, Job.Key);
    return Result;
}

}  // namespace plana::agent
