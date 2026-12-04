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
    std::string Name;
    std::string DisplayName;
    std::string ConfigPath;
    bool DefaultExpanded = false;

    std::function<nlohmann::json()> InspectFn;
    std::function<bool(const nlohmann::json&, std::string&)> LoadFromJsonFn;
    std::function<bool(const nlohmann::json&, std::string&)> PatchFromJsonFn;
    std::function<bool(const platform::VirtualFileSystem&, std::string_view, std::string&)> LoadFromFileFn;
    std::function<bool(platform::VirtualFileSystem&, std::string_view, std::string&)> SaveToFileFn;
    std::function<u64()> GetRevisionFn;

    // Optional reflection editing hook for generic DevTools tuning UI (zero domain hardcoding).
    const core::TypeDescriptor* ProfileTypeDescriptor = nullptr;
    std::function<std::vector<std::string>()> ListProfileNamesFn;
    std::function<bool(std::string_view, const std::function<bool(void*)>&)> EditProfileFn;
};

// Instance-owned registry of declarative JSON tuning domains shared across Runtime Hot Reload,
// Agent JSON-RPC/MCP (tuning.get / tuning.patch), DevTools, and IGameModule content modules.
class TuningDomainRegistry {
public:
    TuningDomainRegistry() = default;

    void Clear();
    void RegisterDomain(TuningDomainEntry Entry);
    [[nodiscard]] bool UnregisterDomain(std::string_view Name);

    [[nodiscard]] const TuningDomainEntry* Find(std::string_view Name) const;
    [[nodiscard]] const TuningDomainEntry* FindByConfigPath(std::string_view LogicalPath) const noexcept;
    [[nodiscard]] bool HasDomain(std::string_view Name) const;
    [[nodiscard]] std::vector<std::string> GetDomainNames() const;
    [[nodiscard]] const std::vector<TuningDomainEntry>& GetEntries() const noexcept {
        return Entries;
    }

    [[nodiscard]] bool InspectDomain(std::string_view Name, nlohmann::json& OutResult, std::string& OutError) const;
    [[nodiscard]] nlohmann::json InspectAll() const;
    [[nodiscard]] bool PatchDomain(
        std::string_view Name,
        const nlohmann::json& PatchJson,
        nlohmann::json& OutResult,
        std::string& OutError
    ) const;

private:
    std::vector<TuningDomainEntry> Entries;
    std::unordered_map<std::string, usize> NameToIndex;
};

template <typename StoreType, typename ParamsType>
void RegisterProfiledTuningDomain(
    TuningDomainRegistry& Registry,
    std::string Name,
    std::string DisplayName,
    std::string ConfigPath,
    StoreType& Store
) {
    TuningDomainEntry Entry{};
    Entry.Name = std::move(Name);
    Entry.DisplayName = std::move(DisplayName);
    Entry.ConfigPath = std::move(ConfigPath);
    Entry.InspectFn = [&Store]() {
        return Store.Inspect();
    };
    Entry.LoadFromJsonFn = [&Store](const nlohmann::json& Root, std::string& OutError) {
        return Store.LoadFromJson(Root, OutError);
    };
    Entry.PatchFromJsonFn = [&Store](const nlohmann::json& Patch, std::string& OutError) {
        return Store.PatchFromJson(Patch, OutError);
    };
    Entry.LoadFromFileFn =
        [&Store](const platform::VirtualFileSystem& Vfs, std::string_view Path, std::string& OutError) {
            return Store.LoadFromFile(Vfs, Path, OutError);
        };
    Entry.SaveToFileFn = [&Store](platform::VirtualFileSystem& Vfs, std::string_view Path, std::string& OutError) {
        return Store.SaveToFile(Vfs, Path, OutError);
    };
    Entry.GetRevisionFn = [&Store]() {
        return Store.GetRevision();
    };
    Entry.ProfileTypeDescriptor = &ParamsType::DescribeType();
    Entry.ListProfileNamesFn = [&Store]() {
        std::vector<std::string> Names;
        const nlohmann::json Snapshot = Store.ToJson();
        if (Snapshot.contains("profiles") && Snapshot["profiles"].is_object()) {
            Names.reserve(Snapshot["profiles"].size());
            for (const auto& [Key, Val] : Snapshot["profiles"].items()) {
                (void)Val;
                Names.push_back(Key);
            }
            std::ranges::sort(Names);
        }
        return Names;
    };
    Entry.EditProfileFn = [&Store](std::string_view ProfileName, const std::function<bool(void*)>& EditCallback) {
        ParamsType Copy = Store.GetProfile(ProfileName);
        if (EditCallback(&Copy)) {
            Store.SetProfile(std::string(ProfileName), Copy);
            return true;
        }
        return false;
    };
    Registry.RegisterDomain(std::move(Entry));
}

}  // namespace plana::world
