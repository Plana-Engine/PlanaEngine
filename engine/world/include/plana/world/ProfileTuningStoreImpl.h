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
    const std::string_view Label = Traits::DomainKey();
    if (!RootJson.is_object()) {
        OutError = std::format("{} root must be a JSON object", Label);
        return false;
    }
    ProfileTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (Traits::Policy.ResetFallbackOnLoad) {
        Staged.FallbackProfile = ParamsType{};
    }
    for (const auto& [Key, Value] : RootJson.items()) {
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
            Staged.DefaultProfileName = Value.get<std::string>();
        } else if (Key == "profiles") {
            if (!Value.is_object()) {
                OutError = "'profiles' must be a JSON object";
                return false;
            }
            for (const auto& [ProfileName, ProfileFields] : Value.items()) {
                ParamsType Profile = Staged.FallbackProfile;
                if (!profile_tuning_detail::PatchProfile<Traits>(Profile, ProfileFields, OutError)) {
                    OutError = std::format("profile '{}': {}", ProfileName, OutError);
                    return false;
                }
                Staged.Profiles[ProfileName] = std::move(Profile);
            }
        } else {
            OutError =
                std::format("unknown {} key '{}' (a file holds schema_version, default_profile, profiles)", Label, Key);
            return false;
        }
    }
    if (Staged.Profiles.empty()) {
        if (Traits::Policy.RequireProfileOnLoad) {
            OutError = std::format("{} must contain at least one profile", Label);
            return false;
        }
        Staged.Profiles.emplace(Staged.DefaultProfileName, Staged.FallbackProfile);
    }
    if (const auto DefaultIt = Staged.Profiles.find(Staged.DefaultProfileName); DefaultIt != Staged.Profiles.end()) {
        Staged.FallbackProfile = DefaultIt->second;
    }
    Staged.Revision = Revision + 1u;
    *this = std::move(Staged);
    return true;
}

template <typename Traits>
bool ProfileTuningStore<Traits>::PatchFromJson(
    const nlohmann::json& FieldPatch,
    std::string& OutError,
    std::string_view ProfileName
) {
    const std::string_view Label = Traits::DomainKey();
    if (!FieldPatch.is_object()) {
        OutError = std::format("{} patch must be a JSON object of fields", Label);
        return false;
    }
    const std::string TargetName = ProfileName.empty() ? DefaultProfileName : std::string(ProfileName);
    const auto Target = Profiles.find(TargetName);
    if (Target == Profiles.end()) {
        OutError = std::format("{} has no profile '{}'", Label, TargetName);
        return false;
    }
    if (!profile_tuning_detail::PatchProfile<Traits>(Target->second, FieldPatch, OutError)) {
        return false;
    }
    if (TargetName == DefaultProfileName) {
        FallbackProfile = Target->second;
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
