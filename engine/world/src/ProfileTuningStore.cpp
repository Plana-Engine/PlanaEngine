#include "plana/world/ProfileTuningStore.h"

#include <format>
#include <mutex>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <utility>

#include "plana/core/Log.h"

namespace plana::world {

bool ReadProfileTuningFile(
    const nlohmann::json& RootJson,
    const ProfileTuningPolicy& Policy,
    std::string_view Label,
    ProfileTuningFile& OutFile,
    std::string& OutError
) {
    if (!RootJson.is_object()) {
        OutError = std::format("{} root must be a JSON object", Label);
        return false;
    }
    ProfileTuningFile File;
    for (const auto& [Key, Value] : RootJson.items()) {
        if (Key == "schema_version") {
            if (!Value.is_number_integer()) {
                OutError = "schema_version must be an integer";
                return false;
            }
            const i32 Version = Value.get<i32>();
            if (Policy.StrictSchemaVersion ? (Version != Policy.SchemaVersion) : (Version < 1)) {
                OutError = std::format("unsupported {} schema_version {}", Label, Version);
                return false;
            }
        } else if (Key == "default_profile") {
            if (!Value.is_string() || Value.get_ref<const std::string&>().empty()) {
                OutError = "default_profile must be a non-empty string";
                return false;
            }
            File.DefaultProfile = Value.get<std::string>();
        } else if (Key == "profiles") {
            if (!Value.is_object()) {
                OutError = "'profiles' must be a JSON object";
                return false;
            }
            for (const auto& [ProfileName, ProfileFields] : Value.items()) {
                File.Profiles.emplace_back(ProfileName, &ProfileFields);
            }
        } else {
            OutError =
                std::format("unknown {} key '{}' (a file holds schema_version, default_profile, profiles)", Label, Key);
            return false;
        }
    }
    if (File.Profiles.empty() && Policy.RequireProfileOnLoad) {
        OutError = std::format("{} must contain at least one profile", Label);
        return false;
    }
    OutFile = std::move(File);
    return true;
}

namespace profile_tuning_detail {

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

}  // namespace profile_tuning_detail

}  // namespace plana::world
