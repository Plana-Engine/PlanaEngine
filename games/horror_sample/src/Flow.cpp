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
using StartRoundWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerComponent, gameplay::PlayerInputs>,
    world::Writes<>,
    world::Sends<gameplay::GameStateChangeRequest>>;
using ReturnToTitleWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime>,
    world::Writes<ExitZoneComponent>,
    world::Sends<gameplay::SceneLoadRequest>>;

// The engine's default input context names it (platform::InputActionMap::ResetDefaults).
constexpr core::StringId StartAction = "interact"_id;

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

// On the title, any player's "interact" press starts the round.
void StartRound(StartRoundWorld& WorldRef) {
    const gameplay::PlayerInputs& Inputs = WorldRef.GetResource<gameplay::PlayerInputs>();
    bool Pressed = false;
    WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        Pressed = Pressed || Inputs.ForPlayer(Player).WasActionPressed(StartAction);
    });
    if (Pressed) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Playing));
    }
}

// After the escaped pause the scene starts again, on the title.
void ReturnToTitle(ReturnToTitleWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    bool Return = false;
    WorldRef.Each<ExitZoneComponent>([&](world::EntityId /*Entity*/, ExitZoneComponent& Zone) {
        Return = Zone.TitleTimer.Tick(DeltaSec) || Return;
    });
    if (Return) {
        WorldRef.SendRequest(gameplay::SceneLoadRequest{.NextState = gameplay::GameStateName(HorrorState::Title)});
    }
}

}  // namespace

const core::TypeDescriptor& ExitZoneComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ExitZoneComponent>(
            "ExitZone",
            "Horror sample escape area: a player character that comes into this entity's sensor escapes, and the title "
            "comes back after TitleTimer."
        )
            .Field("TitleTimer", &ExitZoneComponent::TitleTimer)
            .Build();
    return Descriptor;
}

void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameState(HorrorState::Title);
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
    if (core::Result<void> Added =
            Systems
                .AddOnExit<StopWorld>(HorrorState::Playing, {.Name = "horror_sample.stop_characters"}, StopCharacters);
        !Added) {
        return Added;
    }
    // Input, where this tick's presses are.
    world::SystemPlacement Start{};
    Start.Name = "horror_sample.start_round";
    Start.Stage = world::SystemStage::Input;
    if (core::Result<void> Added =
            Systems.AddInState<StartRoundWorld>(HorrorState::Title, std::move(Start), StartRound);
        !Added) {
        return Added;
    }
    world::SystemPlacement Return{};
    Return.Name = "horror_sample.return_to_title";
    Return.Stage = world::SystemStage::PostPhysics;
    return Systems.AddInState<ReturnToTitleWorld>(HorrorState::Escaped, std::move(Return), ReturnToTitle);
}

}  // namespace plana::games::horror_sample
