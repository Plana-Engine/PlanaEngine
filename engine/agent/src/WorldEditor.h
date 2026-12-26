#pragma once

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/agent/EditSource.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::agent {

struct EntityChanges {
    std::optional<std::string> Name{};
    core::Json Components{};
    std::vector<std::string> RemoveComponents{};
    std::optional<core::WorldPosition64> LookAt{};
    // Writes the Transform with which a new or lost parent leaves the entity where it is in the world.
    bool KeepWorldTransform = false;

    [[nodiscard]] bool MovesEntity() const noexcept {
        return LookAt.has_value() || Components.Contains("Transform") || Components.Contains("Mesh") ||
            Components.Contains("ChildOf") || std::ranges::contains(RemoveComponents, "ChildOf");
    }

    [[nodiscard]] bool IsEmpty() const noexcept {
        return !Name.has_value() && Components.IsNull() && RemoveComponents.empty() && !LookAt.has_value();
    }
};

// The only way an edit command changes the world: each call checks the change, refuses what the person holds, and
// records the change for undo and scene_save, so a command cannot leave one of them out.
class WorldEditor {
public:
    WorldEditor(runtime::Runtime& InRuntime, UndoStack& InUndo, const EditSource& InSource) noexcept
        : TargetRuntime(InRuntime)
        , Undo(InUndo)
        , Source(InSource) {}

    [[nodiscard]] const world::World& GetWorld() const noexcept;
    [[nodiscard]] const world::SceneEditSet& GetSceneEdits() const noexcept;

    [[nodiscard]] core::Result<world::EntityId> Spawn(
        const core::Uuid& Id,
        const std::string& Name,
        std::string_view PrimitiveMeshPath,
        const core::Json& Components,
        const std::optional<core::WorldPosition64>& LookAt
    );
    [[nodiscard]] core::Result<world::EntityId> SpawnPrefab(
        const world::PendingPrefabSpawn& Spawn,
        const std::optional<core::WorldPosition64>& LookAt
    );
    [[nodiscard]] core::Result<world::EntityCopies> Duplicate(std::span<const world::EntityId> Roots);
    // What world::CopyEntities gave, in an open prefab under its root.
    [[nodiscard]] core::Result<world::EntityCopies> Paste(const core::Json& Copied);
    [[nodiscard]] core::Result<void> Change(world::EntityId Entity, const EntityChanges& Asked);
    [[nodiscard]] core::Result<std::vector<core::Uuid>> Despawn(world::EntityId Root);
    // What looks like a mistake in where the thing stands, in words; nothing for a person, who sees it.
    [[nodiscard]] std::vector<std::string> DescribePlacementProblems(world::EntityId Entity) const;
    // Puts the picked entities back as the scene file has them and forgets their unsaved edits, with those of the
    // entities they need: what was deleted with them or is under a new one. Returns every entity put back.
    [[nodiscard]] core::Result<std::vector<core::Uuid>> Discard(std::span<const core::Uuid> Picked);
    [[nodiscard]] core::Result<world::EntityId> SaveAsPrefab(world::EntityId Root, const core::PrefabPath& Path);
    // The instance's entities stay as they are, as the scene's own; the prefab no longer changes them.
    [[nodiscard]] core::Result<void> UnpackPrefab(world::EntityId Root);
    [[nodiscard]] core::Result<void> CreatePrefabVariant(const core::PrefabPath& Base, const core::PrefabPath& Path);

    [[nodiscard]] core::Result<core::Json> PatchTuning(std::string_view Domain, const core::Json& Patch);
    [[nodiscard]] core::Result<core::Json> PatchMaterial(std::string_view Path, const core::Json& Fields);
    [[nodiscard]] u32 ResetMaterials(std::string_view Path);
    // No path is the open effect; both answer with the effect's path.
    [[nodiscard]] core::Result<std::string> PatchParticleEffect(std::string_view Path, const core::Json& Patch);
    [[nodiscard]] core::Result<std::string> ResetParticleEffect(std::string_view Path);

private:
    [[nodiscard]] core::Result<std::string> ChangeParticleEffect(
        std::string_view AskedPath,
        const std::function<core::Result<void>(const std::string&)>& Change
    );
    [[nodiscard]] world::World& MutableWorld() const noexcept;
    [[nodiscard]] UndoStep& OpenStep();
    // The physical path for a prefab file that does not exist yet.
    [[nodiscard]] core::Result<std::string> FindNewPrefabFile(const core::PrefabPath& Path) const;
    // The prefab as it reads back from the new file.
    [[nodiscard]] core::Result<std::shared_ptr<const world::PrefabTemplate>> WriteNewPrefabFile(
        const core::PrefabPath& Path,
        const std::string& Physical,
        const core::Json& File
    );
    [[nodiscard]] core::Result<void> CheckNoParticleEffectOpen() const;
    [[nodiscard]] core::Result<void> CheckNotDraggedByPerson(world::EntityId Entity) const;
    [[nodiscard]] core::Result<void> CheckNotDraggedByPerson(std::string_view Edited, std::string_view ShownName) const;
    [[nodiscard]] core::Result<void> CheckStaysInOpenPrefab(world::EntityId Entity, const EntityChanges& Changes) const;
    [[nodiscard]] core::Result<void> CheckNotOpenPrefabRoot(world::EntityId Entity, std::string_view Verb) const;
    [[nodiscard]] core::Result<void> CheckChanges(world::EntityId Entity, const EntityChanges& Changes) const;
    // What a save would write now.
    [[nodiscard]] core::Result<core::Json> ReadEditedField(
        const core::Uuid& Id,
        const std::string& Component,
        const std::string& Field
    ) const;
    // While playing, the lists of numbers that Components change only in part, with the rest as a save would write it
    // instead of as the game moved it.
    [[nodiscard]] core::Result<core::Json> ReadEditedNumbers(
        world::EntityId Entity,
        const core::Json& Components
    ) const;
    [[nodiscard]] core::Result<void> ApplyFields(world::EntityId Entity, const core::Json& Components);
    void RecordSpawned(UndoStep& Step, world::EntityId Entity);
    [[nodiscard]] core::Result<world::EntityCopies> RecordCopies(core::Result<world::EntityCopies> Copies);
    [[nodiscard]] std::vector<core::Uuid> ListDiscardedWith(
        const world::World& Saved,
        std::span<const core::Uuid> Picked
    ) const;
    [[nodiscard]] core::Result<void> PlaceNewInstances(
        world::World& Saved,
        std::span<const core::Uuid> Discarded
    ) const;
    [[nodiscard]] core::Result<void> RestoreSavedFields(
        UndoStep& Step,
        const world::World& Saved,
        world::EntityId Entity,
        const world::SceneEditSet::EntityEdits& Edits
    );
    void RecordDespawned(UndoStep& Step, std::span<const world::EntityId> Removed);

    runtime::Runtime& TargetRuntime;
    UndoStack& Undo;
    const EditSource& Source;
};

}  // namespace plana::agent
