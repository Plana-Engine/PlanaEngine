#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"

namespace plana::gameplay {
class IGameModule;
}

namespace plana::runtime {

class Runtime;

// The game module of a development build (CMake option PLANA_GAME_MODULE_DLL), loaded from a DLL beside the executable.
// It loads a copy, so a build can write the DLL while the game runs.
// Outlives every Runtime that runs its module.
class GameLibrary final {
public:
    // FileName: the DLL the build writes beside the executable.
    [[nodiscard]] static core::Result<GameLibrary> Load(std::string_view FileName);

    GameLibrary(GameLibrary&&) noexcept;
    GameLibrary& operator=(GameLibrary&&) = delete;
    GameLibrary(const GameLibrary&) = delete;
    GameLibrary& operator=(const GameLibrary&) = delete;
    ~GameLibrary();

    [[nodiscard]] gameplay::IGameModule& GetModule() const noexcept;

    // Goes on with the DLL as the last build wrote it: Engine, which runs this library's module, swaps to the new one
    // (Runtime::SwapGameModule), and the old DLL is unloaded. Returns what the new code could not take over. When the
    // new DLL does not load, the game goes on with the old one.
    [[nodiscard]] core::Result<std::vector<std::string>> Reload(Runtime& Engine);

private:
    struct LoadedCopy;
    GameLibrary(std::filesystem::path InBuiltFile, std::unique_ptr<LoadedCopy> InCurrent);
    [[nodiscard]] static core::Result<std::unique_ptr<LoadedCopy>> LoadCopy(const std::filesystem::path& BuiltFile);

    std::filesystem::path BuiltFile;
    std::unique_ptr<LoadedCopy> Current;
};

}  // namespace plana::runtime
