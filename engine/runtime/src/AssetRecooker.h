#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "plana/core/JobSystem.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/runtime/AssetCooking.h"

namespace plana::runtime {

// Cooks the source files of a game's content folder that change while the game runs. The cooked asset manifest then
// changes, and its reload swaps the assets.
class AssetRecooker {
public:
    // Files as they are now count as cooked: the build cooked them.
    AssetRecooker(std::filesystem::path InContentDirectory, core::JobSystem& InJobs);

    // Looks for changes from time to time and cooks one file at a time. True when a cook just ended well.
    [[nodiscard]] bool Update();

    [[nodiscard]] core::Json Inspect() const;

private:
    struct SourceScan;

    [[nodiscard]] bool FinishCook();
    void KeepOldAsset(const core::Error& Problem);
    void StartNextCook();

    std::filesystem::path ContentDirectory;
    core::JobSystem& Jobs;
    // The scan job alone touches this until ScanJob is complete.
    std::shared_ptr<SourceScan> Scan;
    core::JobHandle ScanJob;
    core::Timer ScanTimer;
    std::set<std::string> Waiting;
    std::string CookingSource;
    std::optional<CookProcess> Cooking;
    u64 CookedCount = 0;
    // Why each source still keeps its old cooked asset.
    std::map<std::string, std::string> FailureBySource;
};

}  // namespace plana::runtime
