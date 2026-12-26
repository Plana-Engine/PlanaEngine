#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/agent/EditSource.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"
#include "plana/world/SceneEditSet.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::agent {

struct UndoSummary {
    u32 EntityCount = 0;
    u32 TuningDomainCount = 0;
    bool ChangedMaterials = false;
    u32 ParticleEffectCount = 0;
    u32 PrefabFileCount = 0;
    bool SceneReplaced = false;
};

struct UndoResult {
    u32 EntitiesRestored = 0;
    u32 EntitiesRemoved = 0;
    std::vector<std::string> TuningFieldsRestored;  // "render.exposure"
    bool MaterialsRestored = false;
    std::vector<std::string> ParticleEffectsRestored;
    u32 PrefabFilesRestored = 0;
    std::vector<core::Uuid> Revived;
    std::vector<std::string> Problems;

    [[nodiscard]] std::string Describe() const;
};

struct UndoChange {
    std::string Target;
    std::string What;
    std::string Before;
    std::string Now;
};

// The folders a write of the file would have to make, the deepest first.
[[nodiscard]] std::vector<std::filesystem::path> ListMissingFolders(const std::filesystem::path& File);

class UndoStep {
public:
    UndoStep(EditSource InSource, u64 InGroup, const runtime::Runtime& SourceRuntime);

    void RecordBeforeSceneEditsChange(const runtime::Runtime& SourceRuntime, const core::Uuid& Id);
    void RecordBeforeComponentFields(
        const runtime::Runtime& SourceRuntime,
        world::EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    void RecordBeforeComponentRemoved(
        const runtime::Runtime& SourceRuntime,
        world::EntityId Entity,
        std::string_view Component
    );
    void RecordBeforeName(const runtime::Runtime& SourceRuntime, world::EntityId Entity);
    void RecordBeforeEntityDespawned(const runtime::Runtime& SourceRuntime, world::EntityId Entity);
    void RecordBeforeEntitySpawned(const runtime::Runtime& SourceRuntime, const core::Uuid& Id, bool SpawnedAtRuntime);
    void RecordAfterTuningPatch(std::string_view Domain, const core::Json& Before, const core::Json& Now);
    void RecordAfterMaterialChange(std::string_view Path, const core::Json& LookBefore, const core::Json& LookNow);
    void RecordAfterParticleEffectEdit(std::string_view Path, const core::Json& Before, const core::Json& Now);
    void RecordBeforePrefabFileWrite(const platform::VirtualFileSystem& Vfs, const std::string& LogicalPath);
    // A file that did not exist before.
    void RecordNewPrefabFile(
        const platform::VirtualFileSystem& Vfs,
        const std::string& LogicalPath,
        std::vector<std::filesystem::path> NewFolders
    );
    void RecordAfterPrefabFileWrite(const platform::VirtualFileSystem& Vfs, const std::string& LogicalPath);

    [[nodiscard]] const EditSource& GetSource() const noexcept {
        return Source;
    }
    [[nodiscard]] u64 GetGroup() const noexcept {
        return Group;
    }
    [[nodiscard]] bool IsEmpty() const noexcept;
    [[nodiscard]] bool IsOfCurrentScene(const runtime::Runtime& TargetRuntime) const noexcept;
    // The game is in another scene, and Stop goes back to the one this step changed.
    [[nodiscard]] bool WaitsForStop(const runtime::Runtime& TargetRuntime) const noexcept;
    [[nodiscard]] UndoSummary Summarize(const runtime::Runtime& TargetRuntime) const;
    [[nodiscard]] std::vector<UndoChange> ListChanges(runtime::Runtime& TargetRuntime) const;
    // The files of prefabs are part of the scene: its saved form points to them.
    void ForgetScene() noexcept {
        Entities.clear();
        SceneEditsBefore.clear();
        PrefabFileEdits.clear();
    }

    [[nodiscard]] const std::map<std::string, core::Json, std::less<>>& GetTuningFieldsBefore() const noexcept {
        return TuningFieldsBefore;
    }

    // The scene's edits of these entities no longer list what their file holds already.
    void ForgetUnchanged(runtime::Runtime& TargetRuntime) const;

    [[nodiscard]] bool Changed(const core::Uuid& Entity, std::string_view Component, std::string_view Field) const;

    // Newest: every later step is taken back already.
    [[nodiscard]] UndoStep Restore(runtime::Runtime& TargetRuntime, UndoResult& Result, bool Newest) const;

private:
    friend class UndoStack;

    // What this step did.
    enum class ChangeKind : u8 { Edited, Added, Removed };

    struct ComponentBefore {
        ChangeKind Kind = ChangeKind::Added;
        core::Json Fields = core::Json::MakeObject();
        // What the scene kept in the fields that play had moved on from it.
        core::Json SceneFields = core::Json::MakeObject();
        core::Json Whole;  // only of a removed one
    };
    struct EntityBefore {
        core::Uuid Id{};
        ChangeKind Kind = ChangeKind::Edited;
        std::optional<std::string> Name;
        core::Json Whole;  // only of a removed one
        // Entities come back in this order, which is the one the Outliner shows.
        u32 DestroyedSlot = 0;
        // Of a part of a prefab instance: its uuid in the prefab file.
        core::Uuid PrefabLocalUuid{};
        bool SpawnedAtRuntime = false;
        std::map<std::string, ComponentBefore, std::less<>> Components;
    };

    struct ParticleEffectEdit {
        core::Json Before;
        core::Json After;
    };
    // The bytes of the file; nothing where there was no file.
    struct PrefabFileEdit {
        core::Result<std::optional<std::vector<u8>>> Before = std::optional<std::vector<u8>>{};
        core::Result<std::optional<std::vector<u8>>> After = std::optional<std::vector<u8>>{};
        // The folders the write had to make, the deepest first.
        std::vector<std::filesystem::path> NewFolders;
    };

    [[nodiscard]] bool ChangesScene() const noexcept {
        return !Entities.empty() || !PrefabFileEdits.empty();
    }
    [[nodiscard]] EntityBefore& Touch(const runtime::Runtime& SourceRuntime, const core::Uuid& Id);
    [[nodiscard]] static std::vector<UndoChange> ListEntityChanges(
        const world::World& SourceWorld,
        world::EntityId Entity,
        const EntityBefore& Before
    );
    // Remembers the present state of what restoring Before would change.
    void RecordPresentOf(const runtime::Runtime& SourceRuntime, const EntityBefore& Before);
    [[nodiscard]] UndoStep MakeInverse(runtime::Runtime& TargetRuntime) const;
    [[nodiscard]] core::Result<void> RestorePrefabFile(
        runtime::Runtime& TargetRuntime,
        const std::string& Path,
        const PrefabFileEdit& Edit
    ) const;
    void RestorePrefabFiles(
        runtime::Runtime& TargetRuntime,
        bool ExistedBefore,
        UndoStep& Inverse,
        UndoResult& Result
    ) const;
    void RemoveWithDescendants(runtime::Runtime& TargetRuntime, world::EntityId Root, UndoResult& Result) const;
    void RestoreEntities(runtime::Runtime& TargetRuntime, UndoResult& Result) const;
    // The scene was loaded again since (Play, Stop, a rewind), so what the entities were like then is no guide: the
    // scene goes back to the edits it had.
    [[nodiscard]] bool CanGoBackByEdits(const runtime::Runtime& TargetRuntime) const noexcept;
    void GoBackByEdits(runtime::Runtime& TargetRuntime, UndoResult& Result) const;
    [[nodiscard]] bool SharesTargetWith(const UndoStep& Other) const;
    static void SpawnDespawnedAgain(world::World& TargetWorld, const EntityBefore& Before, UndoResult& Result);
    static void RestoreEntity(runtime::Runtime& TargetRuntime, const EntityBefore& Before, UndoResult& Result);
    static void RestoreComponent(
        runtime::Runtime& TargetRuntime,
        world::EntityId Entity,
        const std::string& Component,
        const ComponentBefore& Before,
        UndoResult& Result
    );
    [[nodiscard]] static core::Result<void> RevertParticleEffect(
        runtime::Runtime& TargetRuntime,
        const std::string& Path,
        const ParticleEffectEdit& Edit,
        UndoStep& Inverse
    );
    void RecordRevivedAsSceneEdit(
        const world::World& RestoredWorld,
        const EntityBefore& Revived,
        world::SceneEditSet& SceneEdits
    ) const;
    void RecordRestoredAsSceneEdits(runtime::Runtime& TargetRuntime) const;

    EditSource Source;
    u64 Group = 0;
    u64 SceneGeneration = 0;
    // Of the scene's edits when the step began.
    u64 Opening = 0;
    u64 FileRevision = 0;
    std::vector<EntityBefore> Entities;
    // Of the entities the step changed; empty edits for one that had none.
    std::map<core::Uuid, world::SceneEditSet::EntityEdits> SceneEditsBefore;
    std::map<std::string, core::Json, std::less<>> TuningFieldsBefore;  // by domain
    std::map<std::string, core::Json, std::less<>> LookFieldsBefore;  // by material path; null = the field was absent
    std::map<std::string, ParticleEffectEdit, std::less<>> ParticleEffectEdits;
    std::map<std::string, PrefabFileEdit, std::less<>> PrefabFileEdits;  // by logical path
};

class UndoStack {
public:
    static constexpr usize MaxSteps = 1000;

    // Held: what no one else may edit meanwhile: entities by UUID, tunings by name, materials and effects by path.
    u64 BeginGroup(const EditSource& Source, std::vector<std::string> Held = {});
    void EndGroup(const EditSource& Source);
    [[nodiscard]] bool HasOpenGroup(const EditSource& Source) const;
    [[nodiscard]] bool IsStillRecordedByOther(const UndoStep& Step, const EditSource& Source) const;
    [[nodiscard]] bool IsHeldByOther(std::string_view Edited, const EditSource& Source) const;

    [[nodiscard]] UndoStep& OpenStep(const EditSource& Source, const runtime::Runtime& SourceRuntime);
    [[nodiscard]] UndoStep* TryGetOpenStep(const EditSource& Source);

    [[nodiscard]] const std::vector<UndoStep>& GetSteps() const noexcept {
        return Steps;
    }
    [[nodiscard]] const UndoStep* TryGetNextUndo() const noexcept {
        return Steps.empty() ? nullptr : &Steps.back();
    }
    [[nodiscard]] const UndoStep* TryGetNextRedo() const noexcept {
        return Undone.empty() ? nullptr : &Undone.back();
    }
    [[nodiscard]] const std::vector<UndoStep>& GetUndone() const noexcept {
        return Undone;
    }
    [[nodiscard]] bool HasAgentDroppedRedo() const noexcept {
        return AgentDroppedRedo;
    }

    // Who last edited the entity's field (its name with no Component, the whole entity with no Field either); nothing
    // when that step is no longer kept.
    [[nodiscard]] const EditSource* FindLastEditor(
        const runtime::Runtime& TargetRuntime,
        const core::Uuid& Entity,
        std::string_view Component = {},
        std::string_view Field = {}
    ) const;

    [[nodiscard]] bool HasStepOf(u64 Group) const;
    // Another group changed something of Group's later, which reverting Group's steps would take back too.
    [[nodiscard]] bool HasLaterEditOver(u64 Group) const;

    [[nodiscard]] UndoResult Undo(runtime::Runtime& TargetRuntime);
    [[nodiscard]] UndoResult Redo(runtime::Runtime& TargetRuntime);
    [[nodiscard]] UndoResult Revert(usize Index, runtime::Runtime& TargetRuntime, const EditSource& By);

private:
    struct OpenGroup {
        EditSource Source;
        u64 Id = 0;
        std::vector<std::string> Held;
    };

    // Puts a step the person is still making on top again, over what an agent changed elsewhere meanwhile.
    void MoveOpenStepToTop(u64 Group, const runtime::Runtime& SourceRuntime);
    void DropRedo(const EditSource& By);
    [[nodiscard]] static UndoResult RestoreNewest(
        std::vector<UndoStep>& From,
        std::vector<UndoStep>& To,
        runtime::Runtime& TargetRuntime
    );

    std::vector<OpenGroup> OpenGroups;
    u64 LastGroup = 0;
    std::vector<UndoStep> Steps;
    std::vector<UndoStep> Undone;
    bool AgentDroppedRedo = false;
};

}  // namespace plana::agent
