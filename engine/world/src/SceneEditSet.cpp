#include "plana/world/SceneEditSet.h"

#include <format>
#include <utility>

#include "plana/core/JsonObjectReader.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

[[nodiscard]] core::Json MakeEntry(const World& SourceWorld, EntityId Entity) {
    const core::Json Full = SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved);
    const core::Json* Components = Full.Find("components");
    core::Json SceneComponents = Components != nullptr
        ? SceneSerializer::SceneComponentsOf(SourceWorld, Entity, *Components)
        : core::Json::MakeObject();
    SceneSerializer::ClearRuntimeLinks(SourceWorld, SceneComponents);
    return core::Json{
        {"uuid", SourceWorld.GetUuid(Entity).ToString()},
        {"name", Full.StringOr("name")},
        {"components", std::move(SceneComponents)},
    };
}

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
        core::Uuid Id{};
        if (core::Uuid::TryParse(*Text, Id) && Id.IsValid()) {
            Out.insert(Id);
        }
    }
}

[[nodiscard]] core::Uuid ReadParent(const core::Json& FileEntry) {
    const core::Json* const Components = FileEntry.Find("components");
    const core::Json* const ChildOf = Components != nullptr ? Components->Find("ChildOf") : nullptr;
    core::Uuid Parent{};
    if (ChildOf != nullptr) {
        (void)core::Uuid::TryParse(ChildOf->StringOr("parent"), Parent);
    }
    return Parent;
}

}  // namespace

void SceneEditSet::RecordSpawn(const World& SourceWorld, EntityId Entity) {
    ++RecordCount;
    if (!SourceWorld.IsAlive(Entity) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return;
    }
    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    const bool ReplacesFileEntry = Edits.Destroyed || Edits.ReplacesFileEntry;
    Edits = EntityEdits{};
    Edits.Spawned = true;
    Edits.ReplacesFileEntry = ReplacesFileEntry;
    Edits.Header = MakeEntry(SourceWorld, Entity);
}

void SceneEditSet::RecordFields(
    const World& SourceWorld,
    EntityId Entity,
    std::string_view Component,
    std::span<const std::string> Fields
) {
    ++RecordCount;
    if (!SourceWorld.IsAlive(Entity) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return;
    }
    const core::Json Full = SourceWorld.SerializeEntity(Entity, core::FieldFilter::Saved);
    const std::string ComponentName(Component);
    const core::Json* Components = Full.Find("components");
    const core::Json* WholePointer = Components != nullptr ? Components->Find(ComponentName) : nullptr;
    if (WholePointer == nullptr) {
        return;
    }
    core::Json Whole = *WholePointer;
    SceneSerializer::ClearRuntimeLinks(SourceWorld, Whole);

    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    const bool AddedBack = Edits.RemovedComponents.erase(ComponentName) > 0;
    core::Json& Changed =
        Edits.Spawned ? Edits.Header["components"][ComponentName] : Edits.ChangedFields[ComponentName];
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
    if (!SourceWorld.IsAlive(Entity) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return;
    }
    const core::Json Entry = MakeEntry(SourceWorld, Entity);
    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    Edits.Header["name"] = Entry.StringOr("name");
}

void SceneEditSet::RecordComponentRemoved(const core::Uuid& EntityUuid, std::string_view Component) {
    ++RecordCount;
    EntityEdits& Edits = Entities[EntityUuid];
    const std::string ComponentName(Component);
    Edits.ChangedFields.erase(ComponentName);
    if (Edits.Spawned && Edits.Header.Contains("components")) {
        core::Json& Components = Edits.Header["components"];
        (void)Components.Erase(ComponentName);
        if (!Components.Contains("Prefab")) {
            return;
        }
        // The entry of a prefab instance lists only what the scene owns, so the prefab file must hear of the removal.
    }
    Edits.RemovedComponents.insert(ComponentName);
}

void SceneEditSet::RecordDestroyed(const core::Uuid& EntityUuid, std::string_view Name) {
    ++RecordCount;
    const auto Found = Entities.find(EntityUuid);
    if (Found != Entities.end() && Found->second.Spawned && !Found->second.ReplacesFileEntry) {
        Entities.erase(Found);
        return;
    }
    EntityEdits& Edits = Entities[EntityUuid];
    Edits = EntityEdits{};
    Edits.Destroyed = true;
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
    const bool Empty = !Edits.Spawned && !Edits.Destroyed && Edits.Header.IsEmpty() && Edits.ChangedFields.empty() &&
        Edits.RemovedComponents.empty();
    if (Empty) {
        Entities.erase(EntityUuid);
    } else {
        Entities[EntityUuid] = std::move(Edits);
    }
}

std::vector<core::Uuid> SceneEditSet::ListSavedWith(
    const core::Json& SceneRoot,
    std::span<const core::Uuid> Picked
) const {
    std::multimap<core::Uuid, core::Uuid> FileChildren;
    if (const core::Json* const FileEntities = SceneRoot.Find("entities")) {
        for (const core::Json& Entry : FileEntities->Elements()) {
            core::Uuid Id{};
            if (core::Uuid::TryParse(Entry.StringOr("uuid"), Id)) {
                FileChildren.emplace(ReadParent(Entry), Id);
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

void SceneEditSet::ApplyTo(core::Json& SceneRoot, std::vector<core::Uuid>& OutSkipped) const {
    if (!SceneRoot.Contains("entities") || !SceneRoot["entities"].IsArray()) {
        SceneRoot["entities"] = core::Json::MakeArray();
    }
    core::Json& FileEntities = SceneRoot["entities"];

    const auto FindEntryIndex = [&FileEntities](const core::Uuid& Id) -> usize {
        usize Index = 0;
        for (const core::Json& Entry : std::as_const(FileEntities).Elements()) {
            const core::Json* UuidJson = Entry.Find("uuid");
            const std::string* UuidText = UuidJson != nullptr ? UuidJson->AsString() : nullptr;
            core::Uuid EntryId{};
            if (UuidText != nullptr && core::Uuid::TryParse(*UuidText, EntryId) && EntryId == Id) {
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
                (void)FileEntities.EraseElement(Index);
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
            OutSkipped.push_back(Id);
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
            (void)Stored.Erase(Removed);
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
}

core::Json SceneEditSet::Inspect() const {
    core::Json List = core::Json::MakeArray();
    for (const auto& [Id, Edits] : Entities) {
        core::Json Components = core::Json::MakeArray();
        if (const core::Json* SpawnedComponents = Edits.Header.Find("components");
            Edits.Spawned && SpawnedComponents != nullptr) {
            for (const auto& [Component, Value] : SpawnedComponents->Members()) {
                (void)Value;
                Components.PushBack(Component);
            }
        }
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            for (const auto& [Field, Value] : Fields.Members()) {
                (void)Value;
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
            }
        );
    }
    return core::Json{{"entities", std::move(List)}};
}

core::Result<SceneEditSet> SceneEditSet::FromJson(const core::Json& Root) {
    SceneEditSet Set;
    core::Json List = core::Json::MakeArray();
    core::JsonObjectReader RootReader(Root, "scene_edits");
    RootReader.ReadRaw("entities", List);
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
        core::Json Changed = core::Json::MakeObject();
        std::vector<std::string> Removed;
        core::JsonObjectReader Reader(*List.Element(Index), Path);
        Reader.ReadRequired("uuid", UuidText);
        Reader.Read("spawned", Edits.Spawned);
        Reader.Read("destroyed", Edits.Destroyed);
        Reader.Read("replaces_file_entry", Edits.ReplacesFileEntry);
        Reader.ReadRaw("header", Edits.Header);
        Reader.ReadRaw("changed_fields", Changed);
        Reader.Read("removed_components", Removed);
        if (core::Result<void> Read = Reader.Finish(); !Read) {
            return core::Fail(std::move(Read).error());
        }
        core::Uuid Id;
        if (!core::Uuid::TryParse(UuidText, Id) || !Id.IsValid() || !Edits.Header.IsObject() || !Changed.IsObject()) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("{}: not a recorded entity edit", Path));
        }
        for (const auto& [Component, Fields] : Changed.Members()) {
            Edits.ChangedFields.emplace(Component, Fields);
        }
        Edits.RemovedComponents.insert(Removed.begin(), Removed.end());
        Set.SetEntityEdits(Id, std::move(Edits));
    }
    return Set;
}

}  // namespace plana::world
