#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/platform/FolderWatcher.h"
#include "plana/runtime/AssetCooking.h"

namespace plana::runtime {

// Cooks the source files of one content folder, the game's or the engine's, that change while the engine runs. The
// cooked asset manifest then changes, and its reload swaps the assets.
class AssetRecooker {
public:
    // Whether a file of the folder is cooked. The scan job calls it too.
    using IsCookedFunction = std::function<bool(std::string_view ContentPath)>;

    // Files as they are now count as cooked: the build cooked them. ContentRoot is what names the folder in keys,
    // engine:// or game://.
    AssetRecooker(
        const std::filesystem::path& InContentDirectory,
        std::string_view InContentRoot,
        IsCookedFunction InIsCooked,
        core::JobSystem& InJobs
    );

    struct Outcome {
        std::string Source;
        core::Result<void> Cooked;
    };

    // Cooks one file at a time. Set when a cook just ended.
    [[nodiscard]] std::optional<Outcome> Update();

    [[nodiscard]] core::Json Inspect() const;

private:
    struct SourceScan;

    [[nodiscard]] std::optional<Outcome> FinishCook();
    [[nodiscard]] std::optional<Outcome> StartNextCook();

    std::filesystem::path ContentDirectory;
    std::string ContentRoot;
    IsCookedFunction IsCooked;
    core::JobSystem& Jobs;
    platform::FolderWatcher Folder;
    // The scan job alone touches this until ScanJob is complete.
    std::shared_ptr<SourceScan> Scan;
    core::JobHandle ScanJob;
    std::set<std::string> Waiting;
    std::string CookingSource;
    std::optional<CookProcess> Cooking;
    u64 CookedCount = 0;
};

}  // namespace plana::runtime
