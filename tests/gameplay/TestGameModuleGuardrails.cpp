#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Game rules belong to game modules: an engine Runtime without one never runs game logic, and a game's own
// input contexts decide what the character reads.

TEST_CASE(
    "A game input context without move keys stops the character, raw KeyCode AgentDispatcher injection, and VFS "
    "ListFiles",
    "[gameplay][platform][guardrails]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    class CustomInputGameModule final : public gameplay::IGameModule {
    public:
        bool SawInventoryKeyPressed = false;
        bool SawChoice1KeyDown = false;

        [[nodiscard]] std::string_view GetName() const noexcept override {
            return "custom_input_module";
        }

        bool OnInitialize(gameplay::GameModuleContext& Context) override {
            platform::InputContextBindings Bindings{};
            Bindings.Actions["inventory"] = {platform::KeyCode::KeyI};
            Bindings.Actions["choice_1"] = {platform::KeyCode::Digit1};
            Context.InputContexts.RegisterContext("Dialogue", std::move(Bindings));
            return true;
        }

        void OnSceneLoaded(gameplay::GameModuleContext& Context) override {
            Context.InputContexts.SetActiveContext("Dialogue");
        }

        bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override {
            // The usual player controls: they must see no move or sprint while "Dialogue" is active.
            if (!Systems.Add<gameplay::PlayerCharacterInputWorld>(
                    gameplay::GameSystemDescription{
                        .Name = "custom_input_module.player_character_input",
                        .Stage = gameplay::GameSystemStage::Input,
                    },
                    gameplay::ApplyPlayerCharacterInput,
                    OutError
                )) {
                return false;
            }
            gameplay::GameSystemDescription Description{};
            Description.Name = "custom_input_module.read_actions";
            Description.Stage = gameplay::GameSystemStage::Input;
            using InputOnlyWorld = gameplay::GameWorld<gameplay::Reads<>, gameplay::Writes<>>;
            return Systems.Add<InputOnlyWorld>(
                std::move(Description),
                [this](InputOnlyWorld& World) {
                    if (World.Input().WasActionPressed("inventory")) {
                        SawInventoryKeyPressed = true;
                    }
                    if (World.Input().IsActionDown("choice_1")) {
                        SawChoice1KeyDown = true;
                    }
                },
                OutError
            );
        }
    };

    CustomInputGameModule Module;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-custom-input-context";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    // Verify VFS dynamic scene enumeration discovers all .scene.json files in sorted order.
    const std::vector<std::string> Scenes = Engine.GetVfs().ListFiles("engine://scenes", ".scene.json");
    CHECK(Scenes.size() >= 4u);
    CHECK(std::ranges::is_sorted(Scenes));
    CHECK(std::ranges::find(Scenes, "engine://scenes/default_sandbox.scene.json") != Scenes.end());
    CHECK(std::ranges::find(Scenes, "engine://scenes/lookdev_day.scene.json") != Scenes.end());

    // Inject W + Left Shift (Default move / sprint) + KeyI + Digit1 via AgentDispatcher sim.step.
    // The active "Dialogue" context has no move binding or sprint action, so VrmHeroine gets no move/sprint input.
    agent::AgentDispatcher Dispatcher(Engine);
    const nlohmann::json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim.step"},
        {"params", {{"frames", 2}, {"inputs", {{{"keys", {"KeyW", "LeftShift", "KeyI", "Digit1"}}, {"repeat", 2}}}}}},
    });
    REQUIRE(Response.contains("result"));

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Player.IsValid());
    const auto* Character = Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Character != nullptr);
    CHECK(Character->MoveInput.x == 0.0f);
    CHECK(Character->MoveInput.y == 0.0f);
    CHECK_FALSE(Character->SprintHeld);
    CHECK(Module.SawInventoryKeyPressed);
    CHECK(Module.SawChoice1KeyDown);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
