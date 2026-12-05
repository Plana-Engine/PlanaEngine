#pragma once

// Member definitions of world::ProfileTuningStore. Include this only from the .cpp that explicitly
// instantiates a store (see ProfileTuningStore.h).

#include <algorithm>
#include <exception>
#include <format>
#include <nlohmann/json.hpp>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/ProfileTuningStore.h"

namespace plana::world {

namespace profile_tuning_detail {

template <typename Traits>
[[nodiscard]] nlohmann::json SerializeProfile(const typename Traits::Params& Profile) {
    if constexpr (requires { Traits::SerializeProfile(Profile); }) {
        return Traits::SerializeProfile(Profile);
    } else {
        return Traits::Params::DescribeType().SerializeToJson(&Profile);
    }
}

// Patches then validates a staged copy, so `InOutProfile` only changes on success.
template <typename Traits>
[[nodiscard]] bool PatchProfile(
    typename Traits::Params& InOutProfile,
    const nlohmann::json& Patch,
    std::string& OutError
) {
    typename Traits::Params Staged = InOutProfile;
    if constexpr (requires { Traits::PatchProfile(Staged, Patch, OutError); }) {
        if (!Traits::PatchProfile(Staged, Patch, OutError)) {
            return false;
        }
    } else {
        if (!Traits::Params::DescribeType().PatchFromJson(&Staged, Patch, OutError)) {
            return false;
        }
    }
    if (!Traits::Validate(Staged, OutError)) {
        return false;
    }
    InOutProfile = std::move(Staged);
    return true;
}

}  // namespace profile_tuning_detail

template <typename Traits>
ProfileTuningStore<Traits>::ProfileTuningStore() {
    ResetDefaults();
}

template <typename Traits>
void ProfileTuningStore<Traits>::ResetDefaults() {
    DefaultProfileName = std::string(Traits::Policy.DefaultProfile);
    Profiles.clear();
    Profiles.emplace(DefaultProfileName, ParamsType{});
    FallbackProfile = ParamsType{};
    ++Revision;
}

template <typename Traits>
auto ProfileTuningStore<Traits>::GetProfile(std::string_view ProfileName) const -> const ParamsType& {
    if (!ProfileName.empty()) {
        const auto Found = Profiles.find(std::string(ProfileName));
        if (Found != Profiles.end()) {
            return Found->second;
        }
        // An empty name means "the default profile"; any other name that is missing is a mistake worth a warning.
        profile_tuning_detail::WarnUnknownProfileOnce(Traits::DomainKey(), ProfileName, DefaultProfileName);
    }
    const auto DefaultIt = Profiles.find(DefaultProfileName);
    if (DefaultIt != Profiles.end()) {
        return DefaultIt->second;
    }
    return FallbackProfile;
}

template <typename Traits>
bool ProfileTuningStore<Traits>::HasProfile(std::string_view ProfileName) const {
    return Profiles.contains(std::string(ProfileName));
}

template <typename Traits>
void ProfileTuningStore<Traits>::SetProfile(std::string ProfileName, const ParamsType& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

template <typename Traits>
nlohmann::json ProfileTuningStore<Traits>::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] = profile_tuning_detail::SerializeProfile<Traits>(Profiles.at(Name));
    }
    return nlohmann::json{
        {"schema_version", Traits::Policy.SchemaVersion},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

template <typename Traits>
bool ProfileTuningStore<Traits>::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = std::format("{} root must be a JSON object", Traits::DomainKey());
        return false;
    }
    ProfileTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (Traits::Policy.ResetFallbackOnLoad) {
        Staged.FallbackProfile = ParamsType{};
    }
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    if (Staged.Profiles.empty()) {
        if (Traits::Policy.RequireProfileOnLoad) {
            OutError = std::format("{} must contain at least one profile", Traits::DomainKey());
            return false;
        }
        Staged.Profiles.emplace(Staged.DefaultProfileName, Staged.FallbackProfile);
    }
    Staged.Revision = Revision + 1u;
    *this = std::move(Staged);
    return true;
}

template <typename Traits>
bool ProfileTuningStore<Traits>::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    const std::string_view Label = Traits::DomainKey();
    if (!PatchJson.is_object()) {
        OutError = std::format("{} patch must be a JSON object", Label);
        return false;
    }

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;

    const bool HasEnvelope =
        PatchJson.contains("schema_version") || PatchJson.contains("default_profile") || PatchJson.contains("profiles");

    if (HasEnvelope) {
        for (const auto& [Key, Value] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Value.is_number_integer()) {
                    OutError = "schema_version must be an integer";
                    return false;
                }
                const i32 Version = Value.get<i32>();
                if (Traits::Policy.StrictSchemaVersion ? (Version != Traits::Policy.SchemaVersion) : (Version < 1)) {
                    OutError = std::format("unsupported {} schema_version {}", Label, Version);
                    return false;
                }
            } else if (Key == "default_profile") {
                if (!Value.is_string() || Value.get_ref<const std::string&>().empty()) {
                    OutError = "default_profile must be a non-empty string";
                    return false;
                }
                NextDefault = Value.get<std::string>();
            } else if (Key == "profiles") {
                if (!Value.is_object()) {
                    OutError = "'profiles' must be a JSON object";
                    return false;
                }
                for (const auto& [ProfileName, ProfilePatch] : Value.items()) {
                    ParamsType Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfileName); Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!profile_tuning_detail::PatchProfile<Traits>(Base, ProfilePatch, OutError)) {
                        OutError = std::format("profile '{}': {}", ProfileName, OutError);
                        return false;
                    }
                    NextProfiles[ProfileName] = std::move(Base);
                }
            } else {
                OutError = std::format("unknown {} key '{}'", Label, Key);
                return false;
            }
        }
    } else {
        // A bare field patch applies to the default profile, for ergonomic live tuning.
        ParamsType Base = GetProfile(NextDefault);
        if (!profile_tuning_detail::PatchProfile<Traits>(Base, PatchJson, OutError)) {
            return false;
        }
        NextProfiles[NextDefault] = std::move(Base);
    }

    DefaultProfileName = std::move(NextDefault);
    Profiles = std::move(NextProfiles);
    if (const auto DefaultIt = Profiles.find(DefaultProfileName); DefaultIt != Profiles.end()) {
        FallbackProfile = DefaultIt->second;
    }
    ++Revision;
    return true;
}

template <typename Traits>
bool ProfileTuningStore<Traits>::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("failed reading '{}'", LogicalOrPhysicalPath);
        return false;
    }
    nlohmann::json Parsed;
    try {
        Parsed = nlohmann::json::parse(RawText);
    } catch (const std::exception& Ex) {
        OutError = std::format("JSON parse error in '{}': {}", LogicalOrPhysicalPath, Ex.what());
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

template <typename Traits>
bool ProfileTuningStore<Traits>::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Dump = core::ToCanonicalJsonText(ToJson());
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump)) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

template <typename Traits>
nlohmann::json ProfileTuningStore<Traits>::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

}  // namespace plana::world
