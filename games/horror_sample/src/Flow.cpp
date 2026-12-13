#include "plana/games/horror_sample/Flow.h"

#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using ReachExitWorld = gameplay::GameWorld<
    world::Reads<physics::SensorEnteredMessage, ExitZoneComponent, gameplay::PlayerComponent>,
    world::Writes<PlayerEscapedMessage>>;
using EndRoundWorld = gameplay::GameWorld<
    world::Reads<PlayerCaughtMessage, PlayerEscapedMessage>,
    world::Writes<>,
    world::Sends<gameplay::GameStateChangeRequest>>;
using StopWorld = gameplay::GameWorld<world::Reads<>, world::Writes<physics::CharacterMoveInputComponent>>;

// A player character that comes into an exit zone (a sensor) escapes.
void ReachExit(ReachExitWorld& WorldRef) {
    for (const physics::SensorEnteredMessage& Entered : WorldRef.ReadMessages<physics::SensorEnteredMessage>()) {
        if (WorldRef.TryGet<ExitZoneComponent>(WorldRef.Resolve(Entered.Sensor)) == nullptr) {
            continue;
        }
        const world::EntityId Character = WorldRef.Resolve(Entered.Other);
        bool IsPlayerCharacter = false;
        WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/,
                                                     const gameplay::PlayerComponent& Player) {
            IsPlayerCharacter = IsPlayerCharacter || WorldRef.Resolve(Player.Controlled) == Character;
        });
        if (IsPlayerCharacter) {
            WorldRef.WriteMessage(PlayerEscapedMessage{.Character = Entered.Other});
        }
    }
}

// The round ends on the tick the player is caught or escapes; a catch on the same tick wins.
void EndRound(EndRoundWorld& WorldRef) {
    if (!WorldRef.ReadMessages<PlayerCaughtMessage>().empty()) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Caught));
    } else if (!WorldRef.ReadMessages<PlayerEscapedMessage>().empty()) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Escaped));
    }
}

// Once the round is over nobody walks on: the player's and the chaser's last move input would otherwise stay.
void StopCharacters(StopWorld& WorldRef) {
    WorldRef.Each<physics::CharacterMoveInputComponent>([](world::EntityId /*Entity*/,
                                                           physics::CharacterMoveInputComponent& Move) {
        Move.MoveInput = core::Vec2{0.0f, 0.0f};
    });
}

}  // namespace

const core::TypeDescriptor& ExitZoneComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ExitZoneComponent>(
            "ExitZone",
            "Horror sample escape area: a player character that comes into this entity's sensor escapes."
        )
            .Build();
    return Descriptor;
}

void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameState(HorrorState::Playing);
    Components.RegisterComponent<ExitZoneComponent>();
}

core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, where this tick's sensor messages are.
    world::SystemPlacement Exit{};
    Exit.Name = "horror_sample.reach_exit";
    Exit.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added = Systems.AddInState<ReachExitWorld>(HorrorState::Playing, std::move(Exit), ReachExit);
        !Added) {
        return Added;
    }
    // Reading PlayerCaughtMessage and PlayerEscapedMessage puts it after horror_sample.catch and reach_exit.
    world::SystemPlacement End{};
    End.Name = "horror_sample.end_round";
    End.Stage = world::SystemStage::PostPhysics;
    if (core::Result<void> Added = Systems.AddInState<EndRoundWorld>(HorrorState::Playing, std::move(End), EndRound);
        !Added) {
        return Added;
    }
    return Systems
        .AddOnExit<StopWorld>(HorrorState::Playing, {.Name = "horror_sample.stop_characters"}, StopCharacters);
}

}  // namespace plana::games::horror_sample
