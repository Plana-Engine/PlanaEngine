#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct GamePackageRequest {
    std::string BinDirectory;  // of a shipping build
    std::string GameName;
    std::string GameSourceDirectory;  // games/<GameName> of the checkout
    std::string OutputDirectory;
};

struct GamePackageSummary {
    std::string PakPath;
    u32 PackedFileCount = 0;
};

// Packages the game GameName of the shipping build whose binaries are in BinDirectory into OutputDirectory, a folder
// that runs on its own and holds only the game's executable (BinDirectory/projects.json names it; shipping builds link
// every library into it) and the folder platform::PackageDataFolderName with:
//   - <GameName>.pak: engine://, cooked://, game:// content and shader:// (the cooked SPIR-V that plana --cook-shaders
//     wrote into BinDirectory/shaders/cooked and the shader data files), which VirtualFileSystem mounts from there.
//     Of the cooked engine assets only those the game can load go in: the ones that its content, the C++ in
//     GameSourceDirectory or an asset already chosen names as "engine://...",
//   - ThirdPartyNotices.txt: the licenses of the libraries the game links (the build staged them in
//     BinDirectory/licenses) and every file of the content and shader folders whose name starts with "license".
// Fails without writing anything when OutputDirectory already holds files, when a shader, content or license folder is
// missing, or when a content JSON file names a local-only path ('engine://local/', 'game://local/'): local/ folders
// hold assets that may not be redistributed (AGENTS.md rule local-only-content), so they never go into a package.
[[nodiscard]] core::Result<GamePackageSummary> PackageGame(const GamePackageRequest& Request);

}  // namespace plana::cooker
