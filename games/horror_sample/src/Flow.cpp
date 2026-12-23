#include "plana/games/horror_sample/Flow.h"

#include <algorithm>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/navigation/Navigation.h"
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
using StopWorld = gameplay::GameWorld<
    world::Reads<navigation::NavigationAgentComponent>,
    world::Writes<physics::CharacterMoveInputComponent>,
    world::Sends<navigation::NavigationStopRequest>>;
using StartRoundWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerComponent, gameplay::PlayerInputs>,
    world::Writes<>,
    world::Sends<gameplay::GameStateChangeRequest>>;
using ReturnToTitleWorld = gameplay::
    GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<>, world::Sends<gameplay::SceneLoadRequest>>;

constexpr core::StringId StartAction = "interact"_id;
// Sent by the escaped screen (game://ui/escaped.ui.json) when the ending video ends or the player skips it.
constexpr core::StringId EndingDoneAction = "horror.ending_done"_id;

void ReachExit(ReachExitWorld& World) {
    for (const physics::SensorEnteredMessage& Entered : World.ReadMessages<physics::SensorEnteredMessage>()) {
        if (World.TryGet<ExitZoneComponent>(Entered.Sensor) == nullptr) {
            continue;
        }
        if (gameplay::FindControllingPlayer(World, World.Resolve(Entered.Other)).IsValid()) {
            World.WriteMessage(PlayerEscapedMessage{.Character = Entered.Other});
        }
    }
}

void EndRound(EndRoundWorld& World) {
    if (!World.ReadMessages<PlayerCaughtMessage>().empty()) {
        World.SendRequest(gameplay::ChangeGameState(HorrorState::Caught));
    } else if (!World.ReadMessages<PlayerEscapedMessage>().empty()) {
        World.SendRequest(gameplay::ChangeGameState(HorrorState::Escaped));
    }
}

void StopCharacters(StopWorld& World) {
    World.Each<physics::CharacterMoveInputComponent>([](world::EntityId /*Entity*/,
                                                        physics::CharacterMoveInputComponent& Move) {
        Move.MoveInput = core::Vec2{0.0f, 0.0f};
    });
    World.Each<navigation::NavigationAgentComponent>(
        [&World](world::EntityId Entity, const navigation::NavigationAgentComponent& /*Agent*/) {
            World.SendRequest(navigation::NavigationStopRequest{.Agent = World.MakeRef(Entity)});
        }
    );
}

void StartRound(StartRoundWorld& World) {
    const gameplay::PlayerInputs& Inputs = World.GetResource<gameplay::PlayerInputs>();
    const bool Pressed =
        World
            .Find<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
                return Inputs.ForPlayer(Player).WasActionPressed(StartAction);
            })
            .IsValid();
    if (Pressed) {
        World.SendRequest(gameplay::ChangeGameState(HorrorState::Playing));
    }
}

void ReturnToTitle(ReturnToTitleWorld& World) {
    const bool EndingDone = std::ranges::any_of(
        World.ReadMessages<gameplay::UiActionMessage>(),
        [](const gameplay::UiActionMessage& Message) {
            return Message.Action == EndingDoneAction;
        }
    );
    if (EndingDone) {
        World.SendRequest(gameplay::SceneLoadRequest{.NextState = gameplay::GameStateName(HorrorState::Title)});
    }
}

}  // namespace

const core::TypeDescriptor& ExitZoneComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ExitZoneComponent>(
            "Horror sample escape area: a player character that comes into this entity's sensor escapes."
        )
            .Build();
    return Descriptor;
}

void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameState(HorrorState::Title);
    Components.RegisterComponent<ExitZoneComponent>();
    Components.RegisterUiAction(EndingDoneAction.GetText());
}

void RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.reach_exit", .Stage = world::SystemStage::Gameplay},
        ReachExit
    );
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.end_round", .Stage = world::SystemStage::Gameplay},
        EndRound
    );
    Systems.AddOnExit(HorrorState::Playing, {.Name = "horror_sample.stop_characters"}, StopCharacters);
    Systems.AddInState(
        HorrorState::Title,
        {.Name = "horror_sample.start_round", .Stage = world::SystemStage::Input},
        StartRound
    );
    Systems.AddInState(
        HorrorState::Escaped,
        {.Name = "horror_sample.return_to_title", .Stage = world::SystemStage::Gameplay},
        ReturnToTitle
    );
}

}  // namespace plana::games::horror_sample
