#include "SoundFile.h"

#include <string>

#include "plana/asset/AssetManager.h"
#include "plana/platform/FileSystem.h"

namespace plana::runtime {

core::Result<std::vector<u8>> ReadSoundFile(
    const platform::VirtualFileSystem& Vfs,
    const asset::AssetManager& Assets,
    const core::SoundPath& Sound
) {
    if (const std::string Cooked = Assets.ResolveCookedPath(Sound.GetPath()); !Cooked.empty()) {
        if (core::Result<std::vector<u8>> Bytes = Vfs.ReadBytes(Cooked)) {
            return Bytes;
        }
    }
    return Vfs.ReadBytes(Sound.GetPath());
}

}  // namespace plana::runtime
