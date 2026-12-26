#pragma once

#include <array>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::platform {
class ChildProcess;
}

namespace plana::runtime {

inline constexpr std::string_view EngineAssetManifestPath = "engine://cooked/asset_manifest.json";
inline constexpr std::string_view GameAssetManifestPath = "game://cooked/asset_manifest.json";

// The models plana_cooker reads.
inline constexpr std::array<std::string_view, 4> ModelExtensions = {".gltf", ".glb", ".vrm", ".fbx"};

// A cooked file's key is its own path, game://<path in content/> or engine://<path in content/>.

// Whether the build cooks a file of a game's content folder (cmake/PlanaGameProject.cmake).
[[nodiscard]] bool IsCookedGameFile(std::string_view ContentPath);

// The files of the engine's content folder that the build cooks. The build writes the list beside its programs
// (tools/cooker/CMakeLists.txt).
using EngineCookedFiles = std::set<std::string, std::less<>>;
[[nodiscard]] core::Result<EngineCookedFiles> ReadEngineCookedFiles();

// The files a .gltf names, relative to it as written.
[[nodiscard]] core::Result<std::vector<std::string>> ListGltfFiles(const std::filesystem::path& Gltf);

[[nodiscard]] std::filesystem::path FindCooker();

// One run of plana_cooker beside this program; dropping it stops the cooker.
class CookProcess {
public:
    [[nodiscard]] static core::Result<CookProcess> Start(
        const std::filesystem::path& Source,
        const std::filesystem::path& CookedDirectory,
        std::string_view Key
    );

    // Reports the image files an .fbx needs beside it: {"Found": [paths], "Missing": [names]}.
    [[nodiscard]] static core::Result<CookProcess> StartFbxTextureList(const std::filesystem::path& Fbx);

    CookProcess(const CookProcess&) = delete;
    CookProcess& operator=(const CookProcess&) = delete;
    CookProcess(CookProcess&&) noexcept;
    CookProcess& operator=(CookProcess&&) noexcept;
    ~CookProcess();

    // The cooker's report once it ended; empty while it runs. Logs the warnings the report carries.
    [[nodiscard]] std::optional<core::Result<core::Json>> TryGetReport();

private:
    [[nodiscard]] static core::Result<CookProcess> StartCooker(
        std::vector<std::string> Arguments,
        std::string_view Key
    );
    CookProcess(std::unique_ptr<platform::ChildProcess> InProcess, std::string_view InKey);

    std::unique_ptr<platform::ChildProcess> Process;
    std::string Key;
    std::chrono::steady_clock::time_point Deadline;
};

}  // namespace plana::runtime
