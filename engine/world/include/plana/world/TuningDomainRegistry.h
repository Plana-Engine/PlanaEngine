#pragma once

#include <algorithm>
#include <functional>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Reflection.h"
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

    std::function<nlohmann::json()> InspectFunction;
    std::function<bool(const nlohmann::json&, std::string&)> LoadFromJsonFunction;
    // Patches fields of the domain's parameters: a JSON object of fields, never the file format. The profile name is
    // empty for the default profile (and always empty for a domain without profiles).
    std::function<bool(const nlohmann::json&, std::string_view, std::string&)> PatchFromJsonFunction;
    std::function<bool(const platform::VirtualFileSystem&, std::string_view, std::string&)> LoadFromFileFunction;
    std::function<bool(platform::VirtualFileSystem&, std::string_view, std::string&)> SaveToFileFunction;
    std::function<u64()> GetRevisionFunction;
    // Required: puts the domain back to its code defaults. Runtime calls it for every core domain before loading the
    // config files, so a missing or invalid file never leaves values from an earlier run. RegisterDomain aborts
    // without it.
    std::function<void()> ResetToDefaultsFunction;
    // Whole domain state in its file format; LoadFromJsonFunction takes it back (undo of an AI chat turn). Optional:
    // a domain without it cannot be undone.
    std::function<nlohmann::json()> SnapshotFunction;

    // Optional reflection editing hook for generic DevTools tuning UI (zero domain hardcoding).
    const core::TypeDescriptor* ProfileTypeDescriptor = nullptr;
    std::function<std::vector<std::string>()> ListProfileNamesFunction;
    std::function<bool(std::string_view, const std::function<bool(void*)>&)> EditProfileFunction;
};

// Instance-owned registry of declarative JSON tuning domains shared across Runtime Hot Reload,
// Agent JSON-RPC/MCP (tuning_inspect / tuning_patch), DevTools, and IGameModule content modules.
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

    [[nodiscard]] bool InspectDomain(std::string_view Name, nlohmann::json& OutResult, std::string& OutError) const;
    [[nodiscard]] nlohmann::json InspectAll() const;
    // ProfileName empty = the default profile.
    [[nodiscard]] bool PatchDomain(
        std::string_view Name,
        const nlohmann::json& FieldPatch,
        std::string_view ProfileName,
        nlohmann::json& OutResult,
        std::string& OutError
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
    Entry.LoadFromJsonFunction = [&Store](const nlohmann::json& Root, std::string& OutError) {
        return Store.LoadFromJson(Root, OutError);
    };
    Entry.HasProfiles = true;
    Entry.PatchFromJsonFunction =
        [&Store](const nlohmann::json& FieldPatch, std::string_view ProfileName, std::string& OutError) {
            return Store.PatchFromJson(FieldPatch, OutError, ProfileName);
        };
    Entry.LoadFromFileFunction =
        [&Store](const platform::VirtualFileSystem& Vfs, std::string_view Path, std::string& OutError) {
            return Store.LoadFromFile(Vfs, Path, OutError);
        };
    Entry.SaveToFileFunction =
        [&Store](platform::VirtualFileSystem& Vfs, std::string_view Path, std::string& OutError) {
            return Store.SaveToFile(Vfs, Path, OutError);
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
        const nlohmann::json Snapshot = Store.ToJson();
        if (Snapshot.contains("profiles") && Snapshot["profiles"].is_object()) {
            Names.reserve(Snapshot["profiles"].size());
            for (const auto& [Key, Value] : Snapshot["profiles"].items()) {
                (void)Value;
                Names.push_back(Key);
            }
            std::ranges::sort(Names);
        }
        return Names;
    };
    Entry.EditProfileFunction = [&Store](std::string_view ProfileName, const std::function<bool(void*)>& EditCallback) {
        ParamsType Copy = Store.GetProfile(ProfileName);
        if (EditCallback(&Copy)) {
            Store.SetProfile(std::string(ProfileName), Copy);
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
    Entry.LoadFromJsonFunction = [&Store](const nlohmann::json& Root, std::string& OutError) {
        return Store.LoadFromJson(Root, OutError);
    };
    Entry.PatchFromJsonFunction =
        [&Store](const nlohmann::json& FieldPatch, std::string_view /*ProfileName*/, std::string& OutError) {
            return Store.PatchFromJson(FieldPatch, OutError);
        };
    Entry.LoadFromFileFunction =
        [&Store](const platform::VirtualFileSystem& Vfs, std::string_view Path, std::string& OutError) {
            return Store.LoadFromFile(Vfs, Path, OutError);
        };
    Entry.SaveToFileFunction =
        [&Store](platform::VirtualFileSystem& Vfs, std::string_view Path, std::string& OutError) {
            return Store.SaveToFile(Vfs, Path, OutError);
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
