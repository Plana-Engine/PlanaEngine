#pragma once

#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::asset {
class AssetManager;
}  // namespace plana::asset

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::runtime {

// The cooked sound when there is one, else the source file.
[[nodiscard]] core::Result<std::vector<u8>> ReadSoundFile(
    const platform::VirtualFileSystem& Vfs,
    const asset::AssetManager& Assets,
    const core::SoundPath& Sound
);

}  // namespace plana::runtime
