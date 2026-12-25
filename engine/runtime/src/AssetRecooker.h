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
    // The key a file of the folder cooks to; empty for a file that is no source. The scan job calls it too.
    using FindCookKeyFunction = std::function<std::optional<std::string>(std::string_view ContentPath)>;

    // Files changed since the last run count as changed; without a last run the build cooked them as they are.
    AssetRecooker(std::filesystem::path InContentDirectory, FindCookKeyFunction InFindCookKey, core::JobSystem& InJobs);

    struct Outcome {
        std::string Source;
        core::Result<void> Cooked;
    };

    // Looks for changes from time to time and cooks one file at a time. Set when a cook just ended.
    [[nodiscard]] std::optional<Outcome> Update();

    [[nodiscard]] core::Json Inspect() const;

private:
    struct SourceScan;

    void KeepStamps();
    [[nodiscard]] std::optional<Outcome> FinishCook();
    [[nodiscard]] std::optional<Outcome> StartNextCook();

    std::filesystem::path ContentDirectory;
    FindCookKeyFunction FindCookKey;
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
