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

class GameLibrary final {
public:
    [[nodiscard]] static core::Result<GameLibrary> Load(std::string_view FileName);

    GameLibrary(GameLibrary&&) noexcept;
    GameLibrary& operator=(GameLibrary&&) = delete;
    GameLibrary(const GameLibrary&) = delete;
    GameLibrary& operator=(const GameLibrary&) = delete;
    ~GameLibrary();

    [[nodiscard]] gameplay::IGameModule& GetModule() const noexcept;

    [[nodiscard]] core::Result<std::vector<std::string>> Reload(Runtime& Engine);

private:
    struct LoadedCopy;
    GameLibrary(std::filesystem::path InBuiltFile, std::unique_ptr<LoadedCopy> InCurrent);
    [[nodiscard]] static core::Result<std::unique_ptr<LoadedCopy>> LoadCopy(const std::filesystem::path& BuiltFile);

    std::filesystem::path BuiltFile;
    std::unique_ptr<LoadedCopy> Current;
};

}  // namespace plana::runtime
