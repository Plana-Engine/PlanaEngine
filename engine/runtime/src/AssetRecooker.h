#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "plana/core/JobSystem.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/runtime/AssetCooking.h"

namespace plana::runtime {

// Cooks the source files of one content folder, the game's or the engine's, that change while the engine runs. The
// cooked asset manifest then changes, and its reload swaps the assets.
class AssetRecooker {
public:
    // Whether a file of the folder is cooked. The scan job calls it too.
    using IsCookedFunction = std::function<bool(std::string_view ContentPath)>;

    // Files changed since the last run count as changed; without a last run the build cooked them as they are.
    // ContentRoot is what names the folder in keys, engine:// or game://.
    AssetRecooker(
        std::filesystem::path InContentDirectory,
        std::string_view InContentRoot,
        IsCookedFunction InIsCooked,
        core::JobSystem& InJobs
    );

    struct Outcome {
        std::string Source;
        core::Result<void> Cooked;
    };

    // Looks for changes from time to time and cooks one file at a time. Set when a cook just ended.
    [[nodiscard]] std::optional<Outcome> Update();

    // Cooks the files again whose last cook failed: what was wrong may be outside them.
    void RetryFailed();

    [[nodiscard]] core::Json Inspect() const;

private:
    struct SourceScan;

    void KeepStamps();
    [[nodiscard]] std::optional<Outcome> FinishCook();
    [[nodiscard]] std::optional<Outcome> StartNextCook();

    std::filesystem::path ContentDirectory;
    std::string ContentRoot;
    IsCookedFunction IsCooked;
    core::JobSystem& Jobs;
    // The scan job alone touches this until ScanJob is complete.
    std::shared_ptr<SourceScan> Scan;
    core::JobHandle ScanJob;
    core::Timer ScanTimer;
    std::set<std::string> Waiting;
    std::string CookingSource;
    // The next run cooks them again.
    std::set<std::string> FailedSources;
    std::optional<CookProcess> Cooking;
    u64 CookedCount = 0;
};

}  // namespace plana::runtime
