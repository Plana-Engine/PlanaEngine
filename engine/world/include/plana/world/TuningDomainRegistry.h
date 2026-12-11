#pragma once

#include <algorithm>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

struct TuningDomainEntry {
    // The domain's one name, snake_case: the agent's tuning domain key, the DevTools header and the config file stem.
    std::string Name;
    // Set by RegisterDomain from Name: engine://config/<Name>.json. Leave it empty.
    std::string ConfigPath;
    bool DefaultExpanded = false;
    // true: the domain holds named profiles and PatchFromJsonFunction takes a profile name. false: a profile name in a
    // patch is an error.
    bool HasProfiles = false;

    std::function<core::Json()> InspectFunction;
    std::function<core::Result<void>(const core::Json&)> FromJsonFunction;
    // Patches fields of the domain's parameters: a JSON object of fields, never the file format. The profile name is
    // empty for the default profile (and always empty for a domain without profiles).
    std::function<core::Result<void>(const core::Json&, std::string_view)> PatchFromJsonFunction;
    std::function<core::Result<void>(const platform::VirtualFileSystem&, std::string_view)> LoadFromFileFunction;
    std::function<core::Result<void>(platform::VirtualFileSystem&, std::string_view)> SaveToFileFunction;
    std::function<u64()> GetRevisionFunction;
    // Required: puts the domain back to its code defaults. Runtime calls it for every core domain before loading the
    // config files, so a missing or invalid file never leaves values from an earlier run. RegisterDomain aborts
    // without it.
    std::function<void()> ResetToDefaultsFunction;
    // Whole domain state in its file format; FromJsonFunction takes it back (undo of an AI chat turn). Optional:
    // a domain without it cannot be undone.
    std::function<core::Json()> SnapshotFunction;

    // Optional reflection editing hook for generic DevTools tuning UI (zero domain hardcoding).
    const core::TypeDescriptor* ProfileTypeDescriptor = nullptr;
    std::function<std::vector<std::string>()> ListProfileNamesFunction;
    std::function<bool(std::string_view, const std::function<bool(void*)>&)> EditProfileFunction;
};

// Instance-owned registry of declarative JSON tuning domains shared across Runtime Hot Reload,
// Agent JSON-RPC/MCP (subsystem_inspect tuning / tuning_patch), DevTools, and IGameModule content modules.
class TuningDomainRegistry {
public:
    TuningDomainRegistry() = default;

    void Clear();
    void RegisterDomain(TuningDomainEntry Entry);

    [[nodiscard]] const TuningDomainEntry* Find(std::string_view Name) const;
    [[nodiscard]] const TuningDomainEntry* FindByConfigPath(std::string_view LogicalPath) const noexcept;
    [[nodiscard]] bool HasDomain(std::string_view Name) const;
    [[nodiscard]] const std::vector<TuningDomainEntry>& GetEntries() const noexcept {
        return Entries;
    }

    // "all" inspects every domain.
    [[nodiscard]] core::Result<core::Json> InspectDomain(std::string_view Name) const;
    [[nodiscard]] core::Json InspectAll() const;
    // ProfileName empty = the default profile. The domain's Inspect() after the patch.
    [[nodiscard]] core::Result<core::Json> PatchDomain(
        std::string_view Name,
        const core::Json& FieldPatch,
        std::string_view ProfileName
    ) const;

private:
    std::vector<TuningDomainEntry> Entries;
    std::unordered_map<std::string, usize> NameToIndex;
};

// Registers a profiled store under its traits' DomainKey().
template <typename StoreType>
void RegisterProfiledTuningDomain(TuningDomainRegistry& Registry, StoreType& Store) {
    using ParamsType = typename StoreType::ParamsType;
    TuningDomainEntry Entry{};
    Entry.Name = std::string(StoreType::TraitsType::DomainKey());
    Entry.InspectFunction = [&Store]() {
        return Store.Inspect();
    };
    Entry.FromJsonFunction = [&Store](const core::Json& Root) {
        return Store.FromJson(Root);
    };
    Entry.HasProfiles = true;
    Entry.PatchFromJsonFunction = [&Store](const core::Json& FieldPatch, std::string_view ProfileName) {
        return Store.PatchFromJson(FieldPatch, core::StringId::FromText(ProfileName));
    };
    Entry.LoadFromFileFunction = [&Store](const platform::VirtualFileSystem& Vfs, std::string_view Path) {
        return Store.LoadFromFile(Vfs, Path);
    };
    Entry.SaveToFileFunction = [&Store](platform::VirtualFileSystem& Vfs, std::string_view Path) {
        return Store.SaveToFile(Vfs, Path);
    };
    Entry.ResetToDefaultsFunction = [&Store]() {
        Store.ResetDefaults();
    };
    Entry.GetRevisionFunction = [&Store]() {
        return Store.GetRevision();
    };
    Entry.SnapshotFunction = [&Store]() {
        return Store.ToJson();
    };
    Entry.ProfileTypeDescriptor = &ParamsType::DescribeType();
    Entry.ListProfileNamesFunction = [&Store]() {
        std::vector<std::string> Names;
        const core::Json Snapshot = Store.ToJson();
        if (Snapshot.Contains("profiles") && Snapshot["profiles"].IsObject()) {
            Names.reserve(Snapshot["profiles"].Size());
            for (const auto& [Key, Value] : Snapshot["profiles"].Members()) {
                (void)Value;
                Names.push_back(Key);
            }
            std::ranges::sort(Names);
        }
        return Names;
    };
    Entry.EditProfileFunction = [&Store](std::string_view ProfileName, const std::function<bool(void*)>& EditCallback) {
        const core::StringId Profile = core::StringId::FromText(ProfileName);
        ParamsType Copy = Store.GetProfile(Profile);
        if (EditCallback(&Copy)) {
            Store.SetProfile(Profile, Copy);
            return true;
        }
        return false;
    };
    Registry.RegisterDomain(std::move(Entry));
}

// Registers a one-struct store (world::TuningStore) under its params' DomainKey(). It has no profiles: a profile name
// in a patch is an error.
template <typename StoreType>
void RegisterTuningDomain(TuningDomainRegistry& Registry, StoreType& Store) {
    using ParamsType = typename StoreType::ParamsType;
    TuningDomainEntry Entry{};
    Entry.Name = std::string(ParamsType::DomainKey());
    Entry.DefaultExpanded = true;
    Entry.InspectFunction = [&Store]() {
        return Store.Inspect();
    };
    Entry.FromJsonFunction = [&Store](const core::Json& Root) {
        return Store.FromJson(Root);
    };
    Entry.PatchFromJsonFunction = [&Store](const core::Json& FieldPatch, std::string_view /*ProfileName*/) {
        return Store.PatchFromJson(FieldPatch);
    };
    Entry.LoadFromFileFunction = [&Store](const platform::VirtualFileSystem& Vfs, std::string_view Path) {
        return Store.LoadFromFile(Vfs, Path);
    };
    Entry.SaveToFileFunction = [&Store](platform::VirtualFileSystem& Vfs, std::string_view Path) {
        return Store.SaveToFile(Vfs, Path);
    };
    Entry.ResetToDefaultsFunction = [&Store]() {
        Store.ResetDefaults();
    };
    Entry.GetRevisionFunction = [&Store]() {
        return Store.GetRevision();
    };
    Entry.SnapshotFunction = [&Store]() {
        return Store.ToJson();
    };
    Entry.ProfileTypeDescriptor = &ParamsType::DescribeType();
    Entry.EditProfileFunction =
        [&Store](std::string_view /*ProfileName*/, const std::function<bool(void*)>& EditCallback) {
            bool Edited = false;
            Store.EditParams([&](ParamsType& Params) {
                Edited = EditCallback(&Params);
            });
            return Edited;
        };
    Registry.RegisterDomain(std::move(Entry));
}

}  // namespace plana::world
