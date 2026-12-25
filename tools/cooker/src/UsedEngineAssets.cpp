#include "UsedEngineAssets.h"

#include <algorithm>
#include <format>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/cooker/MaterialCooker.h"
#include "plana/cooker/SeaShoreCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/cooker/WaterFlowCooker.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EngineAssets.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/PakFile.h"

namespace plana::cooker {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view EngineRoot = "engine://";
constexpr std::string_view EngineLocalRoot = "engine://local/";
constexpr std::string_view PrefabSuffix = ".prefab.json";

[[nodiscard]] constexpr bool IsNameCharacter(char Letter) noexcept {
    return (Letter >= 'a' && Letter <= 'z') || (Letter >= 'A' && Letter <= 'Z') || (Letter >= '0' && Letter <= '9') ||
        Letter == '_' || Letter == '-' || Letter == '.' || Letter == '/';
}

struct EngineName {
    std::string Name;
    std::string_view Before;  // the text in front of the name
};

[[nodiscard]] std::vector<EngineName> FindEngineNames(std::string_view Text) {
    std::vector<EngineName> Names;
    for (usize Start = Text.find(EngineRoot); Start != std::string_view::npos; Start = Text.find(EngineRoot, Start)) {
        usize End = Start + EngineRoot.size();
        while (End < Text.size() && IsNameCharacter(Text[End])) {
            ++End;
        }
        Names.push_back({.Name = std::string(Text.substr(Start, End - Start)), .Before = Text.substr(0, Start)});
        Start = End;
    }
    return Names;
}

// The names that start a string: what comments and messages mention does not count.
[[nodiscard]] std::vector<EngineName> FindQuotedNames(std::string_view Text) {
    std::vector<EngineName> Names = FindEngineNames(Text);
    std::erase_if(Names, [](const EngineName& Found) {
        return !Found.Before.ends_with('"');
    });
    return Names;
}

// Whether a name in C++ is written straight into a path type, as in MeshPath("engine://..."): in a plain string, code
// could still put more text behind it.
[[nodiscard]] bool IsInPathType(const EngineName& Found) {
    std::string_view Before = Found.Before;
    Before.remove_suffix(1);
    Before = Before.substr(0, Before.find_last_not_of(" \t\r\n") + 1);
    return Before.ends_with("Path(") || Before.ends_with("PathLiteral(");
}

[[nodiscard]] core::Result<std::string> ReadText(const fs::path& File) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(File);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    return std::string(Bytes->begin(), Bytes->end());
}

// The function that the generated Prefabs.h gives a prefab: "red_door.prefab.json" -> "RedDoor(".
[[nodiscard]] std::string PrefabFunctionCall(std::string_view PrefabPath) {
    const std::string_view FileName = PrefabPath.substr(PrefabPath.rfind('/') + 1);
    std::string Call;
    bool StartsWord = true;
    for (const char Letter : FileName.substr(0, FileName.size() - PrefabSuffix.size())) {
        if (Letter == '_') {
            StartsWord = true;
            continue;
        }
        Call += StartsWord && Letter >= 'a' && Letter <= 'z' ? static_cast<char>(Letter - 'a' + 'A') : Letter;
        StartsWord = false;
    }
    return Call + "(";
}

struct EngineContent {
    fs::path Folder;
    core::Json Manifest;

    [[nodiscard]] const core::Json& Assets() const noexcept {
        return Manifest["assets"];
    }
    [[nodiscard]] const core::Json& Models() const noexcept {
        return Manifest["models"];
    }
    [[nodiscard]] fs::path FileOf(std::string_view Name) const {
        return Folder / Utf8ToPath(Name.substr(EngineRoot.size()));
    }
    [[nodiscard]] bool HasFile(std::string_view Name) const {
        std::error_code Ec;
        return fs::is_regular_file(FileOf(Name), Ec);
    }
};

[[nodiscard]] core::Result<EngineContent> OpenEngineContent(const fs::path& Folder) {
    core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(Folder / "cooked"));
    if (!Manifest) {
        return core::Fail(std::move(Manifest).error());
    }
    return EngineContent{.Folder = Folder, .Manifest = *std::move(Manifest)};
}

struct GameFile {
    std::string LogicalPath;
    std::string Text;
    bool IsCode = false;
};

[[nodiscard]] core::Result<std::vector<GameFile>> ReadGameFiles(const GameFolders& Folders) {
    std::vector<GameFile> Read;
    const std::vector<platform::PakSource> Sources{
        {.Alias = "game", .Directory = PathToUtf8(Folders.GameContent), .SkipFolders = {"local"}},
        {.Alias = "source", .Directory = PathToUtf8(Folders.GameSource), .SkipFolders = {"content", "tests"}},
    };
    for (const platform::PakSource& Source : Sources) {
        const core::Result<platform::PakFileList> Files = platform::ListPakFiles(Source);
        if (!Files) {
            return core::Fail(Files.error());
        }
        for (const auto& [LogicalPath, File] : *Files) {
            const bool IsCode = LogicalPath.ends_with(".cpp") || LogicalPath.ends_with(".h");
            if (!IsCode && !LogicalPath.ends_with(".json") && !LogicalPath.ends_with(".passet")) {
                continue;
            }
            core::Result<std::string> Text = ReadText(File);
            if (!Text) {
                return core::Fail(std::move(Text).error());
            }
            Read.push_back({.LogicalPath = LogicalPath, .Text = *std::move(Text), .IsCode = IsCode});
        }
    }
    return Read;
}

// Files that games load only as cooked assets: one that no cook lists is missing at run time, though its file is there.
[[nodiscard]] bool IsLoadedOnlyCooked(std::string_view Name) {
    const std::string Extension = ToLowerAscii(PathToUtf8(Utf8ToPath(Name).extension()));
    return IsImageSourceExtension(Extension) || std::ranges::contains(ModelExtensions, Extension) ||
        IsMaterialInstanceFileName(Name) || IsWaterFlowFileName(Name) || IsSeaShoreFileName(Name);
}

[[nodiscard]] bool IsAsset(const EngineContent& Engine, std::string_view Name) {
    if (Name.starts_with(core::EditorContentPrefix)) {
        return false;
    }
    // Local-only content is on some computers only; packaging refuses it.
    return Engine.Assets().Contains(Name) || (Engine.HasFile(Name) && !IsLoadedOnlyCooked(Name)) ||
        asset::IsBuiltinPrimitiveMeshPath(Name) || std::ranges::contains(asset::BuiltinMaterialPaths, Name) ||
        Name.starts_with(EngineLocalRoot) || Engine.Models().Contains(Name);
}

[[nodiscard]] core::Result<void> CheckNames(const EngineContent& Engine, std::span<const GameFile> Files) {
    std::string Problems;
    for (const GameFile& File : Files) {
        if (File.LogicalPath.ends_with(".passet")) {
            continue;
        }
        for (const EngineName& Found : FindQuotedNames(File.Text)) {
            if (!IsAsset(Engine, Found.Name)) {
                Problems += std::format("\n  {}: '{}' is no asset that games can use", File.LogicalPath, Found.Name);
            } else if (File.IsCode && !IsInPathType(Found)) {
                Problems += std::format("\n  {}: '{}' is in a plain string", File.LogicalPath, Found.Name);
            }
        }
    }
    if (Problems.empty()) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "packaging cannot find these engine assets. Write the whole name, in C++ straight into its path type "
            "(MeshPath(\"engine://...\")); only names of the game's own content can be put together "
            "(AssetPath::InGame):{}",
            Problems
        )
    );
}

// Collects the cooked assets behind names, and behind what those name in turn.
class AssetFollower {
public:
    explicit AssetFollower(const EngineContent& InEngine)
        : Engine(InEngine) {}

    void AddNames(std::string_view Text) {
        for (EngineName& Found : FindEngineNames(Text)) {
            Add(std::move(Found.Name));
        }
    }

    void Add(std::string Name) {
        if (Seen.insert(Name).second) {
            Waiting.push_back(std::move(Name));
        }
    }

    void AddAssetsUnder(std::string_view Start) {
        for (const auto& [Key, Asset] : Engine.Assets().Members()) {
            if (Key.starts_with(Start)) {
                Add(Key);
            }
        }
    }

    [[nodiscard]] core::Result<std::set<std::string>> Follow() {
        while (!Waiting.empty()) {
            const std::string Name = std::move(Waiting.back());
            Waiting.pop_back();
            if (core::Result<void> Followed = FollowName(Name); !Followed) {
                return core::Fail(std::move(Followed).error());
            }
        }
        return std::move(CookedPaths);
    }

private:
    [[nodiscard]] core::Result<void> FollowName(const std::string& Name) {
        if (const core::Json* Asset = Engine.Assets().Find(Name); Asset != nullptr) {
            CookedPaths.insert(CookedPathOf(*Asset));
            AddSkeletonAndAvatar(Name);
            // A cooked mesh names its materials and a material its textures, in the metadata of the cooked file.
            return AddNamesInFile(Engine.Folder / Utf8ToPath(CookedPathOf(*Asset)));
        }
        if (const core::Json* Model = Engine.Models().Find(Name); Model != nullptr) {
            AddNames(core::ToCompactJsonText(*Model));
        }
        if (Name.ends_with(".json") && Engine.HasFile(Name)) {
            return AddNamesInFile(Engine.FileOf(Name));
        }
        return {};
    }

    [[nodiscard]] core::Result<void> AddNamesInFile(const fs::path& File) {
        const core::Result<std::string> Bytes = ReadText(File);
        if (!Bytes) {
            return core::Fail(Bytes.error());
        }
        AddNames(*Bytes);
        return {};
    }

    // The engine finds a character's skeleton and avatar by the name of its mesh or of each other.
    void AddSkeletonAndAvatar(const std::string& Key) {
        const std::string Model = Key.substr(0, Key.rfind('/'));
        if (Engine.Models().Contains(Model) && !Key.contains("/anim_")) {
            AddAssetsUnder(Model + "/skeleton");
            AddAssetsUnder(Model + "/avatar");
        }
    }

    const EngineContent& Engine;
    std::set<std::string> Seen;
    std::vector<std::string> Waiting;
    std::set<std::string> CookedPaths;
};

// Prefabs.h names engine prefabs as functions: prefabs::engine::preview_stage::Floor().
[[nodiscard]] core::Result<void> AddCalledPrefabs(
    const EngineContent& Engine,
    std::span<const GameFile> Files,
    AssetFollower& Follower
) {
    const core::Result<platform::PakFileList> EngineFiles = platform::ListPakFiles(
        {.Alias = "engine", .Directory = PathToUtf8(Engine.Folder), .SkipFolders = {"local", "cooked"}}
    );
    if (!EngineFiles) {
        return core::Fail(EngineFiles.error());
    }
    for (const auto& [LogicalPath, File] : *EngineFiles) {
        if (LogicalPath.ends_with(PrefabSuffix) &&
            std::ranges::any_of(Files, [Call = PrefabFunctionCall(LogicalPath)](const GameFile& Code) {
                return Code.IsCode && Code.Text.contains("engine::") && Code.Text.contains(Call);
            })) {
            Follower.Add(LogicalPath);
        }
    }
    return {};
}

}  // namespace

core::Result<void> CheckEngineNames(const GameFolders& Folders) {
    const core::Result<EngineContent> Engine = OpenEngineContent(Folders.EngineContent);
    if (!Engine) {
        return core::Fail(Engine.error());
    }
    const core::Result<std::vector<GameFile>> Files = ReadGameFiles(Folders);
    if (!Files) {
        return core::Fail(Files.error());
    }
    return CheckNames(*Engine, *Files);
}

core::Result<void> CheckEngineCode(const fs::path& EngineContentFolder, const fs::path& EngineSource) {
    const core::Result<EngineContent> Engine = OpenEngineContent(EngineContentFolder);
    if (!Engine) {
        return core::Fail(Engine.error());
    }
    const core::Result<platform::PakFileList> Files =
        platform::ListPakFiles({.Alias = "engine", .Directory = PathToUtf8(EngineSource)});
    if (!Files) {
        return core::Fail(Files.error());
    }
    std::string Problems;
    for (const auto& [LogicalPath, File] : *Files) {
        if ((!LogicalPath.ends_with(".cpp") && !LogicalPath.ends_with(".h")) ||
            LogicalPath.ends_with("/EngineAssets.h")) {
            continue;
        }
        const core::Result<std::string> Text = ReadText(File);
        if (!Text) {
            return core::Fail(Text.error());
        }
        for (const EngineName& Found : FindQuotedNames(*Text)) {
            if (Found.Name.starts_with(core::EditorContentPrefix)) {
                continue;  // never packaged
            }
            const bool NamesCookedAsset = std::ranges::any_of(Engine->Assets().Members(), [&Found](const auto& Asset) {
                return Found.Name != EngineRoot && Asset.first.starts_with(Found.Name);
            });
            if (NamesCookedAsset) {
                Problems += std::format("\n  {}: '{}'", PathToUtf8(File), Found.Name);
            }
        }
    }
    if (Problems.empty()) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "engine C++ names cooked engine assets only in plana/core/EngineAssets.h, from which game packages take "
            "them:{}",
            Problems
        )
    );
}

core::Result<std::set<std::string>> FindUsedEngineAssets(const GameFolders& Folders) {
    const core::Result<EngineContent> Engine = OpenEngineContent(Folders.EngineContent);
    if (!Engine) {
        return core::Fail(Engine.error());
    }
    const core::Result<std::vector<GameFile>> Files = ReadGameFiles(Folders);
    if (!Files) {
        return core::Fail(Files.error());
    }
    if (core::Result<void> Checked = CheckNames(*Engine, *Files); !Checked) {
        return core::Fail(std::move(Checked).error());
    }
    AssetFollower Follower(*Engine);
    for (const std::string_view Name : core::EngineCodeAssets) {
        Follower.AddAssetsUnder(Name);
    }
    for (const GameFile& File : *Files) {
        Follower.AddNames(File.Text);
    }
    if (core::Result<void> Added = AddCalledPrefabs(*Engine, *Files, Follower); !Added) {
        return core::Fail(std::move(Added).error());
    }
    return Follower.Follow();
}

}  // namespace plana::cooker
