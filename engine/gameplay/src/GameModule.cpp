#include "plana/gameplay/GameModule.h"

#include <format>
#include <functional>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

u32 GamePhysics::LayerBit(core::StringId Layer) const {
    return World->LayerBit(Layer);
}
u32 GamePhysics::LayerMask(std::initializer_list<core::StringId> Layers) const {
    return World->LayerMask(Layers);
}
u32 GamePhysics::LayerMask(std::span<const core::StringId> Layers) const {
    return World->LayerMask(Layers);
}

physics::RaycastHit GamePhysics::RaycastClosest(const physics::RaycastQuery& Query) const {
    return World->RaycastClosest(Query);
}
std::vector<physics::RaycastHit> GamePhysics::RaycastAll(const physics::RaycastQuery& Query) const {
    return World->RaycastAll(Query);
}
physics::SweepHit GamePhysics::SweepSphereClosest(const physics::SphereSweepQuery& Query) const {
    return World->SweepSphereClosest(Query);
}
std::vector<physics::SweepHit> GamePhysics::SweepSphereAll(const physics::SphereSweepQuery& Query) const {
    return World->SweepSphereAll(Query);
}
physics::SweepHit GamePhysics::SweepCapsuleClosest(const physics::CapsuleSweepQuery& Query) const {
    return World->SweepCapsuleClosest(Query);
}
std::vector<physics::SweepHit> GamePhysics::SweepCapsuleAll(const physics::CapsuleSweepQuery& Query) const {
    return World->SweepCapsuleAll(Query);
}
std::vector<physics::OverlapHit> GamePhysics::OverlapSphere(const physics::SphereOverlapQuery& Query) const {
    return World->OverlapSphere(Query);
}
std::vector<physics::OverlapHit> GamePhysics::OverlapBox(const physics::BoxOverlapQuery& Query) const {
    return World->OverlapBox(Query);
}
std::vector<physics::OverlapHit> GamePhysics::OverlapCapsule(const physics::CapsuleOverlapQuery& Query) const {
    return World->OverlapCapsule(Query);
}

bool GamePhysics::IsBodyActive(world::EntityId Entity) const {
    return World->IsBodyActive(Entity);
}

GameSystemRegistrar::GameSystemRegistrar(
    world::SystemScheduler& InSystems,
    std::string InNamePrefix,
    const GameStateResource* InStates
)
    : Systems(&InSystems)
    , NamePrefix(std::move(InNamePrefix))
    , States(InStates) {}

world::SystemPlacement GameSystemRegistrar::ToStateTransition(
    EventSystemPlacement Placement,
    const RunCondition& Condition
) const {
    // A pause lives inside its game state: it is left before that state and entered after it.
    const bool OfPause = States != nullptr && States->HasPause(Condition.State);
    world::SystemPlacement Result{
        .Name = std::move(Placement.Name),
        .Stage = world::SystemStage::StateTransition,
        .After = std::move(Placement.After),
        .Before = std::move(Placement.Before),
        .Machines = Placement.Machines,
    };
    Result.After.emplace_back("gameplay.state_transition");
    if (Condition.When == RunWhen::OnExit) {
        (OfPause ? Result.Before : Result.After).emplace_back("gameplay.apply_pause_exit");
        Result.Before.emplace_back("gameplay.despawn_on_exit");
    } else {
        Result.After.emplace_back("gameplay.apply_state_exit");
        (OfPause ? Result.After : Result.Before).emplace_back("gameplay.apply_state_enter");
    }
    return Result;
}

world::SystemPlacement GameSystemRegistrar::ToPlayerJoined(EventSystemPlacement Placement) {
    world::SystemPlacement Result{
        .Name = std::move(Placement.Name),
        .Stage = world::SystemStage::Input,
        .After = std::move(Placement.After),
        .Before = std::move(Placement.Before),
        .Machines = Placement.Machines,
    };
    Result.Before.emplace_back("gameplay.end_player_joins");
    return Result;
}

void GameSystemRegistrar::ForEachJoiningPlayer(
    world::World& Target,
    const std::function<void(PlayerComponent&)>& Function
) {
    std::vector<world::EntityId> Joining;
    std::as_const(Target).Each<PlayerRuntimeComponent>(
        [&Joining](world::EntityId Entity, const PlayerRuntimeComponent& Player) {
            if (Player.Joining) {
                Joining.push_back(Entity);
            }
        }
    );
    for (const world::EntityId Entity : Joining) {
        if (auto* const Player = Target.TryGet<PlayerComponent>(Entity)) {
            Function(*Player);
        }
    }
}

void GameSystemRegistrar::FailNoRun(const std::string& SystemName) {
    if (Outcome) {
        Outcome =
            core::Fail(core::ErrorCode::InvalidData, std::format("game system '{}' has no Run function", SystemName));
    }
}

core::Result<void> GameSystemRegistrar::CheckPlacement(
    const world::SystemPlacement& Placement,
    const RunCondition& Condition
) const {
    if (!Placement.Name.starts_with(NamePrefix) || Placement.Name.size() == NamePrefix.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("game system '{}' must be named '{}<system>'", Placement.Name, NamePrefix)
        );
    }
    if (!world::IsFixedTickStage(Placement.Stage.Value)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' is in the per-frame stage {}; game systems run in the fixed-tick stages "
                "Input..StateTransition",
                Placement.Name,
                core::EnumName(Placement.Stage.Value)
            )
        );
    }
    if (Placement.Stage == world::SystemStage::StateTransition && !Condition.IsStateHook()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' is in the StateTransition stage, which runs only the systems AddOnEnter and "
                "AddOnExit add",
                Placement.Name
            )
        );
    }
    if (Condition.InGameState() &&
        (States == nullptr || !(States->Has(Condition.State) || States->HasPause(Condition.State)))) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "game system '{}' runs in game state '{}', which the game did not register "
                "(GameComponentRegistrar::RegisterGameState, RegisterPauseState)",
                Placement.Name,
                Condition.State.GetText()
            )
        );
    }
    return {};
}

void GameSystemRegistrar::AddErased(
    world::SystemPlacement Placement,
    RunCondition Condition,
    const world::SystemAccess& ReadNames,
    world::SystemAccess WriteNames,
    world::SystemAccess SendNames,
    ErasedRun Run
) {
    if (!Outcome) {
        return;
    }
    Outcome = CheckPlacement(Placement, Condition);
    if (!Outcome) {
        return;
    }
    const bool InGameState = Condition.InGameState();
    world::SystemDescription EngineDescription{};
    EngineDescription.Name = std::move(Placement.Name);
    EngineDescription.Stage = Placement.Stage;
    EngineDescription.After = std::move(Placement.After);
    EngineDescription.Before = std::move(Placement.Before);
    EngineDescription.Machines = Placement.Machines;
    EngineDescription.Reads = ReadNames;
    EngineDescription.Writes = std::move(WriteNames);
    EngineDescription.Sends = std::move(SendNames);
    if (InGameState) {
        const bool OfPause = States->HasPause(Condition.State);
        // A state can change while a pause is over it, so every hook runs in a pause.
        if (OfPause || Condition.IsStateHook()) {
            EngineDescription.InPause = world::WhilePaused::RunsInGamePause;
        }
        EngineDescription.OnlyIn = {
            .Switch = core::StringId::FromText(core::EnumName(Condition.When)),
            .Case = Condition.State,
        };
    }
    EngineDescription.Run = [Body = std::move(Run), Condition, InGameState](world::SystemContext& RunContext) {
        if (InGameState) {
            const auto* const State = std::as_const(*RunContext.TargetWorld).TryGetResource<GameStateResource>();
            if (State == nullptr || !Condition.Holds(*State)) {
                return;
            }
        }
        Body(*RunContext.TargetWorld);
    };
    Outcome = Systems->AddSystem(std::move(EngineDescription));
}

bool GameSystemRegistrar::RunCondition::Holds(const GameStateResource& Current) const noexcept {
    switch (When) {
        case RunWhen::InState:
            return Current.Current == State || Current.Pause == State;
        case RunWhen::OnEnter:
            return Current.Entered == State || Current.PauseEntered == State;
        case RunWhen::OnExit:
            return Current.Exited == State || Current.PauseExited == State;
        case RunWhen::Always:
        case RunWhen::OnPlayerJoined:
            return true;
    }
    std::unreachable();
}

}  // namespace plana::gameplay
