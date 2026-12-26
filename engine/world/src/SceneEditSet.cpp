#include "plana/world/SceneEditSet.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <optional>
#include <utility>

#include "plana/core/JsonObjectReader.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

void CollectUuids(const core::Json& Value, std::set<core::Uuid>& Out) {
    if (Value.IsArray()) {
        for (const core::Json& Child : Value.Elements()) {
            CollectUuids(Child, Out);
        }
    } else if (Value.IsObject()) {
        for (const auto& [Key, Child] : Value.Members()) {
            CollectUuids(Child, Out);
        }
    } else if (const std::string* const Text = Value.AsString()) {
        if (const std::optional<core::Uuid> Id = core::Uuid::Parse(*Text); Id.has_value() && Id->IsValid()) {
            Out.insert(*Id);
        }
    }
}

[[nodiscard]] std::string FieldKey(std::string_view Component, std::string_view Field) {
    return std::format("{}.{}", Component, Field);
}

}  // namespace

std::optional<std::string> SceneEditSet::EntityEdits::FindName() const {
    if (Kind != EntityEditKind::Spawned) {
        return Name;
    }
    const core::Json* const Found = SpawnedEntry.Find("name");
    const std::string* const Text = Found != nullptr ? Found->AsString() : nullptr;
    return Text != nullptr ? std::optional(*Text) : std::nullopt;
}

void SceneEditSet::EntityEdits::SetName(std::string NewName) {
    if (Kind == EntityEditKind::Spawned) {
        SpawnedEntry["name"] = std::move(NewName);
    } else {
        Name = std::move(NewName);
    }
}

usize SceneEditSet::EntityEdits::MergeNewer(const EntityEdits& Other) {
    if (Kind == EntityEditKind::Despawned || Other.Kind == EntityEditKind::Despawned) {
        const usize Lost = Kind == Other.Kind ? 0u : 1u;
        if (Kind != EntityEditKind::Despawned) {
            *this = Other;
        }
        return Lost;
    }
    const auto OtherIsNewer = [this, &Other](std::string_view Key) {
        const auto Mine = RecordedAt.find(Key);
        const auto Theirs = Other.RecordedAt.find(Key);
        return Theirs != Other.RecordedAt.end() && (Mine == RecordedAt.end() || Theirs->second > Mine->second);
    };
    usize Lost = 0;
    const auto TakeValue = [&](core::Json& Values, const std::string& Field, const core::Json& Value, const auto& Key) {
        const core::Json* const Mine = Values.Find(Field);
        const bool Differs = Mine != nullptr && *Mine != Value;
        Lost += Differs ? 1u : 0u;
        if (Mine == nullptr || (Differs && OtherIsNewer(Key))) {
            Values[Field] = Value;
        }
    };
    if (std::optional<std::string> OtherName = Other.FindName()) {
        const std::optional<std::string> MyName = FindName();
        const bool Differs = MyName.has_value() && *MyName != *OtherName;
        Lost += Differs ? 1u : 0u;
        if (!MyName.has_value() || (Differs && OtherIsNewer("name"))) {
            SetName(*std::move(OtherName));
        }
    }
    for (const std::string& Component : Other.RemovedComponents) {
        if (const auto Changed = ChangedFields.find(Component); Changed != ChangedFields.end()) {
            ++Lost;
            if (!OtherIsNewer(Component)) {
                continue;
            }
            ChangedFields.erase(Changed);
        }
        RemovedComponents.insert(Component);
    }
    for (const auto& [Component, Fields] : Other.ChangedFields) {
        if (RemovedComponents.contains(Component)) {
            ++Lost;
            if (!OtherIsNewer(Component)) {
                continue;
            }
            RemovedComponents.erase(Component);
        }
        core::Json& Mine = ChangedFields.try_emplace(Component, core::Json::MakeObject()).first->second;
        for (const auto& [Field, Value] : Fields.Members()) {
            TakeValue(Mine, Field, Value, FieldKey(Component, Field));
        }
    }
    for (const auto& [Key, Count] : Other.RecordedAt) {
        u64& Mine = RecordedAt[Key];
        Mine = std::max(Mine, Count);
    }
    return Lost;
}

core::Uuid ReadParentUuid(const core::Json& FileEntry) {
    const core::Json* const Components = FileEntry.Find("components");
    const core::Json* const ChildOf = Components != nullptr ? Components->Find("ChildOf") : nullptr;
    return ChildOf != nullptr ? core::Uuid::Parse(ChildOf->StringOr("parent")).value_or(core::Uuid{}) : core::Uuid{};
}

SceneEditSet::EntityEdits* SceneEditSet::FindOrAddEdits(const World& SourceWorld, EntityId Entity) {
    if (!SourceWorld.IsAlive(Entity) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return nullptr;
    }
    return &Entities[SourceWorld.GetUuid(Entity)];
}

void SceneEditSet::RecordSpawn(const World& SourceWorld, EntityId Entity, const core::Uuid& PrefabLocalUuid) {
    ++RecordCount;
    if (EntityEdits* const Edits = FindOrAddEdits(SourceWorld, Entity)) {
        *Edits = EntityEdits{
            .Kind = EntityEditKind::Spawned,
            .ReplacesFileEntry = Edits->Kind == EntityEditKind::Despawned || Edits->ReplacesFileEntry,
            .SpawnedEntry = SceneSerializer::MakeSceneEntry(SourceWorld, Entity),
            .PrefabLocalUuid = PrefabLocalUuid,
        };
    }
}

void SceneEditSet::RecordFields(
    const World& SourceWorld,
    EntityId Entity,
    std::string_view Component,
    std::span<const std::string> Fields
) {
    if (Component == "Name") {
        RecordName(SourceWorld, Entity);
        return;
    }
    ++RecordCount;
    const IComponentPool* const Pool = SourceWorld.FindPoolByName(Component);
    if (Pool == nullptr || Pool->GetTypeDescriptor().RuntimeOnly || !Pool->Contains(Entity)) {
        return;
    }
    EntityEdits* const Edits = FindOrAddEdits(SourceWorld, Entity);
    if (Edits == nullptr) {
        return;
    }
    const std::string ComponentName(Component);
    core::Json Whole = Pool->SerializeEntityJson(Entity, core::FieldFilter::Saved).value_or(core::Json::MakeObject());
    SceneSerializer::ClearRuntimeLinks(SourceWorld, Whole);

    const bool AddedBack = Edits->RemovedComponents.erase(ComponentName) > 0;
    core::Json& Changed = Edits->Kind == EntityEditKind::Spawned ? Edits->SpawnedEntry["components"][ComponentName]
                                                                 : Edits->ChangedFields[ComponentName];
    Edits->RecordedAt[ComponentName] = RecordCount;
    if (AddedBack) {
        for (const auto& [Field, Value] : Whole.Members()) {
            Edits->RecordedAt[FieldKey(Component, Field)] = RecordCount;
        }
        Changed = std::move(Whole);
        return;
    }
    if (!Changed.IsObject()) {
        Changed = core::Json::MakeObject();
    }
    for (const std::string& Field : Fields) {
        if (const core::Json* Value = Whole.Find(Field)) {
            Changed[Field] = *Value;
            Edits->RecordedAt[FieldKey(Component, Field)] = RecordCount;
        }
    }
}

void SceneEditSet::ReplaceRecordedFields(const core::Uuid& EntityUuid, const core::Json& Components) {
    const auto Found = Entities.find(EntityUuid);
    if (Found == Entities.end()) {
        return;
    }
    EntityEdits& Edits = Found->second;
    for (const auto& [Component, Fields] : Components.Members()) {
        core::Json& Recorded = Edits.Kind == EntityEditKind::Spawned ? Edits.SpawnedEntry["components"][Component]
                                                                     : Edits.ChangedFields[Component];
        for (const auto& [Field, Value] : Fields.Members()) {
            Recorded[Field] = Value;
        }
    }
}

void SceneEditSet::RecordName(const World& SourceWorld, EntityId Entity) {
    ++RecordCount;
    if (EntityEdits* const Edits = FindOrAddEdits(SourceWorld, Entity)) {
        const auto* const Name = SourceWorld.TryGet<NameComponent>(Entity);
        Edits->SetName(Name != nullptr ? Name->Name : std::string{});
        Edits->RecordedAt["name"] = RecordCount;
    }
}

void SceneEditSet::RecordComponentRemoved(const World& SourceWorld, EntityId Entity, std::string_view Component) {
    ++RecordCount;
    EntityEdits* const Edits = FindOrAddEdits(SourceWorld, Entity);
    if (Edits == nullptr) {
        return;
    }
    const std::string ComponentName(Component);
    Edits->ChangedFields.erase(ComponentName);
    Edits->RecordedAt[ComponentName] = RecordCount;
    if (Edits->Kind == EntityEditKind::Spawned && Edits->SpawnedEntry.Contains("components")) {
        core::Json& Components = Edits->SpawnedEntry["components"];
        Components.Erase(ComponentName);
        if (!Components.Contains("Prefab")) {
            return;
        }
        // The entry of a prefab instance lists only what the scene owns, so the prefab file must hear of the removal.
    }
    Edits->RemovedComponents.insert(ComponentName);
}

void SceneEditSet::RecordDespawned(const World& SourceWorld, EntityId Entity) {
    if (SourceWorld.IsSpawnedAtRuntime(Entity)) {
        ++RecordCount;
        return;
    }
    const auto* const Name = SourceWorld.TryGet<NameComponent>(Entity);
    RecordDespawned(SourceWorld.GetUuid(Entity), Name != nullptr ? Name->Name : std::string_view{});
}

void SceneEditSet::RecordDespawned(const core::Uuid& EntityUuid, std::string_view Name) {
    ++RecordCount;
    EntityEdits& Edits = Entities[EntityUuid];
    const bool FileHasIt = Edits.Kind != EntityEditKind::Spawned || Edits.ReplacesFileEntry;
    if (!FileHasIt) {
        Entities.erase(EntityUuid);
        return;
    }
    Edits = EntityEdits{.Kind = EntityEditKind::Despawned};
    if (!Name.empty()) {
        Edits.Name = std::string(Name);
    }
}

void SceneEditSet::DiscardEntityEdits(const core::Uuid& EntityUuid) {
    ++RecordCount;
    Entities.erase(EntityUuid);
}

void SceneEditSet::ForgetUnchanged(const World& Saved, const core::Uuid& EntityUuid) {
    const auto Found = Entities.find(EntityUuid);
    const EntityId InFile = Saved.FindEntityByUuid(EntityUuid);
    if (Found == Entities.end() || Found->second.Kind != EntityEditKind::Changed || !Saved.IsAlive(InFile)) {
        return;
    }
    EntityEdits& Edits = Found->second;
    const core::Json Whole = Saved.SerializeEntity(InFile, core::FieldFilter::Saved);
    const core::Json& Components = Whole["components"];
    if (Edits.Name.has_value() && Whole["name"] == *Edits.Name) {
        Edits.Name.reset();
    }
    std::erase_if(Edits.RemovedComponents, [&Components](const std::string& Component) {
        return !Components.Contains(Component);
    });
    std::erase_if(Edits.ChangedFields, [&Components](auto& Changed) {
        const core::Json* const InComponent = Components.Find(Changed.first);
        if (InComponent == nullptr) {
            return false;
        }
        core::Json Kept = core::Json::MakeObject();
        for (const auto& [Field, Value] : Changed.second.Members()) {
            if (const core::Json* const Before = InComponent->Find(Field); Before == nullptr || *Before != Value) {
                Kept[Field] = Value;
            }
        }
        Changed.second = std::move(Kept);
        return Changed.second.IsEmpty();
    });
    if (Edits.IsEmpty()) {
        Entities.erase(Found);
    }
    ++RecordCount;
}

const SceneEditSet::EntityEdits* SceneEditSet::FindEntityEdits(const core::Uuid& EntityUuid) const {
    const auto Found = Entities.find(EntityUuid);
    return Found != Entities.end() ? &Found->second : nullptr;
}

void SceneEditSet::SetEntityEdits(const core::Uuid& EntityUuid, EntityEdits Edits) {
    if (Edits.IsEmpty()) {
        Entities.erase(EntityUuid);
    } else {
        Entities[EntityUuid] = std::move(Edits);
    }
}

void SceneEditSet::GoBackTo(const std::map<core::Uuid, EntityEdits>& Earlier) {
    for (const auto& [Id, Edits] : Earlier) {
        SetEntityEdits(Id, Edits);
    }
    ++RecordCount;
}

std::vector<core::Uuid> SceneEditSet::CollectWithSaveDependencies(
    const core::Json& SceneRoot,
    std::span<const core::Uuid> Picked
) const {
    std::multimap<core::Uuid, core::Uuid> FileChildren;
    if (const core::Json* const FileEntities = SceneRoot.Find("entities")) {
        for (const core::Json& Entry : FileEntities->Elements()) {
            if (const std::optional<core::Uuid> Id = core::Uuid::Parse(Entry.StringOr("uuid"))) {
                FileChildren.emplace(ReadParentUuid(Entry), *Id);
            }
        }
    }
    std::vector<core::Uuid> Saved;
    std::set<core::Uuid> Seen;
    const auto Add = [&](const core::Uuid& Id) {
        if (Entities.contains(Id) && Seen.insert(Id).second) {
            Saved.push_back(Id);
        }
    };
    for (const core::Uuid& Id : Picked) {
        Add(Id);
    }
    usize Visited = 0;
    while (Visited < Saved.size()) {
        const core::Uuid Id = Saved[Visited];
        ++Visited;
        const EntityEdits& Edits = Entities.at(Id);
        if (Edits.Kind == EntityEditKind::Despawned || Edits.ReplacesFileEntry) {
            const auto [First, Last] = FileChildren.equal_range(Id);
            for (auto Child = First; Child != Last; ++Child) {
                Add(Child->second);
            }
        }
        std::set<core::Uuid> Links;
        CollectUuids(Edits.SpawnedEntry, Links);
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            CollectUuids(Fields, Links);
        }
        for (const core::Uuid& Link : Links) {
            if (const EntityEdits* const Linked = FindEntityEdits(Link);
                Linked != nullptr && Linked->Kind == EntityEditKind::Spawned) {
                Add(Link);
            }
        }
    }
    return Saved;
}

std::vector<core::Uuid> SceneEditSet::ApplyTo(core::Json& SceneRoot) const {
    std::vector<core::Uuid> Skipped;
    if (!SceneRoot.Contains("entities") || !SceneRoot["entities"].IsArray()) {
        SceneRoot["entities"] = core::Json::MakeArray();
    }
    core::Json& FileEntities = SceneRoot["entities"];

    const auto FindEntryIndex = [&FileEntities](const core::Uuid& Id) -> usize {
        usize Index = 0;
        for (const core::Json& Entry : std::as_const(FileEntities).Elements()) {
            if (core::Uuid::Parse(Entry.StringOr("uuid")) == Id) {
                return Index;
            }
            ++Index;
        }
        return FileEntities.Size();
    };

    for (const auto& [Id, Edits] : Entities) {
        const usize Index = FindEntryIndex(Id);
        const bool InFile = Index < FileEntities.Size();
        if (Edits.Kind == EntityEditKind::Despawned) {
            if (InFile) {
                FileEntities.EraseElement(Index);
            }
            continue;
        }

        if (Edits.Kind == EntityEditKind::Spawned) {
            if (InFile) {
                *FileEntities.Element(Index) = Edits.SpawnedEntry;
            } else {
                FileEntities.PushBack(Edits.SpawnedEntry);
            }
            continue;
        }
        if (!InFile) {
            Skipped.push_back(Id);
            continue;
        }
        core::Json& Entry = *FileEntities.Element(Index);

        if (Edits.Name.has_value()) {
            Entry["name"] = *Edits.Name;
        }
        if (!Entry.Contains("components") || !Entry["components"].IsObject()) {
            Entry["components"] = core::Json::MakeObject();
        }
        core::Json& Stored = Entry["components"];
        for (const std::string& Removed : Edits.RemovedComponents) {
            Stored.Erase(Removed);
        }
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            if (!Stored.Contains(Component) || !Stored[Component].IsObject()) {
                Stored[Component] = core::Json::MakeObject();
            }
            for (const auto& [Field, Value] : Fields.Members()) {
                Stored[Component][Field] = Value;
            }
        }
    }
    return Skipped;
}

core::Json SceneEditSet::Inspect() const {
    core::Json List = core::Json::MakeArray();
    for (const auto& [Id, Edits] : Entities) {
        core::Json Components = core::Json::MakeArray();
        if (const core::Json* SpawnedComponents = Edits.SpawnedEntry.Find("components")) {
            for (const auto& [Component, _] : SpawnedComponents->Members()) {
                Components.PushBack(Component);
            }
        }
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            for (const auto& [Field, _] : Fields.Members()) {
                Components.PushBack(FieldKey(Component, Field));
            }
        }
        core::Json Removed = core::Json::MakeArray();
        for (const std::string& Component : Edits.RemovedComponents) {
            Removed.PushBack(Component);
        }
        core::Json Item{
            {"uuid", Id.ToString()},
            {"spawned", Edits.Kind == EntityEditKind::Spawned},
            {"despawned", Edits.Kind == EntityEditKind::Despawned},
            {"components", std::move(Components)},
            {"removed_components", std::move(Removed)},
        };
        if (Edits.Kind == EntityEditKind::Changed && Edits.Name.has_value()) {
            Item["name_changed"] = true;
        }
        List.PushBack(std::move(Item));
    }
    return core::Json{{"entities", std::move(List)}};
}

core::Json SceneEditSet::ToJson() const {
    // Only the order matters to a later read, so the same edits give the same file.
    std::set<u64> Counts;
    for (const auto& [Id, Edits] : Entities) {
        for (const auto& [Key, Count] : Edits.RecordedAt) {
            Counts.insert(Count);
        }
    }
    core::Json List = core::Json::MakeArray();
    for (const auto& [Id, Edits] : Entities) {
        core::Json Changed = core::Json::MakeObject();
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            Changed[Component] = Fields;
        }
        core::Json Removed = core::Json::MakeArray();
        for (const std::string& Component : Edits.RemovedComponents) {
            Removed.PushBack(Component);
        }
        core::Json Header = Edits.SpawnedEntry;
        if (Edits.Name.has_value()) {
            Header["name"] = *Edits.Name;
        }
        core::Json RecordedAt = core::Json::MakeObject();
        for (const auto& [Key, Count] : Edits.RecordedAt) {
            RecordedAt[Key] = static_cast<u64>(std::distance(Counts.begin(), Counts.find(Count))) + 1u;
        }
        List.PushBack(
            core::Json{
                {"uuid", Id.ToString()},
                {"spawned", Edits.Kind == EntityEditKind::Spawned},
                {"despawned", Edits.Kind == EntityEditKind::Despawned},
                {"replaces_file_entry", Edits.ReplacesFileEntry},
                {"header", std::move(Header)},
                {"changed_fields", std::move(Changed)},
                {"removed_components", std::move(Removed)},
                {"recorded_at", std::move(RecordedAt)},
                {"prefab_local_uuid", Edits.PrefabLocalUuid.IsValid() ? Edits.PrefabLocalUuid.ToString() : ""},
            }
        );
    }
    return core::Json{{"entities", std::move(List)}};
}

core::Result<SceneEditSet> SceneEditSet::FromJson(const core::Json& Root) {
    SceneEditSet Set;
    core::Json List = core::Json::MakeArray();
    core::JsonObjectReader RootReader(Root, "scene_edits");
    RootReader.Read("entities", List);
    if (core::Result<void> Read = RootReader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (!List.IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "scene_edits.entities: expected an array");
    }
    for (usize Index = 0; Index < List.Size(); ++Index) {
        const std::string Path = std::format("scene_edits.entities[{}]", Index);
        EntityEdits Edits;
        std::string UuidText;
        std::string LocalUuidText;
        bool Spawned = false;
        bool Despawned = false;
        core::Json Header = core::Json::MakeObject();
        core::Json Changed = core::Json::MakeObject();
        core::Json RecordedAt = core::Json::MakeObject();
        std::vector<std::string> Removed;
        core::JsonObjectReader Reader(*List.Element(Index), Path);
        Reader.ReadRequired("uuid", UuidText);
        Reader.Read("spawned", Spawned);
        Reader.Read("despawned", Despawned);
        Reader.Read("replaces_file_entry", Edits.ReplacesFileEntry);
        Reader.Read("header", Header);
        Reader.Read("changed_fields", Changed);
        Reader.Read("removed_components", Removed);
        Reader.Read("recorded_at", RecordedAt);
        Reader.Read("prefab_local_uuid", LocalUuidText);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        const std::optional<core::Uuid> Id = core::Uuid::Parse(UuidText);
        if (!Id.has_value() || !Id->IsValid() || !Header.IsObject() || !Changed.IsObject() || !RecordedAt.IsObject() ||
            (Spawned && Despawned)) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: not a recorded entity edit", Path));
        }
        if (Spawned) {
            Edits.Kind = EntityEditKind::Spawned;
            Edits.SpawnedEntry = std::move(Header);
        } else {
            Edits.Kind = Despawned ? EntityEditKind::Despawned : EntityEditKind::Changed;
            if (const core::Json* const Name = Header.Find("name"); Name != nullptr && Name->AsString() != nullptr) {
                Edits.Name = *Name->AsString();
            }
        }
        for (const auto& [Component, Fields] : Changed.Members()) {
            Edits.ChangedFields.emplace(Component, Fields);
        }
        Edits.RemovedComponents.insert(Removed.begin(), Removed.end());
        for (const auto& [Key, Count] : RecordedAt.Members()) {
            const u64 At = Count.AsU64().value_or(0u);
            Edits.RecordedAt.emplace(Key, At);
            Set.RecordCount = std::max(Set.RecordCount, At);
        }
        Edits.PrefabLocalUuid = core::Uuid::Parse(LocalUuidText).value_or(core::Uuid{});
        Set.SetEntityEdits(*Id, std::move(Edits));
    }
    return Set;
}

}  // namespace plana::world
