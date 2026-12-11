#pragma once

#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

// The name of the one profile a domain's code defines, unless its policy names another.
inline constexpr core::StringId DefaultTuningProfile = "default"_id;

// Per-domain knobs of a ProfileTuningStore. The defaults are the strict contract (one schema
// version, a load must define at least one profile).
struct ProfileTuningPolicy {
    // Written as "schema_version" by ToJson().
    i32 SchemaVersion = 1;
    // true: only SchemaVersion is accepted. false: any positive integer is accepted.
    bool StrictSchemaVersion = true;
    // true: FromJson rejects a document without profiles. false: it falls back to one
    // default-named profile holding the fallback parameters.
    bool RequireProfileOnLoad = true;
    // true: FromJson patches each profile on top of default-constructed parameters, so a field
    // removed from the file returns to its default. false: it patches on top of the previously
    // loaded default profile.
    bool ResetFallbackOnLoad = false;
    // The one profile the code defines: default-constructed parameters under this name. Every other profile
    // exists only in the domain's JSON file, so no tuning value lives in both C++ and JSON (AGENTS.md rule
    // `tuning-single-source`).
    core::StringId DefaultProfile = DefaultTuningProfile;
};

// A profile tuning file split into its parts: the default profile name (empty when the file names none) and each
// profile's field object, in file order.
struct ProfileTuningFile {
    std::string DefaultProfile;
    std::vector<std::pair<std::string, const core::Json*>> Profiles;
};

// Reads the file format (`schema_version` / `default_profile` / `profiles`) of one profiled domain; any other key, a
// foreign schema version or a non-object profile fails. The field objects point into RootJson.
[[nodiscard]] core::Result<ProfileTuningFile> ReadProfileTuningFile(
    const core::Json& RootJson,
    const ProfileTuningPolicy& Policy,
    std::string_view Label
);

namespace profile_tuning_detail {

// Logs once per (domain, profile name) that a component asked for a profile the store does not have.
void WarnUnknownProfileOnce(std::string_view DomainKey, std::string_view ProfileName, std::string_view UsedProfileName);

}  // namespace profile_tuning_detail

// Named-profile `Tuning` store: a default profile name plus a map of reflected parameter structs,
// with transactional JSON load/patch, VFS file IO and Inspect(). Every profiled tuning domain
// (character, ragdoll, camera, toon/post_process/environment, game modules) is one instantiation.
//
// `Traits` supplies what differs per domain:
//   using Params = <reflected struct with static DescribeType()>;
//   static constexpr ProfileTuningPolicy Policy{...};
//   static std::string_view DomainKey();           // label used in error messages
//   static core::Result<void> Validate(const Params& Candidate);
//
// Member definitions live in ProfileTuningStoreImpl.h; the .cpp that defines the Traits functions
// includes it and explicitly instantiates the store (`template class ProfileTuningStore<Traits>;`),
// so headers that only name the store need only plana/core/Json.h.
template <typename Traits>
class ProfileTuningStore {
public:
    using TraitsType = Traits;
    using ParamsType = typename Traits::Params;

    ProfileTuningStore();

    void ResetDefaults();

    // Returns the named profile, else the default profile, else the fallback parameters. The empty id is the default
    // profile.
    [[nodiscard]] const ParamsType& GetProfile(core::StringId ProfileName) const;
    [[nodiscard]] bool HasProfile(core::StringId ProfileName) const;
    [[nodiscard]] core::StringId GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }

    void SetProfile(core::StringId ProfileName, const ParamsType& Params);

    // Bumped by every successful mutation; consumers cache derived state against it.
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] core::Json ToJson() const;
    // Replaces every profile from the file format (`schema_version` / `default_profile` / `profiles`). On failure
    // the store is left untouched.
    [[nodiscard]] core::Result<void> FromJson(const core::Json& RootJson);
    // Patches fields of one existing profile: ProfileName, or the default profile when it is empty. FieldPatch holds
    // only fields of the profile struct. On failure the store is left untouched.
    [[nodiscard]] core::Result<void> PatchFromJson(const core::Json& FieldPatch, core::StringId ProfileName = {});

    [[nodiscard]] core::Result<void> LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    );
    [[nodiscard]] core::Result<void> SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    ) const;

    [[nodiscard]] core::Json Inspect() const;

private:
    core::StringId DefaultProfileName;
    std::unordered_map<core::StringId, ParamsType, core::StringIdHasher> Profiles;
    ParamsType FallbackProfile{};
    u64 Revision = 1;
};

}  // namespace plana::world
