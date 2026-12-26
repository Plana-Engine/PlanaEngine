#include "AssetFollower.h"

#include <system_error>
#include <utility>

#include "CookerFiles.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

namespace fs = std::filesystem;

namespace {

[[nodiscard]] constexpr bool IsNameCharacter(char Letter) noexcept {
    return (Letter >= 'a' && Letter <= 'z') || (Letter >= 'A' && Letter <= 'Z') || (Letter >= '0' && Letter <= '9') ||
        Letter == '_' || Letter == '-' || Letter == '.' || Letter == '/';
}

}  // namespace

std::vector<AssetName> FindAssetNames(std::string_view Text, std::string_view Root) {
    std::vector<AssetName> Names;
    for (usize Start = Text.find(Root); Start != std::string_view::npos; Start = Text.find(Root, Start)) {
        usize End = Start + Root.size();
        while (End < Text.size() && IsNameCharacter(Text[End])) {
            ++End;
        }
        Names.push_back({.Name = std::string(Text.substr(Start, End - Start)), .Before = Text.substr(0, Start)});
        Start = End;
    }
    return Names;
}

const core::Json& ContentFolder::Assets() const noexcept {
    return Manifest["assets"];
}

const core::Json& ContentFolder::Models() const noexcept {
    return Manifest["models"];
}

fs::path ContentFolder::FileOf(std::string_view Name) const {
    return Folder / Utf8ToPath(Name.substr(Root.size()));
}

bool ContentFolder::HasFile(std::string_view Name) const {
    std::error_code Ec;
    return fs::is_regular_file(FileOf(Name), Ec);
}

core::Result<ContentFolder> OpenContentFolder(std::string_view Root, const fs::path& Folder) {
    core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(Folder / "cooked"));
    if (!Manifest) {
        return core::Fail(std::move(Manifest).error());
    }
    return ContentFolder{.Root = Root, .Folder = Folder, .Manifest = *std::move(Manifest)};
}

void AssetFollower::AddNames(std::string_view Text) {
    for (AssetName& Found : FindAssetNames(Text, Content.Root)) {
        Add(std::move(Found.Name));
    }
}

void AssetFollower::Add(std::string Name) {
    if (Names.insert(Name).second) {
        Waiting.push_back(std::move(Name));
    }
}

void AssetFollower::AddAssetsUnder(std::string_view Start) {
    for (const auto& [Key, Asset] : Content.Assets().Members()) {
        if (Key.starts_with(Start)) {
            Add(Key);
        }
    }
}

core::Result<void> AssetFollower::Follow() {
    while (!Waiting.empty()) {
        const std::string Name = std::move(Waiting.back());
        Waiting.pop_back();
        if (core::Result<void> Followed = FollowName(Name); !Followed) {
            return Followed;
        }
    }
    return {};
}

core::Result<void> AssetFollower::FollowName(const std::string& Name) {
    if (const core::Json* Asset = Content.Assets().Find(Name); Asset != nullptr) {
        CookedPaths.insert(CookedPathOf(*Asset));
        AddSkeletonAndAvatar(Name);
        // A cooked mesh names its materials and a material its textures, in the metadata of the cooked file.
        return AddNamesInFile(Content.Folder / Utf8ToPath(CookedPathOf(*Asset)));
    }
    if (const core::Json* Model = Content.Models().Find(Name); Model != nullptr) {
        AddNames(core::ToCompactJsonText(*Model));
    }
    if (Name.ends_with(".json") && Content.HasFile(Name)) {
        return AddNamesInFile(Content.FileOf(Name));
    }
    return {};
}

core::Result<void> AssetFollower::AddNamesInFile(const fs::path& File) {
    const core::Result<std::string> Bytes = platform::ReadFileText(File);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    AddNames(*Bytes);
    return {};
}

// The engine finds a character's skeleton and avatar by the name of its mesh or of each other.
void AssetFollower::AddSkeletonAndAvatar(const std::string& Key) {
    const std::string Model = Key.substr(0, Key.rfind('/'));
    if (Content.Models().Contains(Model) && !Key.contains("/anim_")) {
        AddAssetsUnder(Model + "/skeleton");
        AddAssetsUnder(Model + "/avatar");
    }
}

}  // namespace plana::cooker
