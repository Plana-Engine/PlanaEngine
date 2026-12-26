#pragma once

#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::cooker {

struct AssetName {
    std::string Name;
    std::string_view Before;  // the text in front of the name
};

// The names in Text that begin with Root ("engine://" or "game://").
[[nodiscard]] std::vector<AssetName> FindAssetNames(std::string_view Text, std::string_view Root);

struct ContentFolder {
    std::string_view Root;  // what the names of its files begin with
    std::filesystem::path Folder;
    core::Json Manifest;

    [[nodiscard]] const core::Json& Assets() const noexcept;
    [[nodiscard]] const core::Json& Models() const noexcept;
    [[nodiscard]] std::filesystem::path FileOf(std::string_view Name) const;
    [[nodiscard]] bool HasFile(std::string_view Name) const;
};

// Fails when nothing in Folder is cooked.
[[nodiscard]] core::Result<ContentFolder> OpenContentFolder(std::string_view Root, const std::filesystem::path& Folder);

// Collects names of one content folder, what those name in turn, and the cooked files of the assets among them.
class AssetFollower {
public:
    explicit AssetFollower(const ContentFolder& InContent)
        : Content(InContent) {}

    void AddNames(std::string_view Text);
    void Add(std::string Name);
    void AddAssetsUnder(std::string_view Start);

    [[nodiscard]] core::Result<void> Follow();

    [[nodiscard]] const std::set<std::string>& GetNames() const noexcept {
        return Names;
    }
    [[nodiscard]] const std::set<std::string>& GetCookedPaths() const noexcept {
        return CookedPaths;
    }

private:
    [[nodiscard]] core::Result<void> FollowName(const std::string& Name);
    [[nodiscard]] core::Result<void> AddNamesInFile(const std::filesystem::path& File);
    void AddSkeletonAndAvatar(const std::string& Key);

    const ContentFolder& Content;
    std::set<std::string> Names;
    std::vector<std::string> Waiting;
    std::set<std::string> CookedPaths;
};

}  // namespace plana::cooker
