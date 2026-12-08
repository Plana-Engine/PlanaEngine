#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::agent {

// What one recorded turn changed, for the undo button's label.
struct AgentUndoTurnSummary {
    u32 EntityCount = 0;
    u32 TuningDomainCount = 0;
    bool ChangedMaterials = false;
    // Prefab files the turn wrote (prefab.create).
    u32 PrefabFileCount = 0;
    // A scene was loaded, reloaded or cleared during the turn: its entity changes cannot be undone.
    bool SceneReplaced = false;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return EntityCount == 0u && TuningDomainCount == 0u && !ChangedMaterials && PrefabFileCount == 0u &&
            !SceneReplaced;
    }
};

// What undoing a turn did.
struct AgentUndoResult {
    // Entities put back as they were before the turn (patched, renamed, components removed or destroyed).
    u32 EntitiesRestored = 0;
    // Entities the turn spawned, destroyed again.
    u32 EntitiesRemoved = 0;
    std::vector<std::string> TuningDomainsRestored;
    bool MaterialsRestored = false;
    // Prefab files put back as they were (or deleted when the turn created them).
    u32 PrefabFilesRestored = 0;
    // Changes that could not be undone, one sentence each.
    std::vector<std::string> Problems;
};

// Records the world changes agent commands make, grouped into turns, so the DevTools AI chat can undo one AI reply
// (AgentDispatcher::SetUndoJournal). Only changes the person would call edits are recorded: entity spawn / patch /
// destroy (the fields the command named), live tuning patches, material overrides and prefab files written. Simulation
// progress (sim.step, timelines, physics moving things) is not an edit and stays. Undoing a turn also puts back the
// unsaved scene change set (Runtime::GetSceneEdits) as it was when the turn began. Owner-thread only.
class AgentUndoJournal {
public:
    // Turns kept; the oldest is forgotten past this.
    static constexpr usize MaxTurns = 20;

    AgentUndoJournal();
    ~AgentUndoJournal();

    AgentUndoJournal(const AgentUndoJournal&) = delete;
    AgentUndoJournal& operator=(const AgentUndoJournal&) = delete;

    // Starts recording a turn (ends one still open). Keeps the scene change set as it is now.
    void BeginTurn(const runtime::Runtime& SourceRuntime);
    // Stops recording; a turn that changed nothing is dropped. True when the turn was kept (or none was open: false).
    [[nodiscard]] bool EndTurn();

    // Hooks the dispatcher calls right before it changes something (after validation). The first call for a target
    // in a turn keeps the value from before the turn; later calls add nothing.
    void BeforeComponentFields(
        const world::World& SourceWorld,
        world::EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    void BeforeComponentRemoved(const world::World& SourceWorld, world::EntityId Entity, std::string_view Component);
    void BeforeNameAndTag(const world::World& SourceWorld, world::EntityId Entity);
    void BeforeEntityDestroyed(const world::World& SourceWorld, world::EntityId Entity);
    // Called after a spawn (the entity did not exist before the turn).
    void AfterEntitySpawned(const world::World& SourceWorld, world::EntityId Entity);
    void BeforeTuningPatch(const runtime::Runtime& SourceRuntime, std::string_view Domain);
    void BeforeMaterialChange(const runtime::Runtime& SourceRuntime);
    // Before a prefab file is written: keeps its content (or that it did not exist) so undo can put it back.
    void BeforePrefabFileWrite(const std::string& PhysicalPath);
    // scene.load / scene.reload / scene.clear: the entities recorded so far are gone.
    void NoteSceneReplaced();

    // Recorded turns that changed something, oldest first.
    [[nodiscard]] usize GetTurnCount() const noexcept;
    // Summary of the newest recorded turn (empty when there is none or while recording).
    [[nodiscard]] AgentUndoTurnSummary GetLastTurnSummary() const;
    // Undoes the newest recorded turn and forgets it. Ends a turn still being recorded first.
    [[nodiscard]] AgentUndoResult UndoLastTurn(runtime::Runtime& TargetRuntime);
    void Clear() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
