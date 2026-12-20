#include "plana/gameplay/GameModule.h"

#include <format>
#include <functional>
#include <utility>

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

world::SystemPlacement GameSystemRegistrar::ToStateTransition(EventSystemPlacement Placement, RunWhen When) {
    world::SystemPlacement Result{
        .Name = std::move(Placement.Name),
        .Stage = world::SystemStage::StateTransition,
        .After = std::move(Placement.After),
        .Before = std::move(Placement.Before),
    };
    Result.After.emplace_back("gameplay.state_transition");
    if (When == RunWhen::OnExit) {
        Result.Before.emplace_back("gameplay.despawn_on_exit");
    } else {
        Result.After.emplace_back("gameplay.apply_state_exit");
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
        if (auto* const Player = Target.TryGet<PlayerComponent>(PlayerRef)) {
            Function(*Player);
        }
    }
}

void GameSystemRegistrar::FailNoRun(const std::string& SystemName) {
    Keep(core::Fail(core::ErrorCode::InvalidData, std::format("game system '{}' has no Run function", SystemName)));
}

void GameSystemRegistrar::Keep(core::Result<void> Added) {
    if (Outcome && !Added) {
        Outcome = std::move(Added);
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
    if (!Outcome) {
        return {};
    }
    if (!Placement.Name.starts_with(NamePrefix) || Placement.Name.size() == NamePrefix.size()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("game system '{}' must be named '{}<system>'", Placement.Name, NamePrefix)
        );
    }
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
    if (EngineDescription.Stage == world::SystemStage::PrePhysics) {
        EngineDescription.Before.emplace_back("world.apply_commands");
    }
    EngineDescription.Reads = ReadNames;
    EngineDescription.Writes = std::move(WriteNames);
    EngineDescription.Sends = std::move(SendNames);
    EngineDescription.Run = [Body = std::move(Run), Condition, InGameState](world::SystemContext& RunContext) {
        const world::World& Target = *RunContext.TargetWorld;
        const auto* const Time = Target.TryGetResource<world::FixedTime>();
        if (Time == nullptr) {
            return;
        }
        if (Time->IsPausedByTools() || (Time->PausedByGame && !InGameState)) {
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

}  // namespace plana::gameplay
