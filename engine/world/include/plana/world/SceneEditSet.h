#pragma once

#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

class World;

// Not valid for an entry without a parent.
[[nodiscard]] core::Uuid ReadParentUuid(const core::Json& FileEntry);

enum class EntityEditKind : u8 { Changed, Spawned, Destroyed };

class SceneEditSet {
public:
    struct EntityEdits {
        EntityEditKind Kind = EntityEditKind::Changed;
        // Set on a spawned entity that takes the uuid of one the file holds.
        bool ReplacesFileEntry = false;
        // The whole file entry of a spawned entity.
        core::Json SpawnedEntry = core::Json::MakeObject();
        // The new name of a changed entity, once it was renamed; the last one of a destroyed entity.
        std::optional<std::string> Name;
        std::map<std::string, core::Json> ChangedFields;
        std::set<std::string> RemovedComponents;
        // The GetRecordCount of the last edit of "name", of a component ("Light") and of its field ("Light.color").
        std::map<std::string, u64, std::less<>> RecordedAt;
        // Set on a spawned entity that goes into the prefab of the instance above it, under this uuid.
        core::Uuid PrefabLocalUuid{};

        [[nodiscard]] bool IsEmpty() const noexcept {
            return Kind == EntityEditKind::Changed && !Name.has_value() && ChangedFields.empty() &&
                RemovedComponents.empty();
        }
        [[nodiscard]] std::optional<std::string> FindName() const;
        void SetName(std::string NewName);
        // Adds the edits another instance has of the same prefab entity. The newer one wins where both set a value;
        // gives how many values lost to another one.
        usize MergeNewer(const EntityEdits& Other);
    };

    void RecordSpawn(const World& SourceWorld, EntityId Entity, const core::Uuid& PrefabLocalUuid = {});
    void RecordFields(
        const World& SourceWorld,
        EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    // Writes other values, by component and field, for fields already recorded.
    void ReplaceRecordedFields(const core::Uuid& EntityUuid, const core::Json& Components);
    void RecordName(const World& SourceWorld, EntityId Entity);
    void RecordComponentRemoved(const World& SourceWorld, EntityId Entity, std::string_view Component);
    // Called while the entity is still alive.
    void RecordDestroyed(const World& SourceWorld, EntityId Entity);
    void RecordDestroyed(const core::Uuid& EntityUuid, std::string_view Name);
    void DiscardEntityEdits(const core::Uuid& EntityUuid);
    // Drops what the entity's edits set to the value Saved, the scene as its file has it, holds already.
    void ForgetUnchanged(const World& Saved, const core::Uuid& EntityUuid);

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Entities.empty();
    }
    [[nodiscard]] usize GetEntityCount() const noexcept {
        return Entities.size();
    }
    void Clear() noexcept {
        Entities.clear();
        NoteFilesWritten();
    }
    // Gives each entity its earlier edits (empty ones for none) as one more change: the counts keep going up.
    void GoBackTo(const std::map<core::Uuid, EntityEdits>& Earlier);
    void NoteFilesWritten() noexcept {
        ++FileRevision;
    }
    [[nodiscard]] u64 GetFileRevision() const noexcept {
        return FileRevision;
    }
    [[nodiscard]] u64 GetRecordCount() const noexcept {
        return RecordCount;
    }
    // Which opening of a scene the edits belong to: the same one while Play, a rewind or a restart loads that scene
    // again. Zero for edits of no open scene.
    [[nodiscard]] u64 GetOpening() const noexcept {
        return Opening;
    }
    void SetOpening(u64 SceneOpening) noexcept {
        Opening = SceneOpening;
    }

    [[nodiscard]] const std::map<core::Uuid, EntityEdits>& GetEntityEdits() const noexcept {
        return Entities;
    }
    [[nodiscard]] const EntityEdits* FindEntityEdits(const core::Uuid& EntityUuid) const;
    void SetEntityEdits(const core::Uuid& EntityUuid, EntityEdits Edits);

    // Picked and the edits a file saved with only those would miss: the new entities they point to, and the edits of
    // what the file still keeps under an entity they delete.
    [[nodiscard]] std::vector<core::Uuid> CollectWithSaveDependencies(
        const core::Json& SceneRoot,
        std::span<const core::Uuid> Picked
    ) const;

    // Returns the edited entities that the file does not have; their edits were left out.
    [[nodiscard]] std::vector<core::Uuid> ApplyTo(core::Json& SceneRoot) const;

    [[nodiscard]] core::Json Inspect() const;

    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] static core::Result<SceneEditSet> FromJson(const core::Json& Root);

private:
    // The edits of an entity the scene file holds; null for one the game spawned, which no save writes.
    [[nodiscard]] EntityEdits* FindOrAddEdits(const World& SourceWorld, EntityId Entity);

    std::map<core::Uuid, EntityEdits> Entities;
    u64 RecordCount = 0;
    u64 FileRevision = 0;
    u64 Opening = 0;
};

}  // namespace plana::world
