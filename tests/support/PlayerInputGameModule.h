#pragma once

#include <string>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"

namespace plana::test {

// A game module with only the usual player controls (gameplay::ApplyPlayerCharacterInput), for tests that play an
// engine scene (humanoid_showcase) with input frames: without a game, nothing writes a character's inputs. Like a game,
// it gives the joining player a character: the scene's first one with PlayerCharacterControl, placed in the scene.
class PlayerInputGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "player_input_test";
    }

    [[nodiscard]] core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        if (core::Result<void> Added = Systems.AddOnPlayerJoined<TakeCharacterWorld>(
                {.Name = "player_input_test.take_scene_character"},
                TakeSceneCharacter
            );
            !Added) {
            return Added;
        }
        return Systems.Add<gameplay::PlayerCharacterInputWorld>(
            world::SystemPlacement{
                .Name = "player_input_test.player_character_input",
                .Stage = world::SystemStage::Input,
                .After = {"player_input_test.take_scene_character"},
            },
            gameplay::ApplyPlayerCharacterInput
        );
    }

private:
    using TakeCharacterWorld = gameplay::
        GameWorld<world::Reads<gameplay::PlayerCharacterControlComponent>, world::Writes<gameplay::PlayerComponent>>;

    static void TakeSceneCharacter(TakeCharacterWorld& World, gameplay::PlayerComponent& Player) {
        World.Each<gameplay::PlayerCharacterControlComponent>(
            [&](world::EntityId Character, const gameplay::PlayerCharacterControlComponent& /*Control*/) {
                if (!World.Resolve(Player.Controlled).IsValid()) {
                    Player.Controlled = World.MakeRef(Character);
                }
            }
        );
    }
};

// One shared instance (the module keeps no state), so a RuntimeConfig can point at it from any helper.
[[nodiscard]] inline PlayerInputGameModule& SharedPlayerInputGameModule() {
    static PlayerInputGameModule Module;
    return Module;
}

}  // namespace plana::test
