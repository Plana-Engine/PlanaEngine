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

struct AgentUndoTurnSummary {
    u32 EntityCount = 0;
    u32 TuningDomainCount = 0;
    bool ChangedMaterials = false;
    u32 PrefabFileCount = 0;
    bool SceneReplaced = false;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return EntityCount == 0u && TuningDomainCount == 0u && !ChangedMaterials && PrefabFileCount == 0u &&
            !SceneReplaced;
    }
};

struct AgentUndoResult {
    u32 EntitiesRestored = 0;
    u32 EntitiesRemoved = 0;
    std::vector<std::string> TuningDomainsRestored;
    bool MaterialsRestored = false;
    u32 PrefabFilesRestored = 0;
    std::vector<std::string> Problems;
};

// Records the world changes agent commands make, grouped into turns, so the DevTools AI chat can undo one AI reply
// (AgentDispatcher::SetUndoJournal). Only changes the person would call edits are recorded: entity spawn / patch /
// destroy (the fields the command named), live tuning patches, material overrides and prefab files written. Simulation
// progress (sim_step, timelines, physics moving things) is not an edit and stays. Undoing a turn also puts back the
// unsaved scene change set (Runtime::GetSceneEdits) as it was when the turn began. Owner-thread only.
class AgentUndoJournal {
public:
    static constexpr usize MaxTurns = 20;

    AgentUndoJournal();
    ~AgentUndoJournal();

    AgentUndoJournal(const AgentUndoJournal&) = delete;
    AgentUndoJournal& operator=(const AgentUndoJournal&) = delete;

    void BeginTurn(const runtime::Runtime& SourceRuntime);
    [[nodiscard]] bool EndTurn();

    void BeforeComponentFields(
        const world::World& SourceWorld,
        world::EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    void BeforeComponentRemoved(const world::World& SourceWorld, world::EntityId Entity, std::string_view Component);
    void BeforeName(const world::World& SourceWorld, world::EntityId Entity);
    void BeforeEntityDestroyed(const world::World& SourceWorld, world::EntityId Entity);
    void AfterEntitySpawned(const world::World& SourceWorld, world::EntityId Entity);
    void BeforeTuningPatch(const runtime::Runtime& SourceRuntime, std::string_view Domain);
    void BeforeMaterialChange(const runtime::Runtime& SourceRuntime);
    void BeforePrefabFileWrite(const std::string& PhysicalPath);
    void NoteSceneReplaced();

    [[nodiscard]] usize GetTurnCount() const noexcept;
    [[nodiscard]] AgentUndoTurnSummary GetLastTurnSummary() const;
    [[nodiscard]] AgentUndoResult UndoLastTurn(runtime::Runtime& TargetRuntime);
    void Clear() noexcept;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
