#pragma once

#include <string>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/PlayerCharacterInput.h"

namespace plana::test {

// A game module with only the usual player controls (gameplay::ApplyPlayerCharacterInput), for tests that play an
// engine scene (humanoid_showcase) with input frames: without a game, nothing writes a character's inputs.
class PlayerInputGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "player_input_test";
    }

    [[nodiscard]] bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override {
        return Systems.Add<gameplay::PlayerCharacterInputWorld>(
            gameplay::GameSystemDescription{
                .Name = "player_input_test.player_character_input",
                .Stage = gameplay::GameSystemStage::Input,
            },
            gameplay::ApplyPlayerCharacterInput,
            OutError
        );
    }
};

// One shared instance (the module keeps no state), so a RuntimeConfig can point at it from any helper.
[[nodiscard]] inline PlayerInputGameModule& SharedPlayerInputGameModule() {
    static PlayerInputGameModule Module;
    return Module;
}

}  // namespace plana::test
