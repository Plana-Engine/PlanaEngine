#include "plana/world/SceneEditSet.h"

#include <format>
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

}  // namespace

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
            .Spawned = true,
            .ReplacesFileEntry = Edits->Destroyed || Edits->ReplacesFileEntry,
            .Header = SceneSerializer::MakeSceneEntry(SourceWorld, Entity),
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
    core::Json& Changed =
        Edits->Spawned ? Edits->Header["components"][ComponentName] : Edits->ChangedFields[ComponentName];
    if (AddedBack) {
        Changed = std::move(Whole);
        return;
    }
    if (!Changed.IsObject()) {
        Changed = core::Json::MakeObject();
    }
    for (const std::string& Field : Fields) {
        if (const core::Json* Value = Whole.Find(Field)) {
            Changed[Field] = *Value;
        }
    }
}

void SceneEditSet::RecordName(const World& SourceWorld, EntityId Entity) {
    ++RecordCount;
    if (EntityEdits* const Edits = FindOrAddEdits(SourceWorld, Entity)) {
        const auto* const Name = SourceWorld.TryGet<NameComponent>(Entity);
        Edits->Header["name"] = Name != nullptr ? Name->Name : std::string{};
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
    if (Edits->Spawned && Edits->Header.Contains("components")) {
        core::Json& Components = Edits->Header["components"];
        Components.Erase(ComponentName);
        if (!Components.Contains("Prefab")) {
            return;
        }
        // The entry of a prefab instance lists only what the scene owns, so the prefab file must hear of the removal.
    }
    Edits->RemovedComponents.insert(ComponentName);
}

void SceneEditSet::RecordDestroyed(const World& SourceWorld, EntityId Entity) {
    if (SourceWorld.IsSpawnedAtRuntime(Entity)) {
        ++RecordCount;
        return;
    }
    const auto* const Name = SourceWorld.TryGet<NameComponent>(Entity);
    RecordDestroyed(SourceWorld.GetUuid(Entity), Name != nullptr ? Name->Name : std::string_view{});
}

void SceneEditSet::RecordDestroyed(const core::Uuid& EntityUuid, std::string_view Name) {
    ++RecordCount;
    EntityEdits& Edits = Entities[EntityUuid];
    const bool FileHasIt = !Edits.Spawned || Edits.ReplacesFileEntry;
    if (!FileHasIt) {
        Entities.erase(EntityUuid);
        return;
    }
    Edits = EntityEdits{.Destroyed = true};
    if (!Name.empty()) {
        Edits.Header["name"] = std::string(Name);
    }
}

void SceneEditSet::RecordDiscarded(const core::Uuid& EntityUuid) {
    ++RecordCount;
    Entities.erase(EntityUuid);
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

std::vector<core::Uuid> SceneEditSet::ListSavedWith(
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
        if (Edits.Destroyed || Edits.ReplacesFileEntry) {
            const auto [First, Last] = FileChildren.equal_range(Id);
            for (auto Child = First; Child != Last; ++Child) {
                Add(Child->second);
            }
        }
        std::set<core::Uuid> Links;
        CollectUuids(Edits.Header, Links);
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            CollectUuids(Fields, Links);
        }
        for (const core::Uuid& Link : Links) {
            if (const EntityEdits* const Linked = FindEntityEdits(Link); Linked != nullptr && Linked->Spawned) {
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
        if (Edits.Destroyed) {
            if (InFile) {
                FileEntities.EraseElement(Index);
            }
            continue;
        }

        if (Edits.Spawned) {
            if (InFile) {
                *FileEntities.Element(Index) = Edits.Header;
            } else {
                FileEntities.PushBack(Edits.Header);
            }
            continue;
        }
        if (!InFile) {
            Skipped.push_back(Id);
            continue;
        }
        core::Json& Entry = *FileEntities.Element(Index);

        if (const core::Json* Name = Edits.Header.Find("name")) {
            Entry["name"] = *Name;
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
        if (const core::Json* SpawnedComponents = Edits.Header.Find("components");
            Edits.Spawned && SpawnedComponents != nullptr) {
            for (const auto& [Component, _] : SpawnedComponents->Members()) {
                Components.PushBack(Component);
            }
        }
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            for (const auto& [Field, _] : Fields.Members()) {
                Components.PushBack(std::format("{}.{}", Component, Field));
            }
        }
        core::Json Removed = core::Json::MakeArray();
        for (const std::string& Component : Edits.RemovedComponents) {
            Removed.PushBack(Component);
        }
        core::Json Item{
            {"uuid", Id.ToString()},
            {"spawned", Edits.Spawned},
            {"destroyed", Edits.Destroyed},
            {"components", std::move(Components)},
            {"removed_components", std::move(Removed)},
        };
        if (!Edits.Spawned && !Edits.Destroyed && Edits.Header.Contains("name")) {
            Item["name_changed"] = true;
        }
        List.PushBack(std::move(Item));
    }
    return core::Json{{"entities", std::move(List)}};
}

core::Json SceneEditSet::ToJson() const {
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
        List.PushBack(
            core::Json{
                {"uuid", Id.ToString()},
                {"spawned", Edits.Spawned},
                {"destroyed", Edits.Destroyed},
                {"replaces_file_entry", Edits.ReplacesFileEntry},
                {"header", Edits.Header},
                {"changed_fields", std::move(Changed)},
                {"removed_components", std::move(Removed)},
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
        core::Json Changed = core::Json::MakeObject();
        std::vector<std::string> Removed;
        core::JsonObjectReader Reader(*List.Element(Index), Path);
        Reader.ReadRequired("uuid", UuidText);
        Reader.Read("spawned", Edits.Spawned);
        Reader.Read("destroyed", Edits.Destroyed);
        Reader.Read("replaces_file_entry", Edits.ReplacesFileEntry);
        Reader.Read("header", Edits.Header);
        Reader.Read("changed_fields", Changed);
        Reader.Read("removed_components", Removed);
        Reader.Read("prefab_local_uuid", LocalUuidText);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        const std::optional<core::Uuid> Id = core::Uuid::Parse(UuidText);
        if (!Id.has_value() || !Id->IsValid() || !Edits.Header.IsObject() || !Changed.IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: not a recorded entity edit", Path));
        }
        for (const auto& [Component, Fields] : Changed.Members()) {
            Edits.ChangedFields.emplace(Component, Fields);
        }
        Edits.RemovedComponents.insert(Removed.begin(), Removed.end());
        Edits.PrefabLocalUuid = core::Uuid::Parse(LocalUuidText).value_or(core::Uuid{});
        Set.SetEntityEdits(*Id, std::move(Edits));
    }
    return Set;
}

}  // namespace plana::world
