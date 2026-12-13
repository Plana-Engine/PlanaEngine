#pragma once

#include <string_view>

#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"

namespace plana::games::horror_sample {

// Horror sample (Stage 3): a dark hotel ground floor walked in first person with a flashlight, where keys open locked
// doors on the way to the loading-dock exit while a chaser walks after the player. Each feature lives in its own file
// with its Register functions (Flow, Players, Keys, Doors, Chaser); this module only lists them and reports the game
// state to agents.
class HorrorSampleModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "horror_sample";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override;
    [[nodiscard]] core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override;
    // The round's state, the chasers, the keys each character carries, every door (open, unlocked, the key it needs)
    // and the keys still lying around.
    [[nodiscard]] core::Json Inspect(const world::World& WorldRef) const override;
};

}  // namespace plana::games::horror_sample
