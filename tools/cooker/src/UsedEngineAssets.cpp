#include "UsedEngineAssets.h"

#include <algorithm>
#include <array>
#include <format>
#include <string_view>
#include <utility>

#include "CookerFiles.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/PakFile.h"

namespace plana::cooker {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view EngineRoot = "engine://";
constexpr std::string_view PrefabSuffix = ".prefab.json";

// What engine code itself loads: key icons follow the player's keys and gamepad, and the particle textures are
// defaults.
constexpr std::array<std::string_view, 3> EngineCodeNames{
    "engine://ui/input_prompts/",
    "engine://particles/textures/noise_perlin",
    "engine://particles/textures/soft_circle",
};

enum class NamedBy : u8 {
    Content,
    Code,
};

[[nodiscard]] constexpr bool IsNameCharacter(char Letter) noexcept {
    return (Letter >= 'a' && Letter <= 'z') || (Letter >= 'A' && Letter <= 'Z') || (Letter >= '0' && Letter <= '9') ||
        Letter == '_' || Letter == '-' || Letter == '.' || Letter == '/';
}

[[nodiscard]] std::vector<std::string> FindEngineNames(std::string_view Text) {
    std::vector<std::string> Names;
    for (usize Start = Text.find(EngineRoot); Start != std::string_view::npos; Start = Text.find(EngineRoot, Start)) {
        usize End = Start + EngineRoot.size();
        while (End < Text.size() && IsNameCharacter(Text[End])) {
            ++End;
        }
        Names.emplace_back(Text.substr(Start, End - Start));
        Start = End;
    }
    return Names;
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

class AssetFollower {
public:
    AssetFollower(const fs::path& InContent, const core::Json& Manifest)
        : Content(InContent)
        , Assets(Manifest["assets"])
        , Models(Manifest["models"]) {
        for (const std::string_view Name : EngineCodeNames) {
            Add(std::string(Name), NamedBy::Code);
        }
    }

    void AddNames(std::string_view Text, NamedBy By) {
        for (std::string& Name : FindEngineNames(Text)) {
            Add(std::move(Name), By);
        }
    }

    void Add(std::string Name, NamedBy By) {
        if (Seen.emplace(Name, By).second) {
            Waiting.emplace_back(std::move(Name), By);
        }
    }

    [[nodiscard]] core::Result<UsedEngineAssets> Follow() {
        while (!Waiting.empty()) {
            const auto [Name, By] = std::move(Waiting.back());
            Waiting.pop_back();
            if (core::Result<void> Followed = FollowName(Name, By); !Followed) {
                return core::Fail(std::move(Followed).error());
            }
        }
        return std::move(Used);
    }

private:
    [[nodiscard]] core::Result<void> FollowName(const std::string& Name, NamedBy By) {
        bool Known = false;
        if (const core::Json* Asset = Assets.Find(Name); Asset != nullptr) {
            Known = true;
            if (core::Result<void> Followed = FollowAsset(Name, *Asset); !Followed) {
                return Followed;
            }
        }
        if (const core::Json* Model = Models.Find(Name); Model != nullptr) {
            Known = true;
            AddNames(core::ToCompactJsonText(*Model), NamedBy::Content);
            // Code can put "/anim_<clip>" behind a model's name.
            if (By == NamedBy::Code) {
                AddAssetsStartingWith(Name + "/");
            }
        }
        const fs::path File = Content / Utf8ToPath(std::string_view(Name).substr(EngineRoot.size()));
        std::error_code Ec;
        if (fs::is_regular_file(File, Ec)) {
            Known = true;
            if (File.extension() == ".json") {
                const core::Result<std::string> Text = ReadText(File);
                if (!Text) {
                    return core::Fail(Text.error());
                }
                AddNames(*Text, NamedBy::Content);
            }
        }
        if (!Known && By == NamedBy::Code && AddAssetsStartingWith(Name) &&
            !std::ranges::contains(EngineCodeNames, Name)) {
            Used.NameStarts.push_back(Name);
        }
        return {};
    }

    [[nodiscard]] core::Result<void> FollowAsset(const std::string& Key, const core::Json& Asset) {
        const std::string CookedPath = CookedPathOf(Asset);
        Used.CookedPaths.insert(CookedPath);
        // A cooked mesh names its materials and a material its textures, in the metadata of the cooked file.
        const core::Result<std::string> Bytes = ReadText(Content / Utf8ToPath(CookedPath));
        if (!Bytes) {
            return core::Fail(Bytes.error());
        }
        AddNames(*Bytes, NamedBy::Content);
        // The engine finds a character's skeleton and avatar by the name of the mesh or of each other.
        if (const usize Slash = Key.rfind('/'); Models.Contains(Key.substr(0, Slash)) && !Key.contains("/anim_")) {
            const std::string Model = Key.substr(0, Slash);
            AddAssetsStartingWith(Model + "/skeleton");
            AddAssetsStartingWith(Model + "/avatar");
        }
        return {};
    }

    bool AddAssetsStartingWith(std::string_view Prefix) {
        bool Found = false;
        for (const auto& [Key, Asset] : Assets.Members()) {
            if (Key.starts_with(Prefix)) {
                Add(Key, NamedBy::Content);
                Found = true;
            }
        }
        return Found;
    }

    const fs::path& Content;
    const core::Json& Assets;
    const core::Json& Models;
    std::set<std::pair<std::string, NamedBy>> Seen;
    std::vector<std::pair<std::string, NamedBy>> Waiting;
    UsedEngineAssets Used;
};

[[nodiscard]] core::Result<void> AddContentNames(const fs::path& GameContent, AssetFollower& Follower) {
    const core::Result<platform::PakFileList> Files =
        platform::ListPakFiles({.Alias = "game", .Directory = PathToUtf8(GameContent), .SkipFolders = {"local"}});
    if (!Files) {
        return core::Fail(Files.error());
    }
    for (const auto& [LogicalPath, File] : *Files) {
        const core::Result<std::string> Text = ReadText(File);
        if (!Text) {
            return core::Fail(Text.error());
        }
        Follower.AddNames(*Text, NamedBy::Content);
    }
    return {};
}

[[nodiscard]] core::Result<void> AddCodeNames(const GameFolders& Folders, AssetFollower& Follower) {
    const core::Result<platform::PakFileList> Files = platform::ListPakFiles(
        {.Alias = "source", .Directory = PathToUtf8(Folders.GameSource), .SkipFolders = {"content"}}
    );
    if (!Files) {
        return core::Fail(Files.error());
    }
    std::string Code;
    for (const auto& [LogicalPath, File] : *Files) {
        if (!LogicalPath.ends_with(".cpp") && !LogicalPath.ends_with(".h") && !LogicalPath.ends_with(".json")) {
            continue;
        }
        const core::Result<std::string> Text = ReadText(File);
        if (!Text) {
            return core::Fail(Text.error());
        }
        Code += *Text;
        Code += '\n';
    }
    Follower.AddNames(Code, NamedBy::Code);

    // Prefabs.h names engine prefabs as functions: prefabs::engine::preview_stage::Floor().
    if (!Code.contains("engine::")) {
        return {};
    }
    const core::Result<platform::PakFileList> EngineFiles = platform::ListPakFiles(
        {.Alias = "engine", .Directory = PathToUtf8(Folders.EngineContent), .SkipFolders = {"local", "cooked"}}
    );
    if (!EngineFiles) {
        return core::Fail(EngineFiles.error());
    }
    for (const auto& [LogicalPath, File] : *EngineFiles) {
        if (LogicalPath.ends_with(PrefabSuffix) && Code.contains(PrefabFunctionCall(LogicalPath))) {
            Follower.Add(LogicalPath, NamedBy::Code);
        }
    }
    return {};
}

}  // namespace

core::Result<UsedEngineAssets> FindUsedEngineAssets(const GameFolders& Folders) {
    const core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(Folders.EngineContent / "cooked"));
    if (!Manifest) {
        return core::Fail(Manifest.error());
    }
    AssetFollower Follower(Folders.EngineContent, *Manifest);
    if (core::Result<void> Added = AddContentNames(Folders.GameContent, Follower); !Added) {
        return core::Fail(std::move(Added).error());
    }
    if (core::Result<void> Added = AddCodeNames(Folders, Follower); !Added) {
        return core::Fail(std::move(Added).error());
    }
    return Follower.Follow();
}

}  // namespace plana::cooker
