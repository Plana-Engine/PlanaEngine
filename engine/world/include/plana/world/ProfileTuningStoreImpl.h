#pragma once

// Member definitions of world::ProfileTuningStore. Include this only from the .cpp that explicitly
// instantiates a store (see ProfileTuningStore.h).

#include <algorithm>
#include <exception>
#include <format>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/ProfileTuningStore.h"

namespace plana::world {

namespace profile_tuning_detail {

template <typename Traits>
[[nodiscard]] core::Json SerializeProfile(const typename Traits::Params& Profile) {
    return Traits::Params::DescribeType().ToJson(&Profile);
}

// Patches then validates a staged copy, so `InOutProfile` only changes on success.
template <typename Traits>
[[nodiscard]] core::Result<void> PatchProfile(typename Traits::Params& InOutProfile, const core::Json& Patch) {
    typename Traits::Params Staged = InOutProfile;
    if (core::Result<void> Written = Traits::Params::DescribeType().PatchFromJson(&Staged, Patch); !Written) {
        return Written;
    }
    if (core::Result<void> Valid = Traits::Validate(Staged); !Valid) {
        return Valid;
    }
    InOutProfile = std::move(Staged);
    return {};
}

}  // namespace profile_tuning_detail

template <typename Traits>
ProfileTuningStore<Traits>::ProfileTuningStore() {
    ResetDefaults();
}

template <typename Traits>
void ProfileTuningStore<Traits>::ResetDefaults() {
    DefaultProfileName = Traits::Policy.DefaultProfile;
    Profiles.clear();
    Profiles.emplace(DefaultProfileName, ParamsType{});
    FallbackProfile = ParamsType{};
    ++Revision;
}

template <typename Traits>
auto ProfileTuningStore<Traits>::GetProfile(core::StringId ProfileName) const -> const ParamsType& {
    if (!ProfileName.IsEmpty()) {
        const auto Found = Profiles.find(ProfileName);
        if (Found != Profiles.end()) {
            return Found->second;
        }
        // An empty name means "the default profile"; any other name that is missing is a mistake worth a warning.
        profile_tuning_detail::WarnUnknownProfileOnce(
            Traits::DomainKey(),
            ProfileName.GetText(),
            DefaultProfileName.GetText()
        );
    }
    const auto DefaultIt = Profiles.find(DefaultProfileName);
    if (DefaultIt != Profiles.end()) {
        return DefaultIt->second;
    }
    return FallbackProfile;
}

template <typename Traits>
bool ProfileTuningStore<Traits>::HasProfile(core::StringId ProfileName) const {
    return Profiles.contains(ProfileName);
}

template <typename Traits>
void ProfileTuningStore<Traits>::SetProfile(core::StringId ProfileName, const ParamsType& Params) {
    Profiles[ProfileName] = Params;
    ++Revision;
}

template <typename Traits>
core::Json ProfileTuningStore<Traits>::ToJson() const {
    std::vector<core::StringId> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames, {}, &core::StringId::GetText);

    core::Json ProfilesJson = core::Json::MakeObject();
    for (const core::StringId Name : SortedNames) {
        ProfilesJson[Name.GetText()] = profile_tuning_detail::SerializeProfile<Traits>(Profiles.at(Name));
    }
    return core::Json{
        {"schema_version", Traits::Policy.SchemaVersion},
        {"default_profile", DefaultProfileName.GetText()},
        {"profiles", std::move(ProfilesJson)},
    };
}

template <typename Traits>
core::Result<void> ProfileTuningStore<Traits>::FromJson(const core::Json& RootJson) {
    core::Result<ProfileTuningFile> Read = ReadProfileTuningFile(RootJson, Traits::Policy, Traits::DomainKey());
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    ProfileTuningFile File = *std::move(Read);
    ProfileTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (Traits::Policy.ResetFallbackOnLoad) {
        Staged.FallbackProfile = ParamsType{};
    }
    if (!File.DefaultProfile.empty()) {
        Staged.DefaultProfileName = core::StringId::FromText(File.DefaultProfile);
    }
    for (const auto& [ProfileName, ProfileFields] : File.Profiles) {
        ParamsType Profile = Staged.FallbackProfile;
        if (core::Result<void> Patched = profile_tuning_detail::PatchProfile<Traits>(Profile, *ProfileFields);
            !Patched) {
            return core::Fail(std::move(Patched).error().WithContext(std::format("profile '{}'", ProfileName)));
        }
        Staged.Profiles[core::StringId::FromText(ProfileName)] = std::move(Profile);
    }
    if (Staged.Profiles.empty()) {
        Staged.Profiles.emplace(Staged.DefaultProfileName, Staged.FallbackProfile);
    }
    if (const auto DefaultIt = Staged.Profiles.find(Staged.DefaultProfileName); DefaultIt != Staged.Profiles.end()) {
        Staged.FallbackProfile = DefaultIt->second;
    }
    Staged.Revision = Revision + 1u;
    *this = std::move(Staged);
    return {};
}

template <typename Traits>
core::Result<void> ProfileTuningStore<Traits>::PatchFromJson(const core::Json& FieldPatch, core::StringId ProfileName) {
    const std::string_view Label = Traits::DomainKey();
    if (!FieldPatch.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} patch must be a JSON object of fields", Label));
    }
    const core::StringId TargetName = ProfileName.IsEmpty() ? DefaultProfileName : ProfileName;
    const auto Target = Profiles.find(TargetName);
    if (Target == Profiles.end()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("{} has no profile '{}'", Label, TargetName.GetText())
        );
    }
    if (core::Result<void> Patched = profile_tuning_detail::PatchProfile<Traits>(Target->second, FieldPatch);
        !Patched) {
        return Patched;
    }
    if (TargetName == DefaultProfileName) {
        FallbackProfile = Target->second;
    }
    ++Revision;
    return {};
}

template <typename Traits>
core::Result<void> ProfileTuningStore<Traits>::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("failed reading '{}'", LogicalOrPhysicalPath));
    }
    std::optional<core::Json> ParsedText = core::Json::Parse(RawText);
    if (!ParsedText.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not valid JSON", LogicalOrPhysicalPath));
    }
    return FromJson(*ParsedText);
}

template <typename Traits>
core::Result<void> ProfileTuningStore<Traits>::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath
) const {
    const std::string Dump = core::ToCanonicalJsonText(ToJson());
    return Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump);
}

template <typename Traits>
core::Json ProfileTuningStore<Traits>::Inspect() const {
    return core::Json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName.GetText()},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

}  // namespace plana::world
