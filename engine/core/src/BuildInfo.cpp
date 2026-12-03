#include "plana/core/BuildInfo.h"

#include "BuildCommitGenerated.h"

#if !defined(PLANA_BUILD_CONFIG)
#define PLANA_BUILD_CONFIG "unknown"
#endif

namespace plana::core {

BuildInfo GetBuildInfo() noexcept {
    return BuildInfo{
        .Commit = PLANA_BUILD_COMMIT,
        .Dirty = PLANA_BUILD_DIRTY,
        .Config = PLANA_BUILD_CONFIG,
    };
}

}  // namespace plana::core
