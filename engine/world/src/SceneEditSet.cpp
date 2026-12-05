#include "plana/world/SceneEditSet.h"

#include <format>
#include <utility>

#include "plana/world/World.h"

namespace plana::world {

namespace {

// The entity's scene entry as SceneSerializer writes it (Serializable fields, runtime-only components left out).
[[nodiscard]] nlohmann::json MakeEntry(const World& SourceWorld, EntityId Entity) {
    nlohmann::json Full = SourceWorld.SerializeEntity(Entity);
    return nlohmann::json{
        {"uuid", SourceWorld.GetUuid(Entity).ToString()},
        {"name", Full.value("name", std::string{})},
        {"tag", Full.value("tag", std::string{})},
        {"components", Full.contains("components") ? Full["components"] : nlohmann::json::object()},
    };
}

}  // namespace

void SceneEditSet::RecordSpawn(const World& SourceWorld, EntityId Entity) {
    ++RecordCount;
    if (!SourceWorld.IsAlive(Entity)) {
        return;
    }
    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    Edits = EntityEdits{};
    Edits.Spawned = true;
    Edits.Header = MakeEntry(SourceWorld, Entity);
}

void SceneEditSet::RecordFields(
    const World& SourceWorld,
    EntityId Entity,
    std::string_view Component,
    std::span<const std::string> Fields
) {
    ++RecordCount;
    if (!SourceWorld.IsAlive(Entity)) {
        return;
    }
    const nlohmann::json Entry = MakeEntry(SourceWorld, Entity);
    const std::string ComponentName(Component);
    if (!Entry["components"].contains(ComponentName)) {
        return;  // Runtime-only component or no Serializable field: nothing a scene file stores.
    }
    const nlohmann::json& Whole = Entry["components"][ComponentName];

    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    Edits.RemovedComponents.erase(ComponentName);
    // Only the named fields are copied: the rest of the component may already hold values the simulation moved
    // (a spawned entity after ticks, a component a game system added). Fields left out load as their defaults.
    nlohmann::json& Changed =
        Edits.Spawned ? Edits.Header["components"][ComponentName] : Edits.ChangedFields[ComponentName];
    if (!Changed.is_object()) {
        Changed = nlohmann::json::object();
    }
    for (const std::string& Field : Fields) {
        if (Whole.contains(Field)) {
            Changed[Field] = Whole[Field];
        }
    }
}

void SceneEditSet::RecordNameAndTag(const World& SourceWorld, EntityId Entity) {
    ++RecordCount;
    if (!SourceWorld.IsAlive(Entity)) {
        return;
    }
    const nlohmann::json Entry = MakeEntry(SourceWorld, Entity);
    EntityEdits& Edits = Entities[SourceWorld.GetUuid(Entity)];
    Edits.Header["name"] = Entry["name"];
    Edits.Header["tag"] = Entry["tag"];
}

void SceneEditSet::RecordComponentRemoved(const core::Uuid& EntityUuid, std::string_view Component) {
    ++RecordCount;
    EntityEdits& Edits = Entities[EntityUuid];
    const std::string ComponentName(Component);
    Edits.ChangedFields.erase(ComponentName);
    if (Edits.Spawned) {
        if (Edits.Header.contains("components")) {
            Edits.Header["components"].erase(ComponentName);
        }
        return;
    }
    Edits.RemovedComponents.insert(ComponentName);
}

void SceneEditSet::RecordDestroyed(const core::Uuid& EntityUuid) {
    ++RecordCount;
    const auto Found = Entities.find(EntityUuid);
    if (Found != Entities.end() && Found->second.Spawned) {
        Entities.erase(Found);  // Spawned and destroyed before saving: the file never had it.
        return;
    }
    EntityEdits& Edits = Entities[EntityUuid];
    Edits = EntityEdits{};
    Edits.Destroyed = true;
}

void SceneEditSet::ApplyTo(nlohmann::json& SceneRoot, std::vector<core::Uuid>& OutSkipped) const {
    if (!SceneRoot.contains("entities") || !SceneRoot["entities"].is_array()) {
        SceneRoot["entities"] = nlohmann::json::array();
    }
    nlohmann::json& FileEntities = SceneRoot["entities"];

    // Index of the file entry with this uuid, or the entity count when there is none.
    const auto FindEntryIndex = [&FileEntities](const core::Uuid& Id) -> usize {
        for (usize Index = 0; Index < FileEntities.size(); ++Index) {
            const nlohmann::json& Entry = FileEntities[Index];
            core::Uuid EntryId{};
            if (Entry.is_object() && Entry.contains("uuid") && Entry["uuid"].is_string() &&
                core::Uuid::TryParse(Entry["uuid"].get_ref<const std::string&>(), EntryId) && EntryId == Id) {
                return Index;
            }
        }
        return FileEntities.size();
    };

    for (const auto& [Id, Edits] : Entities) {
        const usize Index = FindEntryIndex(Id);
        const bool InFile = Index < FileEntities.size();
        if (Edits.Destroyed) {
            if (InFile) {
                FileEntities.erase(Index);
            }
            continue;
        }

        if (Edits.Spawned) {
            if (InFile) {
                FileEntities[Index] = Edits.Header;
            } else {
                FileEntities.push_back(Edits.Header);
            }
            continue;
        }
        if (!InFile) {
            OutSkipped.push_back(Id);
            continue;
        }
        nlohmann::json& Entry = FileEntities[Index];

        if (Edits.Header.contains("name")) {
            Entry["name"] = Edits.Header["name"];
        }
        if (Edits.Header.contains("tag")) {
            Entry["tag"] = Edits.Header["tag"];
        }
        if (!Entry.contains("components") || !Entry["components"].is_object()) {
            Entry["components"] = nlohmann::json::object();
        }
        nlohmann::json& Stored = Entry["components"];
        for (const std::string& Removed : Edits.RemovedComponents) {
            Stored.erase(Removed);
        }
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            // A component the file lacks gets only the changed fields; loading fills the rest with defaults.
            if (!Stored.contains(Component) || !Stored[Component].is_object()) {
                Stored[Component] = nlohmann::json::object();
            }
            for (const auto& [Field, Value] : Fields.items()) {
                Stored[Component][Field] = Value;
            }
        }
    }
}

nlohmann::json SceneEditSet::Inspect() const {
    nlohmann::json List = nlohmann::json::array();
    for (const auto& [Id, Edits] : Entities) {
        nlohmann::json Components = nlohmann::json::array();
        if (Edits.Spawned && Edits.Header.contains("components")) {
            for (const auto& [Component, Value] : Edits.Header["components"].items()) {
                (void)Value;
                Components.push_back(Component);
            }
        }
        for (const auto& [Component, Fields] : Edits.ChangedFields) {
            for (const auto& [Field, Value] : Fields.items()) {
                (void)Value;
                Components.push_back(std::format("{}.{}", Component, Field));
            }
        }
        nlohmann::json Removed = nlohmann::json::array();
        for (const std::string& Component : Edits.RemovedComponents) {
            Removed.push_back(Component);
        }
        nlohmann::json Item{
            {"uuid", Id.ToString()},
            {"spawned", Edits.Spawned},
            {"destroyed", Edits.Destroyed},
            {"components", std::move(Components)},
            {"removed_components", std::move(Removed)},
        };
        if (!Edits.Spawned && (Edits.Header.contains("name") || Edits.Header.contains("tag"))) {
            Item["name_or_tag_changed"] = true;
        }
        List.push_back(std::move(Item));
    }
    return nlohmann::json{{"entities", std::move(List)}};
}

}  // namespace plana::world
