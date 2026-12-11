#include "plana/gameplay/GameModule.h"

#include <format>
#include <functional>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/world/World.h"

namespace plana::gameplay {

void GameInputContexts::RegisterContext(core::StringId Name, platform::InputContextBindings Bindings) {
    if (Map != nullptr) {
        Map->RegisterContext(Name, std::move(Bindings));
    }
}

bool GameInputContexts::HasContext(core::StringId Name) const {
    return Map != nullptr && Map->HasContext(Name);
}

void GameInputContexts::SetActiveContext(core::StringId Name) {
    if (Map != nullptr) {
        Map->SetActiveContext(Name);
    }
}

core::StringId GameInputContexts::GetActiveContext() const {
    return Map != nullptr ? Map->GetActiveContext() : core::StringId{};
}

GameSystemRegistrar::GameSystemRegistrar(
    world::SystemScheduler& InSystems,
    std::string InNamePrefix,
    const GameStateResource* InStates
)
    : Systems(&InSystems)
    , NamePrefix(std::move(InNamePrefix))
    , States(InStates) {}

world::SystemPlacement GameSystemRegistrar::ToStateTransition(EventSystemPlacement Placement, RunWhen When) {
    world::SystemPlacement Result{
        .Name = std::move(Placement.Name),
        .Stage = world::SystemStage::StateTransition,
        .After = std::move(Placement.After),
        .Before = std::move(Placement.Before),
    };
    // gameplay.state_transition has set GameStateResource::Exited and Entered; the state left keeps its entities for
    // its OnExit systems, and the state entered sees them gone.
    Result.After.emplace_back("gameplay.state_transition");
    if (When == RunWhen::OnExit) {
        Result.Before.emplace_back("gameplay.despawn_on_exit");
    } else {
        Result.After.emplace_back("gameplay.despawn_on_exit");
    }
    return Result;
}

world::SystemPlacement GameSystemRegistrar::ToPlayerJoined(EventSystemPlacement Placement) {
    world::SystemPlacement Result{
        .Name = std::move(Placement.Name),
        .Stage = world::SystemStage::Input,
        .After = std::move(Placement.After),
        .Before = std::move(Placement.Before),
    };
    // gameplay.end_player_joins empties JoinedPlayers; it is the first engine system of the stage, so the joined
    // systems run before the game's other Input systems too.
    Result.Before.emplace_back("gameplay.end_player_joins");
    return Result;
}

void GameSystemRegistrar::ForEachJoinedPlayer(
    world::World& Target,
    const std::function<void(PlayerComponent&)>& Function
) {
    const auto* const Joined = std::as_const(Target).TryGetResource<JoinedPlayers>();
    if (Joined == nullptr) {
        return;
    }
    for (const world::EntityRef& PlayerRef : Joined->Players) {
        if (auto* const Player = Target.TryGet<PlayerComponent>(Target.Resolve(PlayerRef))) {
            Function(*Player);
        }
    }
}

// NOLINTNEXTLINE(readability-function-size): one check per placement rule, then the wrapped body.
core::Result<void> GameSystemRegistrar::AddErased(
    world::SystemPlacement Placement,
    RunCondition Condition,
    const world::SystemAccess& ReadNames,
    world::SystemAccess WriteNames,
    world::SystemAccess SendNames,
    ErasedRun Run
) {
    if (!Placement.Name.starts_with(NamePrefix) || Placement.Name.size() == NamePrefix.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("game system '{}' must be named '{}<system>'", Placement.Name, NamePrefix)
        );
    }
    // Game state changes only in fixed ticks; rendering only reads it (ARCHITECTURE.md 3.5).
    if (!world::IsFixedTickStage(Placement.Stage)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' is in the per-frame stage {}; game systems run in the fixed-tick stages "
                "Input..StateTransition",
                Placement.Name,
                core::EnumName(Placement.Stage)
            )
        );
    }
    const bool StateHook = Condition.When == RunWhen::OnEnter || Condition.When == RunWhen::OnExit;
    // Event systems run on paused ticks too (see GameSystemRegistrar).
    const bool RunsWhenPaused = StateHook || Condition.When == RunWhen::OnPlayerJoined;
    const bool InGameState = Condition.When == RunWhen::InState || StateHook;
    if (Placement.Stage == world::SystemStage::StateTransition && !StateHook) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' is in the StateTransition stage, which runs only the systems AddOnEnter and "
                "AddOnExit add",
                Placement.Name
            )
        );
    }
    if (InGameState && (States == nullptr || !States->Has(Condition.State))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' runs in game state '{}', which the game did not register "
                "(GameComponentRegistrar::RegisterGameState)",
                Placement.Name,
                Condition.State.GetText()
            )
        );
    }
    world::SystemDescription EngineDescription{};
    EngineDescription.Name = std::move(Placement.Name);
    EngineDescription.Stage = Placement.Stage;
    EngineDescription.After = std::move(Placement.After);
    EngineDescription.Before = std::move(Placement.Before);
    // Prefabs a PrePhysics game system spawns enter at the world.apply_commands sync point, before physics.
    if (EngineDescription.Stage == world::SystemStage::PrePhysics) {
        EngineDescription.Before.emplace_back("world.apply_commands");
    }
    EngineDescription.Reads = ReadNames;
    EngineDescription.Writes = std::move(WriteNames);
    EngineDescription.Sends = std::move(SendNames);
    EngineDescription.Run =
        [Body = std::move(Run), Condition, RunsWhenPaused, InGameState](world::SystemContext& RunContext) {
            const world::World& Target = *RunContext.TargetWorld;
            const auto* const Time = Target.TryGetResource<world::FixedTime>();
            if (Time == nullptr || (Time->IsPaused() && !RunsWhenPaused)) {
                return;
            }
            if (InGameState) {
                const auto* const State = Target.TryGetResource<GameStateResource>();
                const core::StringId* const Compared = (State == nullptr) ? nullptr
                    : (Condition.When == RunWhen::InState)                ? &State->Current
                    : (Condition.When == RunWhen::OnEnter)                ? &State->Entered
                                                                          : &State->Exited;
                if (Compared == nullptr || *Compared != Condition.State) {
                    return;
                }
            }
            Body(*RunContext.TargetWorld);
        };
    return Systems->AddSystem(std::move(EngineDescription));
}
core::Json IGameModule::Inspect(const world::World& SourceWorld) const {
    (void)SourceWorld;
    return core::Json::MakeObject();
}

}  // namespace plana::gameplay
