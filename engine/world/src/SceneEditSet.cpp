#include "plana/world/SceneEditSet.h"

#include <format>
#include <utility>

#include "plana/core/JsonObjectReader.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

// The entity's scene entry as SceneSerializer writes it (saved fields, runtime-only components left out; an
// instance root keeps only what SceneSerializer::SceneComponentsOf keeps).
[[nodiscard]] core::Json MakeEntry(const World& SourceWorld, EntityId Entity) {
    const core::Json Full = SourceWorld.SerializeEntity(Entity);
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

}  // namespace

void SceneEditSet::RecordSpawn(const World& SourceWorld, EntityId Entity) {
    ++RecordCount;
    // An entity the running game made is in no scene file (World::IsSpawnedAtRuntime).
    if (!SourceWorld.IsAlive(Entity) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return;
    }
    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    // Destroyed and spawned again under the same uuid (prefab_create turns an entity into a prefab instance): the
    // file entry is replaced, and destroying it again still removes it from the file.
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
    // An entity the running game made is in no scene file (World::IsSpawnedAtRuntime).
    if (!SourceWorld.IsAlive(Entity) || SourceWorld.IsSpawnedAtRuntime(Entity)) {
        return;
    }
    // Every saved component, an instance root's prefab components too: saving moves those to the prefab file.
    const core::Json Full = SourceWorld.SerializeEntity(Entity);
    const std::string ComponentName(Component);
    const core::Json* Components = Full.Find("components");
    const core::Json* WholePointer = Components != nullptr ? Components->Find(ComponentName) : nullptr;
    if (WholePointer == nullptr) {
        return;  // Runtime-only component or no saved field: nothing a scene file stores.
    }
    core::Json Whole = *WholePointer;
    SceneSerializer::ClearRuntimeLinks(SourceWorld, Whole);

    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    if (Edits.RemovedComponents.erase(ComponentName) > 0) {
        // Removed and added back: the component was just made from its defaults and this request, and the file's old
        // object must not show through, so every field is written.
        Edits.ChangedFields[ComponentName] = std::move(Whole);
        return;
    }
    // Only the named fields are copied: the rest of the component may already hold values the simulation moved
    // (a spawned entity after ticks, a component a game system added). Fields left out load as their defaults.
    core::Json& Changed =
        Edits.Spawned ? Edits.Header["components"][ComponentName] : Edits.ChangedFields[ComponentName];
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
    // An entity the running game made is in no scene file (World::IsSpawnedAtRuntime).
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
    if (Edits.Spawned) {
        if (Edits.Header.Contains("components")) {
            (void)Edits.Header["components"].Erase(ComponentName);
        }
        return;
    }
    Edits.RemovedComponents.insert(ComponentName);
}

void SceneEditSet::RecordDestroyed(const core::Uuid& EntityUuid) {
    ++RecordCount;
    const auto Found = Entities.find(EntityUuid);
    if (Found != Entities.end() && Found->second.Spawned && !Found->second.ReplacesFileEntry) {
        Entities.erase(Found);  // Spawned and destroyed before saving: the file never had it.
        return;
    }
    EntityEdits& Edits = Entities[EntityUuid];
    Edits = EntityEdits{};
    Edits.Destroyed = true;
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

void SceneEditSet::ApplyTo(core::Json& SceneRoot, std::vector<core::Uuid>& OutSkipped) const {
    if (!SceneRoot.Contains("entities") || !SceneRoot["entities"].IsArray()) {
        SceneRoot["entities"] = core::Json::MakeArray();
    }
    core::Json& FileEntities = SceneRoot["entities"];

    // Index of the file entry with this uuid, or the entity count when there is none.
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
            // A component the file lacks gets only the changed fields; loading fills the rest with defaults.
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
        if (!Edits.Spawned && Edits.Header.Contains("name")) {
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
