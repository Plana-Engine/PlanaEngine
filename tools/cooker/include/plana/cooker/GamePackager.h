#pragma once

#include <string>
#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct GamePackageSummary {
    std::string PakPath;
    u32 PackedFileCount = 0;
};

// Packages the game GameName of the shipping build whose binaries are in BinDirectory into OutputDirectory, a folder
// that runs on its own and holds only the game's executable (BinDirectory/projects.json names it; shipping builds link
// every library into it) and the folder platform::PackageDataFolderName with:
//   - <GameName>.pak: engine://, cooked://, game:// content and shader:// (the cooked SPIR-V that plana --cook-shaders
//     wrote into BinDirectory/shaders/cooked and the shader data files), which VirtualFileSystem mounts from there,
//   - ThirdPartyNotices.txt: the licenses of the libraries the game links (the build staged them in
//     BinDirectory/licenses) and every file of the content and shader folders whose name starts with "license".
// Fails without writing anything when OutputDirectory already holds files, when a shader, content or license folder is
// missing, or when a content JSON file names a local-only path ('engine://local/', 'game://local/'): local/ folders
// hold assets that may not be redistributed (AGENTS.md rule local-only-content), so they never go into a package.
[[nodiscard]] core::Result<GamePackageSummary> PackageGame(
    std::string_view BinDirectory,
    std::string_view GameName,
    std::string_view OutputDirectory
);

}  // namespace plana::cooker
