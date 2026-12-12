#include "plana/world/TuningDomainRegistry.h"

#include <format>
#include <optional>
#include <string>

#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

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
    Entry.ConfigPath = std::format("{}://config/{}.json", Entry.GameOwned ? "game" : "engine", Entry.Name);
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

namespace {

constexpr i64 TuningFileSchemaVersion = 1;

core::Json TuningFileJson(const World& Source, std::string_view Name) {
    return core::Json{
        {"schema_version", TuningFileSchemaVersion},
        {"values", Source.TuningToJson(Name)},
    };
}

core::Result<void> ReplaceFromFileJson(World& Target, std::string_view Name, const core::Json& Root) {
    core::JsonObjectReader Reader(Root, std::format("{} tuning", Name));
    i64 SchemaVersion = TuningFileSchemaVersion;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != TuningFileSchemaVersion) {
        Reader.Fail("schema_version", std::format("must be {}", TuningFileSchemaVersion));
    }
    const core::Json* Values = Reader.Find("values");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (core::Result<void> Written = Target.ReplaceTuning(Name, Values != nullptr ? *Values : core::Json::MakeObject());
        !Written) {
        return core::Fail(std::move(Written).error().WithContext(std::format("{} tuning 'values'", Name)));
    }
    return {};
}

}  // namespace

void RegisterWorldTuningDomains(TuningDomainRegistry& Registry, World& TargetWorld) {
    for (const TuningSlot& Slot : TargetWorld.GetTunings()) {
        const std::string Name(Slot.Name);
        TuningDomainEntry Entry{};
        Entry.Name = Name;
        Entry.GameOwned = Slot.GameOwned;
        Entry.DefaultExpanded = true;
        Entry.InspectFunction = [&TargetWorld, Name]() {
            const TuningSlot* const Found = TargetWorld.FindTuning(Name);
            return core::Json{
                {"revision", Found != nullptr ? Found->Revision : 0u},
                {"config", TuningFileJson(TargetWorld, Name)},
            };
        };
        Entry.FromJsonFunction = [&TargetWorld, Name](const core::Json& Root) {
            return ReplaceFromFileJson(TargetWorld, Name, Root);
        };
        Entry.PatchFromJsonFunction = [&TargetWorld, Name](const core::Json& FieldPatch, std::string_view) {
            return TargetWorld.PatchTuning(Name, FieldPatch);
        };
        Entry.LoadFromFileFunction =
            [&TargetWorld, Name](const platform::VirtualFileSystem& Vfs, std::string_view Path) -> core::Result<void> {
            std::string RawText;
            if (!Vfs.ReadText(Path, RawText)) {
                return core::Fail(core::ErrorCode::NotFound, std::format("tuning file not found: '{}'", Path));
            }
            const std::optional<core::Json> Parsed = core::Json::Parse(RawText);
            if (!Parsed.has_value()) {
                return core::Fail(core::ErrorCode::InvalidData, std::format("invalid JSON in tuning file '{}'", Path));
            }
            return ReplaceFromFileJson(TargetWorld, Name, *Parsed);
        };
        Entry.SaveToFileFunction = [&TargetWorld, Name](platform::VirtualFileSystem& Vfs, std::string_view Path) {
            return Vfs.WriteTextAtomic(Path, core::ToCanonicalJsonText(TuningFileJson(TargetWorld, Name)));
        };
        Entry.ResetToDefaultsFunction = [&TargetWorld, Name]() {
            (void)TargetWorld.ReplaceTuning(Name, core::Json::MakeObject());
        };
        Entry.GetRevisionFunction = [&TargetWorld, Name]() -> u64 {
            const TuningSlot* const Found = TargetWorld.FindTuning(Name);
            return Found != nullptr ? Found->Revision : 0u;
        };
        Entry.SnapshotFunction = [&TargetWorld, Name]() {
            return TuningFileJson(TargetWorld, Name);
        };
        Entry.ProfileTypeDescriptor = Slot.Descriptor;
        Entry.EditCopyFunction = [&TargetWorld,
                                  Name](std::string_view, const std::function<bool(void*)>& EditCallback) {
            return TargetWorld.FindTuning(Name)->EditCopy(TargetWorld, EditCallback);
        };
        Registry.RegisterDomain(std::move(Entry));
    }
}

}  // namespace plana::world
