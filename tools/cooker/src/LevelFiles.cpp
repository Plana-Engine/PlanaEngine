#include "plana/cooker/LevelFiles.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <set>
#include <string_view>
#include <utility>

#include "AssetFollower.h"
#include "CookerFiles.h"
#include "plana/core/Json.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/PakFile.h"

namespace plana::cooker {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view GameRoot = "game://";
constexpr std::string_view SceneFolder = "game://scenes/";
constexpr std::string_view SceneSuffix = ".scene.json";
constexpr std::string_view CookedFolder = "game://cooked/";
constexpr std::string_view Everybody;  // the owner of what no single level has for itself

using Owners = std::set<std::string, std::less<>>;
using NamesOfOwners = std::map<std::string, std::set<std::string>, std::less<>>;
using OwnersOfNames = std::map<std::string, Owners, std::less<>>;

// Follows names, also those that are only the start of one that the game puts together at run time.
[[nodiscard]] core::Result<std::set<std::string>> FollowNames(
    const ContentFolder& Content,
    const platform::PakFileList& Files,
    std::set<std::string> Unfollowed
) {
    AssetFollower Follower(Content);
    std::set<std::string> Expanded;
    while (!Unfollowed.empty()) {
        for (const std::string& Name : Unfollowed) {
            Follower.Add(Name);
            if (Name == GameRoot || Content.Assets().Contains(Name) || Files.contains(Name)) {
                continue;
            }
            Follower.AddAssetsUnder(Name);
            for (auto File = Files.lower_bound(Name); File != Files.end() && File->first.starts_with(Name); ++File) {
                Follower.Add(File->first);
            }
        }
        Expanded.merge(Unfollowed);
        Unfollowed.clear();
        if (core::Result<void> Followed = Follower.Follow(); !Followed) {
            return core::Fail(std::move(Followed).error());
        }
        std::ranges::set_difference(Follower.GetNames(), Expanded, std::inserter(Unfollowed, Unfollowed.end()));
    }
    return Follower.GetNames();
}

// Adds the names in C++ to the level whose folder it is in, or else to everybody.
[[nodiscard]] core::Result<NamesOfOwners> AddNamesInCode(NamesOfOwners Names, const fs::path& GameFolder) {
    const core::Result<platform::PakFileList> Files = platform::ListPakFiles(
        {.Alias = "source", .Directory = PathToUtf8(GameFolder), .SkipFolders = {"content", "tests"}}
    );
    if (!Files) {
        return core::Fail(Files.error());
    }
    const std::string Game = PathToUtf8(GameFolder.filename());
    for (const auto& [LogicalPath, File] : *Files) {
        if (!LogicalPath.ends_with(".cpp") && !LogicalPath.ends_with(".h")) {
            continue;
        }
        const core::Result<std::string> Text = platform::ReadFileText(File);
        if (!Text) {
            return core::Fail(Text.error());
        }
        const auto Level = std::ranges::find_if(Names, [&](const auto& Entry) {
            return Entry.first != Everybody && LogicalPath.contains(std::format("/{}_{}/", Entry.first, Game));
        });
        std::set<std::string>& Named = Level == Names.end() ? Names[std::string(Everybody)] : Level->second;
        for (AssetName& Found : FindAssetNames(*Text, GameRoot)) {
            Named.insert(std::move(Found.Name));
        }
    }
    return Names;
}

// Who uses Name or anything in it, or else in the nearest folder around it that somebody uses.
[[nodiscard]] Owners FindOwners(const OwnersOfNames& Users, std::string Name) {
    while (Name.size() > GameRoot.size()) {
        Owners Found;
        for (auto Entry = Users.lower_bound(Name); Entry != Users.end() && Entry->first.starts_with(Name); ++Entry) {
            if (Entry->first.size() == Name.size() || Entry->first[Name.size()] == '/') {
                Found.insert(Entry->second.begin(), Entry->second.end());
            }
        }
        if (!Found.empty()) {
            return Found;
        }
        Name.resize(std::max(Name.rfind('/'), GameRoot.size() - 1));
    }
    return {std::string(Everybody)};
}

}  // namespace

core::Result<LevelFiles> FindLevelFiles(const fs::path& GameFolder) {
    const core::Result<ContentFolder> Content = OpenContentFolder(GameRoot, GameFolder / "content");
    if (!Content) {
        return core::Fail(Content.error());
    }
    const core::Result<platform::PakFileList> Files =
        platform::ListPakFiles({.Alias = "game", .Directory = PathToUtf8(Content->Folder), .SkipFolders = {"local"}});
    if (!Files) {
        return core::Fail(Files.error());
    }

    NamesOfOwners Named{{std::string(Everybody), {}}};
    for (const auto& [Name, File] : *Files) {
        // A scene in a folder of its own is a variant that a level opens, such as its night.
        if (Name.starts_with(SceneFolder) && Name.ends_with(SceneSuffix) && Name.rfind('/') < SceneFolder.size()) {
            Named[Name.substr(SceneFolder.size(), Name.size() - SceneFolder.size() - SceneSuffix.size())] = {Name};
        }
    }
    core::Result<NamesOfOwners> InCode = AddNamesInCode(std::move(Named), GameFolder);
    if (!InCode) {
        return core::Fail(std::move(InCode).error());
    }
    Named = *std::move(InCode);

    OwnersOfNames Users;
    const auto Follow = [&](const std::string& Owner) -> core::Result<void> {
        const core::Result<std::set<std::string>> Names = FollowNames(*Content, *Files, Named[Owner]);
        if (!Names) {
            return core::Fail(Names.error());
        }
        for (const std::string& Name : *Names) {
            Users[Name].insert(Owner);
        }
        return {};
    };
    LevelFiles Levels;
    for (const auto& [Level, Names] : Named) {
        if (Level == Everybody) {
            continue;
        }
        Levels[Level] = {};
        if (core::Result<void> Followed = Follow(Level); !Followed) {
            return core::Fail(std::move(Followed).error());
        }
    }
    // The engine reads some JSON files, such as styles, without anyone naming them.
    for (const auto& [Name, File] : *Files) {
        if (Name.ends_with(".json") && !Name.starts_with(CookedFolder) && !Users.contains(Name)) {
            Named[std::string(Everybody)].insert(Name);
        }
    }
    if (core::Result<void> Followed = Follow(std::string(Everybody)); !Followed) {
        return core::Fail(std::move(Followed).error());
    }

    OwnersOfNames CookedFileUsers;
    for (const auto& [Key, Asset] : Content->Assets().Members()) {
        CookedFileUsers[std::string(GameRoot) + CookedPathOf(Asset)].merge(FindOwners(Users, Key));
    }
    for (const auto& [Name, File] : *Files) {
        const auto Cooked = CookedFileUsers.find(Name);
        const Owners FileUsers = Cooked != CookedFileUsers.end() ? Cooked->second : FindOwners(Users, Name);
        if (FileUsers.size() == 1 && !FileUsers.contains(Everybody)) {
            Levels[*FileUsers.begin()].push_back(Name.substr(GameRoot.size()));
        }
    }
    return Levels;
}

}  // namespace plana::cooker
