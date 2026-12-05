#include "plana/world/TuningDomainRegistry.h"

#include <format>

#include "plana/core/Assert.h"

namespace plana::world {

void TuningDomainRegistry::Clear() {
    Entries.clear();
    NameToIndex.clear();
}

void TuningDomainRegistry::RegisterDomain(TuningDomainEntry Entry) {
    if (Entry.Name.empty()) {
        return;
    }
    PLANA_VERIFY(
        static_cast<bool>(Entry.ResetToDefaultsFunction),
        "Tuning domain '{}' has no ResetToDefaultsFunction",
        Entry.Name
    );
    const auto It = NameToIndex.find(Entry.Name);
    if (It != NameToIndex.end()) {
        Entries[It->second] = std::move(Entry);
        return;
    }
    const usize NewIndex = Entries.size();
    NameToIndex.emplace(Entry.Name, NewIndex);
    Entries.push_back(std::move(Entry));
}

bool TuningDomainRegistry::UnregisterDomain(std::string_view Name) {
    const auto It = NameToIndex.find(std::string(Name));
    if (It == NameToIndex.end()) {
        return false;
    }
    const usize RemoveIndex = It->second;
    Entries.erase(Entries.begin() + static_cast<std::ptrdiff_t>(RemoveIndex));
    NameToIndex.clear();
    for (usize Index = 0; Index < Entries.size(); ++Index) {
        NameToIndex.emplace(Entries[Index].Name, Index);
    }
    return true;
}

const TuningDomainEntry* TuningDomainRegistry::Find(std::string_view Name) const {
    const auto It = NameToIndex.find(std::string(Name));
    if (It == NameToIndex.end()) {
        return nullptr;
    }
    return &Entries[It->second];
}

const TuningDomainEntry* TuningDomainRegistry::FindByConfigPath(std::string_view LogicalPath) const noexcept {
    if (LogicalPath.empty()) {
        return nullptr;
    }
    for (const TuningDomainEntry& Entry : Entries) {
        if (Entry.ConfigPath == LogicalPath) {
            return &Entry;
        }
    }
    return nullptr;
}

bool TuningDomainRegistry::HasDomain(std::string_view Name) const {
    return Find(Name) != nullptr;
}

std::vector<std::string> TuningDomainRegistry::GetDomainNames() const {
    std::vector<std::string> Names;
    Names.reserve(Entries.size());
    for (const TuningDomainEntry& Entry : Entries) {
        Names.push_back(Entry.Name);
    }
    return Names;
}

bool TuningDomainRegistry::InspectDomain(
    std::string_view Name,
    nlohmann::json& OutResult,
    std::string& OutError
) const {
    if (Name == "all") {
        OutResult = InspectAll();
        return true;
    }
    const TuningDomainEntry* Entry = Find(Name);
    if (Entry == nullptr || !Entry->InspectFunction) {
        OutError = std::format("Unknown tuning domain '{}'", Name);
        return false;
    }
    OutResult = Entry->InspectFunction();
    return true;
}

nlohmann::json TuningDomainRegistry::InspectAll() const {
    nlohmann::json Result = nlohmann::json::object();
    for (const TuningDomainEntry& Entry : Entries) {
        if (Entry.InspectFunction) {
            Result[Entry.Name] = Entry.InspectFunction();
        }
    }
    return Result;
}

bool TuningDomainRegistry::PatchDomain(
    std::string_view Name,
    const nlohmann::json& PatchJson,
    nlohmann::json& OutResult,
    std::string& OutError
) const {
    const TuningDomainEntry* Entry = Find(Name);
    if (Entry == nullptr || !Entry->PatchFromJsonFunction) {
        OutError = std::format("Unknown tuning domain '{}'", Name);
        return false;
    }
    if (!Entry->PatchFromJsonFunction(PatchJson, OutError)) {
        return false;
    }
    if (Entry->InspectFunction) {
        OutResult = Entry->InspectFunction();
    } else {
        OutResult = nlohmann::json::object();
    }
    return true;
}

}  // namespace plana::world
