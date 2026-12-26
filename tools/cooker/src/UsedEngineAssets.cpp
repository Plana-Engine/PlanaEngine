#include "UsedEngineAssets.h"

#include <algorithm>
#include <format>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "AssetFollower.h"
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
#include "plana/platform/FileUtility.h"
#include "plana/platform/PakFile.h"

namespace plana::cooker {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view EngineRoot = "engine://";
constexpr std::string_view EngineLocalRoot = "engine://local/";
constexpr std::string_view PrefabSuffix = ".prefab.json";

// The names that start a string: what comments and messages mention does not count.
[[nodiscard]] std::vector<AssetName> FindQuotedNames(std::string_view Text) {
    std::vector<AssetName> Names = FindAssetNames(Text, EngineRoot);
    std::erase_if(Names, [](const AssetName& Found) {
        return !Found.Before.ends_with('"');
    });
    return Names;
}

// Whether a name in C++ is written straight into a path type, as in MeshPath("engine://..."): in a plain string, code
// could still put more text behind it.
[[nodiscard]] bool IsInPathType(const AssetName& Found) {
    std::string_view Before = Found.Before;
    Before.remove_suffix(1);
    Before = Before.substr(0, Before.find_last_not_of(" \t\r\n") + 1);
    return Before.ends_with("Path(") || Before.ends_with("PathLiteral(");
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

struct GameFile {
    std::string LogicalPath;
    std::string Text;
    bool IsCode = false;
};

// Without the cooked assets, which can be gigabytes.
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
            if (!IsCode && !LogicalPath.ends_with(".json")) {
                continue;
            }
            core::Result<std::string> Text = platform::ReadFileText(File);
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

[[nodiscard]] bool IsAsset(const ContentFolder& Engine, std::string_view Name) {
    if (Name.starts_with(core::EditorContentPrefix)) {
        return false;
    }
    // Local-only content is on some computers only; packaging refuses it.
    return Engine.Assets().Contains(Name) || (Engine.HasFile(Name) && !IsLoadedOnlyCooked(Name)) ||
        asset::IsBuiltinAssetPath(Name) || Name.starts_with(EngineLocalRoot) || Engine.Models().Contains(Name);
}

[[nodiscard]] core::Result<void> CheckNames(const ContentFolder& Engine, std::span<const GameFile> Files) {
    std::string Problems;
    for (const GameFile& File : Files) {
        for (const AssetName& Found : FindQuotedNames(File.Text)) {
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

[[nodiscard]] core::Result<platform::PakFileList> ListEngineFiles(const ContentFolder& Engine) {
    return platform::ListPakFiles(
        {.Alias = "engine", .Directory = PathToUtf8(Engine.Folder), .SkipFolders = {"local", "cooked", "editor"}}
    );
}

[[nodiscard]] core::Result<void> AddNamesInCookedAssets(const fs::path& Content, AssetFollower& Follower) {
    const core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(Content / "cooked"));
    if (!Manifest) {
        return core::Fail(Manifest.error());
    }
    for (const std::string& CookedPath : ListCookedPaths(*Manifest)) {
        const core::Result<std::string> Text = platform::ReadFileText(Content / Utf8ToPath(CookedPath));
        if (!Text) {
            return core::Fail(Text.error());
        }
        Follower.AddNames(*Text);
    }
    return {};
}

// Prefabs.h names engine prefabs as functions: prefabs::engine::preview_stage::Floor().
[[nodiscard]] core::Result<void> AddCalledPrefabs(
    const ContentFolder& Engine,
    std::span<const GameFile> Files,
    AssetFollower& Follower
) {
    const core::Result<platform::PakFileList> EngineFiles = ListEngineFiles(Engine);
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

// Whether each asset that File names, itself or through the models and files it names, is among CookedPaths.
[[nodiscard]] core::Result<bool> HasItsAssets(
    const ContentFolder& Engine,
    const std::set<std::string>& CookedPaths,
    const std::string& File
) {
    std::set<std::string> Seen{File};
    std::vector<std::string> Waiting{File};
    while (!Waiting.empty()) {
        const std::string Name = std::move(Waiting.back());
        Waiting.pop_back();
        if (const core::Json* Asset = Engine.Assets().Find(Name); Asset != nullptr) {
            if (!CookedPaths.contains(CookedPathOf(*Asset))) {
                return false;
            }
            continue;
        }
        core::Result<std::string> Text = std::string();
        if (const core::Json* Model = Engine.Models().Find(Name); Model != nullptr) {
            Text = core::ToCompactJsonText(*Model);
        } else if (Name.ends_with(".json") && Engine.HasFile(Name)) {
            Text = platform::ReadFileText(Engine.FileOf(Name));
        }
        if (!Text) {
            return core::Fail(std::move(Text).error());
        }
        for (AssetName& Found : FindAssetNames(*Text, EngineRoot)) {
            if (Seen.insert(Found.Name).second) {
                Waiting.push_back(std::move(Found.Name));
            }
        }
    }
    return true;
}

}  // namespace

core::Result<void> CheckEngineNames(const GameFolders& Folders) {
    const core::Result<ContentFolder> Engine = OpenContentFolder(EngineRoot, Folders.EngineContent);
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
    const core::Result<ContentFolder> Engine = OpenContentFolder(EngineRoot, EngineContentFolder);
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
        const core::Result<std::string> Text = platform::ReadFileText(File);
        if (!Text) {
            return core::Fail(Text.error());
        }
        for (const AssetName& Found : FindQuotedNames(*Text)) {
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

core::Result<UsedEngineAssets> FindUsedEngineAssets(const GameFolders& Folders) {
    const core::Result<ContentFolder> Engine = OpenContentFolder(EngineRoot, Folders.EngineContent);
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
    if (core::Result<void> Added = AddNamesInCookedAssets(Folders.GameContent, Follower); !Added) {
        return core::Fail(std::move(Added).error());
    }
    if (core::Result<void> Added = AddCalledPrefabs(*Engine, *Files, Follower); !Added) {
        return core::Fail(std::move(Added).error());
    }
    if (core::Result<void> Followed = Follower.Follow(); !Followed) {
        return core::Fail(std::move(Followed).error());
    }
    UsedEngineAssets Used{.CookedPaths = Follower.GetCookedPaths()};
    const core::Result<platform::PakFileList> EngineFiles = ListEngineFiles(*Engine);
    if (!EngineFiles) {
        return core::Fail(EngineFiles.error());
    }
    for (const auto& [LogicalPath, File] : *EngineFiles) {
        if (!LogicalPath.ends_with(".json") || Follower.GetNames().contains(LogicalPath)) {
            continue;
        }
        const core::Result<bool> Complete = HasItsAssets(*Engine, Used.CookedPaths, LogicalPath);
        if (!Complete) {
            return core::Fail(Complete.error());
        }
        if (!*Complete) {
            Used.FilesWithoutAssets.insert(LogicalPath);
        }
    }
    return Used;
}

}  // namespace plana::cooker
