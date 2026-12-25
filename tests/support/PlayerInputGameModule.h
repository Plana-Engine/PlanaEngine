#pragma once

#include <string>
#include <string_view>

#include "TestPaths.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/runtime/Runtime.h"

namespace plana::test {

class PlayerInputGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "player_input_test";
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.AddOnPlayerJoined({.Name = "player_input_test.take_scene_character"}, TakeSceneCharacter);
        Systems.Add(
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
        GameWorld<world::Reads<physics::CharacterMoveInputComponent>, world::Writes<gameplay::PlayerComponent>>;

    static void TakeSceneCharacter(TakeCharacterWorld& World, gameplay::PlayerComponent& Player) {
        if (World.Resolve(Player.Controlled).IsValid()) {
            return;
        }
        if (const world::EntityId Character = World.Find<physics::CharacterMoveInputComponent>(); Character.IsValid()) {
            Player.Controlled = World.MakeRef(Character);
        }
    }
};

[[nodiscard]] inline core::Result<void> StartPlayerInputGame(runtime::Runtime& Engine, runtime::RuntimeConfig Config) {
    static PlayerInputGameModule Module;
    Config.GameContentRootDirectory = GetTestGameContentDirectory().string();
    return Engine.Initialize(Config, &Module);
}

}  // namespace plana::test
