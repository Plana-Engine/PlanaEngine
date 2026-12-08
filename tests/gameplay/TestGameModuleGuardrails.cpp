#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "PlayerInputGameModule.h"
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
                    if (World.GetResolvedInputActions().WasActionPressed("inventory")) {
                        SawInventoryKeyPressed = true;
                    }
                    if (World.GetResolvedInputActions().IsActionDown("choice_1")) {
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

    // Inject W + Left Shift (Default move / sprint) + KeyI + Digit1 via AgentDispatcher sim_step.
    // The active "Dialogue" context has no move binding or sprint action, so VrmHeroine gets no move/sprint input.
    agent::AgentDispatcher Dispatcher(Engine);
    const nlohmann::json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim_step"},
        {"params", {{"frames", 2}, {"inputs", {{{"keys", {"KeyW", "LeftShift", "KeyI", "Digit1"}}, {"repeat", 2}}}}}},
    });
    REQUIRE(Response.contains("result"));

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Player.IsValid());
    const auto* Character = Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Character != nullptr);
    CHECK(Character->MoveInput.x == 0.0f);
    CHECK(Character->MoveInput.y == 0.0f);
    CHECK(Character->MoveSpeedMps == physics::CharacterControllerComponent{}.MoveSpeedMps);
    CHECK(Module.SawInventoryKeyPressed);
    CHECK(Module.SawChoice1KeyDown);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "The usual player controls steer only PlayerCharacterControl characters, at its walk, sprint or crouch speed",
    "[gameplay][input]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig(
        "plana-player-character-control",
        PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json"
    );
    Config.GameModule = &test::SharedPlayerInputGameModule();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();

    const world::EntityId Player = World.FindEntityByName("VrmHeroine");
    REQUIRE(Player.IsValid());
    auto* Control = World.TryGet<gameplay::PlayerCharacterControlComponent>(Player);
    REQUIRE(Control != nullptr);
    Control->WalkSpeedMps = 1.0f;
    Control->SprintSpeedMps = 3.0f;
    Control->CrouchSpeedMps = 0.5f;

    // A character without PlayerCharacterControl is steered by other game code: the player's input leaves it alone.
    const world::EntityId Other = World.Spawn("OtherCharacter");
    World.AddOrReplace<world::TransformComponent>(Other).Position = core::WorldPosition64{6.0, 1.0, 6.0};
    World.AddOrReplace<physics::CharacterControllerComponent>(Other).MoveSpeedMps = 2.2f;

    u64 Tick = 0;
    const auto Play = [&](i32 Ticks, core::Vec2 Move, const std::vector<platform::KeyCode>& Keys) {
        for (i32 Index = 0; Index < Ticks; ++Index) {
            platform::InputFrame Frame{};
            Frame.Tick = Tick++;
            Frame.DeltaSec = 1.0f / 60.0f;
            Frame.MoveAxis = Move;
            for (const platform::KeyCode Key : Keys) {
                Frame.SetKeyDown(Key, true);
            }
            Engine.GetPlatform().InjectInput(Frame);
            REQUIRE(Engine.StepFrame());
        }
    };
    const auto CharacterOf = [&World](world::EntityId Entity) -> const physics::CharacterControllerComponent& {
        return *World.TryGet<physics::CharacterControllerComponent>(Entity);
    };

    Play(40, core::Vec2{0.0f, 1.0f}, {});
    CHECK(CharacterOf(Player).MoveInput.y == 1.0f);
    CHECK(CharacterOf(Player).MoveSpeedMps == 1.0f);

    Play(2, core::Vec2{0.0f, 1.0f}, {platform::KeyCode::LeftShift});
    CHECK(CharacterOf(Player).MoveSpeedMps == 3.0f);

    // Crouch: physics switches to the crouching capsule, and from then on the controls ask for the crouch speed.
    Play(10, core::Vec2{0.0f, 0.0f}, {platform::KeyCode::LeftControl});
    CHECK(CharacterOf(Player).Crouch);
    REQUIRE(World.TryGet<physics::CharacterControllerRuntimeComponent>(Player)->UsingCrouchShape);
    CHECK(CharacterOf(Player).MoveSpeedMps == 0.5f);

    CHECK(CharacterOf(Other).MoveInput.y == 0.0f);
    CHECK(CharacterOf(Other).MoveSpeedMps == 2.2f);
    CHECK_FALSE(CharacterOf(Other).Crouch);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
