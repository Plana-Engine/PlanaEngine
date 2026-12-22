#pragma once

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::platform {
class ChildProcess;
}

namespace plana::runtime {

inline constexpr std::string_view GameAssetManifestPath = "game://cooked/asset_manifest.json";

[[nodiscard]] bool IsModelSource(std::string_view ContentPath);

// The key a file of a game's content folder cooks to, the same one the build gives it (cmake/PlanaGameProject.cmake).
[[nodiscard]] std::optional<std::string> FindGameCookKey(std::string_view ContentPath);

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

    CookProcess(const CookProcess&) = delete;
    CookProcess& operator=(const CookProcess&) = delete;
    CookProcess(CookProcess&&) noexcept;
    CookProcess& operator=(CookProcess&&) noexcept;
    ~CookProcess();

    // The cooker's report once it ended; empty while it runs.
    [[nodiscard]] std::optional<core::Result<core::Json>> TryGetReport();

private:
    explicit CookProcess(std::unique_ptr<platform::ChildProcess> InProcess);

    std::unique_ptr<platform::ChildProcess> Process;
    std::chrono::steady_clock::time_point Deadline;
};

}  // namespace plana::runtime
