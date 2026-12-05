#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

// Per-domain knobs of a ProfileTuningStore. The defaults are the strict contract (one schema
// version, a load must define at least one profile).
struct ProfileTuningPolicy {
    // Written as "schema_version" by ToJson().
    i32 SchemaVersion = 1;
    // true: only SchemaVersion is accepted. false: any positive integer is accepted.
    bool StrictSchemaVersion = true;
    // true: LoadFromJson rejects a document without profiles. false: it falls back to one
    // default-named profile holding the fallback parameters.
    bool RequireProfileOnLoad = true;
    // true: LoadFromJson patches each profile on top of default-constructed parameters, so a field
    // removed from the file returns to its default. false: it patches on top of the previously
    // loaded default profile.
    bool ResetFallbackOnLoad = false;
    // The one profile the code defines: default-constructed parameters under this name. Every other profile
    // exists only in the domain's JSON file, so no tuning value lives in both C++ and JSON (AGENTS.md rule
    // `tuning-single-source`).
    std::string_view DefaultProfile = "default";
};

// A profile tuning file split into its parts: the default profile name (empty when the file names none) and each
// profile's field object, in file order.
struct ProfileTuningFile {
    std::string DefaultProfile;
    std::vector<std::pair<std::string, const nlohmann::json*>> Profiles;
};

// Reads the file format (`schema_version` / `default_profile` / `profiles`) of one profiled domain; any other key, a
// foreign schema version or a non-object profile fails with OutError. The field objects point into RootJson.
[[nodiscard]] bool ReadProfileTuningFile(
    const nlohmann::json& RootJson,
    const ProfileTuningPolicy& Policy,
    std::string_view Label,
    ProfileTuningFile& OutFile,
    std::string& OutError
);

namespace profile_tuning_detail {

// Logs once per (domain, profile name) that a component asked for a profile the store does not have.
void WarnUnknownProfileOnce(std::string_view DomainKey, std::string_view ProfileName, std::string_view UsedProfileName);

}  // namespace profile_tuning_detail

// Named-profile `Tuning` store: a default profile name plus a map of reflected parameter structs,
// with transactional JSON load/patch, VFS file IO and Inspect(). Every profiled tuning domain
// (vehicle, character, ragdoll, camera, toon/postprocess look, game modules) is one instantiation.
//
// `Traits` supplies what differs per domain:
//   using Params = <reflected struct with static DescribeType()>;
//   static constexpr ProfileTuningPolicy Policy{...};
//   static std::string_view DomainKey();           // label used in error messages
//   static bool Validate(const Params& Candidate, std::string& OutError);
// and optionally, for fields reflection cannot express:
//   static nlohmann::json SerializeProfile(const Params& Profile);
//   static bool PatchProfile(Params& InOutProfile, const nlohmann::json& Patch, std::string& OutError);
//
// Member definitions live in ProfileTuningStoreImpl.h; the .cpp that defines the Traits functions
// includes it and explicitly instantiates the store (`template class ProfileTuningStore<Traits>;`),
// so headers that only name the store keep depending on <nlohmann/json_fwd.hpp>.
template <typename Traits>
class ProfileTuningStore {
public:
    using ParamsType = typename Traits::Params;

    ProfileTuningStore();

    void ResetDefaults();

    // Returns the named profile, else the default profile, else the fallback parameters.
    [[nodiscard]] const ParamsType& GetProfile(std::string_view ProfileName) const;
    [[nodiscard]] bool HasProfile(std::string_view ProfileName) const;
    [[nodiscard]] const std::string& GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }

    void SetProfile(std::string ProfileName, const ParamsType& Params);

    // Bumped by every successful mutation; consumers cache derived state against it.
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] nlohmann::json ToJson() const;
    // Replaces every profile from the file format (`schema_version` / `default_profile` / `profiles`). On failure
    // the store is left untouched.
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    // Patches fields of one existing profile: ProfileName, or the default profile when it is empty. FieldPatch holds
    // only fields of the profile struct. On failure the store is left untouched.
    [[nodiscard]] bool PatchFromJson(
        const nlohmann::json& FieldPatch,
        std::string& OutError,
        std::string_view ProfileName = {}
    );

    [[nodiscard]] bool LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::string DefaultProfileName;
    std::unordered_map<std::string, ParamsType> Profiles;
    ParamsType FallbackProfile{};
    u64 Revision = 1;
};

}  // namespace plana::world
