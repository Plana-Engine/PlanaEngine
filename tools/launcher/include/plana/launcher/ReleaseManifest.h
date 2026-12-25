#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::launcher {

// A file uploaded to a release. A file that did not change keeps the tag of the older release that holds it, so an
// update downloads only what changed.
struct ReleaseAsset {
    std::string ReleaseTag;
    std::string FileName;
    u64 Size = 0;
    std::string Sha256;
};

struct ReleaseFile {
    // Below the engine folder, with '/'.
    std::string Path;
    u64 Size = 0;
    std::string Sha256;
};

// One .tar.gz: a part of the engine that changes together (scripts/release/build_release.py decides the split).
struct ReleasePack {
    std::string Name;
    ReleaseAsset Archive;
    std::vector<ReleaseFile> Files;
};

// Something the launcher can start: the Editor or a sample game.
struct ReleaseProduct {
    std::string Name;
    std::string DisplayName;
    std::string Description;
    std::string Executable;
    std::string DefaultScene;
    // False for the Editor itself, which cannot be played.
    bool IsGame = false;
    // The packs that only the products naming them need: the user chooses these products one by one. Everybody gets the
    // packs that no product names.
    std::vector<std::string> Packs;
};

// manifest.json of a release, written by scripts/release/build_release.py. installed.json keeps the same format for
// what is on disk.
struct ReleaseManifest {
    // Numbers with dots, such as 0.1.12. Empty in installed.json while the first install is unfinished.
    std::string Version;
    std::string ReleaseDate;
    std::string Title;
    std::vector<std::string> Notes;
    // The installer, which is also the launcher.
    ReleaseAsset Launcher;
    std::vector<ReleaseProduct> Products;
    std::vector<ReleasePack> Packs;
};

[[nodiscard]] core::Result<ReleaseManifest> ParseReleaseManifest(std::string_view Text);
[[nodiscard]] std::string WriteReleaseManifest(const ReleaseManifest& Manifest);

[[nodiscard]] bool IsOlderVersion(std::string_view Version, std::string_view Than);

[[nodiscard]] const ReleasePack* FindPack(const ReleaseManifest& Manifest, std::string_view Name);
[[nodiscard]] const ReleaseProduct* FindProduct(const ReleaseManifest& Manifest, std::string_view Name);

}  // namespace plana::launcher
