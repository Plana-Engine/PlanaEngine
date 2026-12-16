#include "plana/games/horror_sample/Flow.h"

#include <algorithm>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiAction.h"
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
using ReturnToTitleWorld = gameplay::
    GameWorld<world::Reads<gameplay::UiActionMessage>, world::Writes<>, world::Sends<gameplay::SceneLoadRequest>>;

constexpr core::StringId StartAction = "interact"_id;
// Sent by the escaped screen (game://ui/escaped.ui.json) when the ending video ends or the player skips it.
constexpr core::StringId EndingDoneAction = "horror.ending_done"_id;

void ReachExit(ReachExitWorld& WorldRef) {
    for (const physics::SensorEnteredMessage& Entered : WorldRef.ReadMessages<physics::SensorEnteredMessage>()) {
        if (WorldRef.TryGet<ExitZoneComponent>(Entered.Sensor) == nullptr) {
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

void EndRound(EndRoundWorld& WorldRef) {
    if (!WorldRef.ReadMessages<PlayerCaughtMessage>().empty()) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Caught));
    } else if (!WorldRef.ReadMessages<PlayerEscapedMessage>().empty()) {
        WorldRef.SendRequest(gameplay::ChangeGameState(HorrorState::Escaped));
    }
}

void StopCharacters(StopWorld& WorldRef) {
    WorldRef.Each<physics::CharacterMoveInputComponent>([](world::EntityId /*Entity*/,
                                                           physics::CharacterMoveInputComponent& Move) {
        Move.MoveInput = core::Vec2{0.0f, 0.0f};
    });
}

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

void ReturnToTitle(ReturnToTitleWorld& WorldRef) {
    const bool EndingDone = std::ranges::any_of(
        WorldRef.ReadMessages<gameplay::UiActionMessage>(),
        [](const gameplay::UiActionMessage& Message) {
            return Message.Action == EndingDoneAction;
        }
    );
    if (EndingDone) {
        WorldRef.SendRequest(gameplay::SceneLoadRequest{.NextState = gameplay::GameStateName(HorrorState::Title)});
    }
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
    Components.RegisterGameState(HorrorState::Title);
    Components.RegisterComponent<ExitZoneComponent>();
    Components.RegisterUiAction(EndingDoneAction.GetText());
}

core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems) {
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.reach_exit", .Stage = world::SystemStage::PostPhysics},
            ReachExit
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Playing,
            {.Name = "horror_sample.end_round", .Stage = world::SystemStage::PostPhysics},
            EndRound
        );
        !Added) {
        return Added;
    }
    if (core::Result<void> Added =
            Systems.AddOnExit(HorrorState::Playing, {.Name = "horror_sample.stop_characters"}, StopCharacters);
        !Added) {
        return Added;
    }
    if (core::Result<void> Added = Systems.AddInState(
            HorrorState::Title,
            {.Name = "horror_sample.start_round", .Stage = world::SystemStage::Input},
            StartRound
        );
        !Added) {
        return Added;
    }
    return Systems.AddInState(
        HorrorState::Escaped,
        {.Name = "horror_sample.return_to_title", .Stage = world::SystemStage::PostPhysics},
        ReturnToTitle
    );
}

}  // namespace plana::games::horror_sample
