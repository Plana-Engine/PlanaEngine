#include "plana/world/ProfileTuningStore.h"

#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "plana/core/Log.h"

namespace plana::world::profile_tuning_detail {

void WarnUnknownProfileOnce(
    std::string_view DomainKey,
    std::string_view ProfileName,
    std::string_view UsedProfileName
) {
    // One line per (domain, name) for the life of the process: GetProfile runs every tick, and a typo stays a typo.
    static std::mutex WarnedMutex;
    static std::set<std::pair<std::string, std::string>, std::less<>> Warned;
    {
        const std::scoped_lock Lock(WarnedMutex);
        if (!Warned.emplace(std::string(DomainKey), std::string(ProfileName)).second) {
            return;
        }
    }
    PLANA_LOG_WARN(
        "Tuning",
        "{} has no profile '{}'; using '{}' instead (check the tuning_profile name)",
        DomainKey,
        ProfileName,
        UsedProfileName
    );
}

}  // namespace plana::world::profile_tuning_detail
