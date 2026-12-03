#pragma once

#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

class World;

// Authored scene changes (agent entity.spawn / entity.patch), recorded at the moment they are made.
// Saving applies them to the scene file, so a save writes what was asked for and never a value the
// simulation moved afterwards (AGENTS.md rule 8). Each recorded value is copied from the world right
// after the change, before any tick runs. Only Serializable fields are kept.
class SceneEditSet {
public:
    // A new entity: its whole scene entry. Later edits to it update that entry.
    void RecordSpawn(const World& SourceWorld, EntityId Entity);
    // Changed fields (scene JSON keys) of one component. The whole component is kept too, for when the
    // scene file does not have the component yet (it was added by this change).
    void RecordFields(
        const World& SourceWorld,
        EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    // Name and tag (they live in the scene entry header, not under "components").
    void RecordNameAndTag(const World& SourceWorld, EntityId Entity);
    void RecordComponentRemoved(const core::Uuid& EntityUuid, std::string_view Component);
    void RecordDestroyed(const core::Uuid& EntityUuid);

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Entities.empty();
    }
    [[nodiscard]] usize GetEntityCount() const noexcept {
        return Entities.size();
    }
    void Clear() noexcept {
        Entities.clear();
    }

    // Applies every change to a parsed .scene.json (entities matched by "uuid"). An edited entity that is
    // neither in the file nor spawned through this set (e.g. spawned by a game system) is left out and
    // listed in OutSkipped.
    void ApplyTo(nlohmann::json& SceneRoot, std::vector<core::Uuid>& OutSkipped) const;

    // {"entities": [{"uuid", "spawned", "destroyed", "components": [...], "removed_components": [...]}]}
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct EntityEdits {
        bool Spawned = false;
        bool Destroyed = false;
        // Spawned: the whole scene entry. Otherwise: "name"/"tag" when changed.
        nlohmann::json Header = nlohmann::json::object();
        // Component -> changed fields (not spawned) or the whole component (spawned).
        std::map<std::string, nlohmann::json> ChangedFields;
        // Component -> whole component at the last change, used when the file lacks it.
        std::map<std::string, nlohmann::json> WholeComponents;
        std::set<std::string> RemovedComponents;
    };

    std::map<core::Uuid, EntityEdits> Entities;
};

}  // namespace plana::world
