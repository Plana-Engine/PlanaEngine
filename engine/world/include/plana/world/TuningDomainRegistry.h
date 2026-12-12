#pragma once

#include <algorithm>
#include <functional>
#include <optional>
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

class World;

struct TuningDomainEntry {
    // The domain's one name, snake_case: the agent's tuning domain key, the DevTools header and the config file stem.
    std::string Name;
    // Set by RegisterDomain from Name: engine://config/<Name>.json (game://config/<Name>.json when GameOwned). Leave it
    // empty.
    std::string ConfigPath;
    // A game module's tuning resource (TuningSlot::GameOwned).
    bool GameOwned = false;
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
    // Hands a copy of a profile's values (empty name: the default profile or the only set) to the callback and, when
    // it returns true, gives back the copy's fields. Never writes: the caller sends them as a patch
    // (runtime::Runtime::PatchTuning), the one way tuning values change while the engine runs.
    std::function<std::optional<core::Json>(std::string_view, const std::function<bool(void*)>&)> EditCopyFunction;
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

// Registers a domain for every tuning resource of TargetWorld (plana/world/TuningResource.h), named by its TuningName;
// TargetWorld must outlive Registry's entries. Its file holds one set of values, a field missing from it takes the
// code default: {"schema_version": 1, "values": {fields}}.
void RegisterWorldTuningDomains(TuningDomainRegistry& Registry, World& TargetWorld);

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
    Entry.EditCopyFunction = [&Store](std::string_view ProfileName, const std::function<bool(void*)>& EditCallback)
        -> std::optional<core::Json> {
        ParamsType Copy = Store.GetProfile(core::StringId::FromText(ProfileName));
        if (!EditCallback(&Copy)) {
            return std::nullopt;
        }
        return ParamsType::DescribeType().ToJson(&Copy, core::FieldFlags::LiveTunable);
    };
    Registry.RegisterDomain(std::move(Entry));
}

}  // namespace plana::world
