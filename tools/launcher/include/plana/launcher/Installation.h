#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/launcher/ReleaseManifest.h"

namespace plana::launcher {

using ProductNames = std::set<std::string, std::less<>>;

// The folders of one installed engine:
//   <root>/engine/          the unpacked packs, and ai_agents/, which the Editor fills
//   <root>/kept_changes/    files the user had changed and an update replaced, by time
//   <root>/downloads/       archives being downloaded
//   <root>/installed.json   what is unpacked (ReleaseManifest)
class Installation final {
public:
    explicit Installation(std::filesystem::path InRoot);

    [[nodiscard]] const std::filesystem::path& GetRoot() const noexcept {
        return Root;
    }
    [[nodiscard]] std::filesystem::path GetEngineFolder() const;
    [[nodiscard]] std::filesystem::path GetDownloadFolder() const;
    [[nodiscard]] std::filesystem::path GetKeptChangesFolder() const;

    // nullopt when nothing is installed here.
    [[nodiscard]] core::Result<std::optional<ReleaseManifest>> ReadInstalled() const;

    // Unpacks Pack of Latest over the installed files and records it. Safe to repeat after a crash.
    // Returns how many files the user had changed; they are in GetKeptChangesFolder().
    [[nodiscard]] core::Result<u32> InstallPack(
        const ReleaseManifest& Latest,
        const ReleasePack& Pack,
        const std::filesystem::path& Archive
    ) const;

    // Call after every pack of Release that Products need is installed: deletes the other packs and records its
    // version. Returns how many files the user had changed, like InstallPack.
    [[nodiscard]] core::Result<u32> FinishUpdate(ReleaseManifest Release, const ProductNames& Products) const;

    // Makes the next update unpack every pack with a missing or changed file again. Returns their count.
    [[nodiscard]] core::Result<u32> MarkDamagedPacks() const;

    // Deletes what the launcher installed and the AI programs the Editor downloaded. Files the user added or changed
    // stay. Returns how many changed files stay.
    [[nodiscard]] core::Result<u32> RemoveInstalledFiles() const;

    // Windows cannot replace the file of a running program.
    [[nodiscard]] bool IsAnyProductRunning(const ReleaseManifest& Installed) const;

private:
    [[nodiscard]] core::Result<void> WriteInstalled(const ReleaseManifest& Installed) const;

    std::filesystem::path Root;
};

// nullptr when a pack of the product is not here.
[[nodiscard]] const ReleaseProduct* FindInstalledProduct(
    const std::optional<ReleaseManifest>& Installed,
    std::string_view Name
);

// The products of Latest that an update brings: those that are installed now.
[[nodiscard]] ProductNames ListChosenProducts(
    const std::optional<ReleaseManifest>& Installed,
    const ReleaseManifest& Latest
);

// The packs of Latest that Products need and Installed does not have.
[[nodiscard]] std::vector<const ReleasePack*> ListMissingPacks(
    const std::optional<ReleaseManifest>& Installed,
    const ReleaseManifest& Latest,
    const ProductNames& Products
);

}  // namespace plana::launcher
