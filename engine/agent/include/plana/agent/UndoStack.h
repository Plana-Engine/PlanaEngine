#pragma once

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
    u32 PrefabFileCount = 0;
    // The scene these entity edits were made in was loaded again, replaced or cleared: they cannot be undone.
    bool SceneReplaced = false;
};

struct UndoResult {
    u32 EntitiesRestored = 0;
    u32 EntitiesRemoved = 0;
    std::vector<std::string> TuningDomainsRestored;
    bool MaterialsRestored = false;
    u32 PrefabFilesRestored = 0;
    std::vector<std::string> Problems;

    // What changed, for the person ("2 entities put back; tuning 'render' restored").
    [[nodiscard]] std::string Describe() const;
};

// One line of what an undo step changed, for the person: the entity (or tuning, materials, a prefab file), what of
// it ("Transform.position", "spawned"), and its value before the step and now.
struct UndoChange {
    std::string Target;
    std::string What;
    std::string Before;
    std::string Now;
};

// One undo of the person or an agent: what the edits of one group (UndoStack::BeginGroup) changed, as it was before
// them. Commands record into it just before they change something. Only changes the person would call edits are
// recorded: entity spawn / patch / despawn (the fields the command named), tuning patches, material overrides and
// prefab files. Simulation progress (sim_step, physics moving things) is not an edit and stays.
class UndoStep {
public:
    UndoStep(EditSource InSource, u64 InGroup, const runtime::Runtime& SourceRuntime);

    void BeforeComponentFields(
        const world::World& SourceWorld,
        world::EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    void BeforeComponentRemoved(const world::World& SourceWorld, world::EntityId Entity, std::string_view Component);
    void BeforeName(const world::World& SourceWorld, world::EntityId Entity);
    void BeforeEntityDestroyed(const world::World& SourceWorld, world::EntityId Entity);
    void BeforeEntitySpawned(const core::Uuid& Id);
    // Tuning and material commands change nothing when they fail, so they record the value from before once they
    // succeeded.
    void AfterTuningPatch(std::string_view Domain, const core::Json& Before);
    void AfterMaterialChange(core::Json OverridesBefore);
    void BeforePrefabFileWrite(const std::string& PhysicalPath);

    [[nodiscard]] const EditSource& GetSource() const noexcept {
        return Source;
    }
    [[nodiscard]] u64 GetGroup() const noexcept {
        return Group;
    }
    [[nodiscard]] bool IsEmpty() const noexcept;
    [[nodiscard]] bool IsOfCurrentScene(const runtime::Runtime& TargetRuntime) const noexcept;
    [[nodiscard]] UndoSummary Summarize(const runtime::Runtime& TargetRuntime) const;
    // What the step changed, one line per field, entity or file, with the value before it and the value now.
    [[nodiscard]] std::vector<UndoChange> ListChanges(const runtime::Runtime& TargetRuntime) const;
    void ForgetEntities() noexcept {
        Entities.clear();
    }

    // Puts everything back and returns the step that takes this back in turn.
    [[nodiscard]] UndoStep Restore(runtime::Runtime& TargetRuntime, UndoResult& Result) const;

private:
    friend class UndoStack;

    struct ComponentBefore {
        bool Existed = false;
        core::Json Fields = core::Json::MakeObject();
        core::Json Removed;
    };
    struct EntityBefore {
        core::Uuid Id{};
        bool Existed = true;
        std::optional<std::string> Name;
        core::Json Destroyed;
        std::map<std::string, ComponentBefore, std::less<>> Components;
    };

    [[nodiscard]] EntityBefore& Touch(const core::Uuid& Id);
    [[nodiscard]] UndoStep MakeInverse(const runtime::Runtime& TargetRuntime) const;
    void RestoreEntities(runtime::Runtime& TargetRuntime, UndoResult& Result) const;
    static void RestoreEntity(runtime::Runtime& TargetRuntime, const EntityBefore& Before, UndoResult& Result);
    static void RestoreComponent(
        runtime::Runtime& TargetRuntime,
        world::EntityId Entity,
        const std::string& Component,
        const ComponentBefore& Before,
        UndoResult& Result
    );
    void RecordRestoredAsSceneEdits(runtime::Runtime& TargetRuntime) const;

    EditSource Source;
    u64 Group = 0;
    u64 SceneGeneration = 0;
    world::SceneEditSet SceneEditsBefore;
    std::vector<EntityBefore> Entities;  // first touch order
    std::map<std::string, core::Json, std::less<>> TuningBefore;
    std::optional<core::Json> MaterialsBefore;
    std::map<std::string, std::optional<std::string>, std::less<>> PrefabFilesBefore;
};

// Every edit of the person and the agents in the order they were made, newest last: the one undo history of a
// Runtime (EditorCommandRegistry owns it). Owner-thread only.
class UndoStack {
public:
    static constexpr usize MaxSteps = 100;

    // Source's edits from here to EndGroup are one step (a slider drag, an AI reply). An edit by someone else in
    // between starts a new step after it, so steps always undo newest first. HeldEntity: others cannot edit it
    // meanwhile. Returns the id its steps carry.
    u64 BeginGroup(const EditSource& Source, std::optional<core::Uuid> HeldEntity = std::nullopt);
    void EndGroup(const EditSource& Source);
    [[nodiscard]] bool HasOpenGroup(const EditSource& Source) const;
    [[nodiscard]] bool IsHeldByOther(const core::Uuid& Entity, const EditSource& Source) const;

    // The step an edit of Source is recorded in, called just before the edit. Its group must be open.
    [[nodiscard]] UndoStep& RecordStep(const EditSource& Source, const runtime::Runtime& SourceRuntime);
    // The newest step if Source's open group made it.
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
    // What Undo took back, the next redo last.
    [[nodiscard]] const std::vector<UndoStep>& GetUndone() const noexcept {
        return Undone;
    }

    // True while an undoable step of that group is left.
    [[nodiscard]] bool HasStepOf(u64 Group) const;

    // They change nothing when there is nothing to undo or redo.
    [[nodiscard]] UndoResult Undo(runtime::Runtime& TargetRuntime);
    [[nodiscard]] UndoResult Redo(runtime::Runtime& TargetRuntime);
    // Takes back only GetSteps()[Index], however old, and records that as a new step of By (so Undo brings the edit
    // back, in By's open group if it has one): what it changed goes back to before it, later edits of the same fields
    // included. Changes nothing when Index is past the end.
    [[nodiscard]] UndoResult Revert(usize Index, runtime::Runtime& TargetRuntime, const EditSource& By);

private:
    struct OpenGroup {
        EditSource Source;
        u64 Id = 0;
        std::optional<core::Uuid> HeldEntity;
    };

    [[nodiscard]] static UndoResult RestoreNewest(
        std::vector<UndoStep>& From,
        std::vector<UndoStep>& To,
        runtime::Runtime& TargetRuntime
    );

    std::vector<OpenGroup> OpenGroups;
    u64 LastGroup = 0;
    std::vector<UndoStep> Steps;
    std::vector<UndoStep> Undone;  // newest undo last; a new edit drops them
};

}  // namespace plana::agent
