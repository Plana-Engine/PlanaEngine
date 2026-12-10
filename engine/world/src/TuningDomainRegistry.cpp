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
    PLANA_VERIFY(Entry.ConfigPath.empty(), "Tuning domain '{}' sets ConfigPath; RegisterDomain derives it", Entry.Name);
    Entry.ConfigPath = std::format("engine://config/{}.json", Entry.Name);
    const auto It = NameToIndex.find(Entry.Name);
    if (It != NameToIndex.end()) {
        Entries[It->second] = std::move(Entry);
        return;
    }
    const usize NewIndex = Entries.size();
    NameToIndex.emplace(Entry.Name, NewIndex);
    Entries.push_back(std::move(Entry));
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

core::Result<core::Json> TuningDomainRegistry::InspectDomain(std::string_view Name) const {
    if (Name == "all") {
        return InspectAll();
    }
    const TuningDomainEntry* Entry = Find(Name);
    if (Entry == nullptr || !Entry->InspectFunction) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown tuning domain '{}'", Name));
    }
    return Entry->InspectFunction();
}

core::Json TuningDomainRegistry::InspectAll() const {
    core::Json Result = core::Json::MakeObject();
    for (const TuningDomainEntry& Entry : Entries) {
        if (Entry.InspectFunction) {
            Result[Entry.Name] = Entry.InspectFunction();
        }
    }
    return Result;
}

core::Result<core::Json> TuningDomainRegistry::PatchDomain(
    std::string_view Name,
    const core::Json& FieldPatch,
    std::string_view ProfileName
) const {
    const TuningDomainEntry* Entry = Find(Name);
    if (Entry == nullptr || !Entry->PatchFromJsonFunction) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown tuning domain '{}'", Name));
    }
    if (!ProfileName.empty() && !Entry->HasProfiles) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("tuning domain '{}' has no profiles; leave 'profile' out", Name)
        );
    }
    if (core::Result<void> Patched = Entry->PatchFromJsonFunction(FieldPatch, ProfileName); !Patched) {
        return core::Fail(std::move(Patched).error());
    }
    return Entry->InspectFunction ? Entry->InspectFunction() : core::Json::MakeObject();
}

}  // namespace plana::world
