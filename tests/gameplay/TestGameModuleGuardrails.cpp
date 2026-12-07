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
#include "plana/physics/CharacterComponents.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Game rules belong to game modules: an engine Runtime without one never runs game logic, and a game's own
// input contexts decide what the character reads.

TEST_CASE("Engine without a game module never puts a character into a car", "[gameplay][guardrails]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    // Entering and driving vehicles is game logic: a pure engine Runtime (GameModule = nullptr) loads a scene with a
    // car and a player, registers no vehicle input context, and pressing Interact beside the car does nothing.
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(
        plana::test::MakeHeadlessConfig(
            "plana-pure-engine-guardrail",
            PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json"
        )
    ));
    CHECK(Engine.GetGameModule() == nullptr);
    CHECK_FALSE(Engine.IsSceneGameModuleMismatched());
    CHECK_FALSE(Engine.GetInputActions().HasContext("Vehicle"));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId Coupe = WorldRef.FindEntityByName("TestCoupe");
    REQUIRE(Player.IsValid());
    REQUIRE(Coupe.IsValid());
    WorldRef.TryGet<world::TransformComponent>(Player)->Position =
        WorldRef.TryGet<world::TransformComponent>(Coupe)->Position.Translated(core::Vec3{-2.0f, -0.64f, 0.0f});
    REQUIRE(Engine.StepFrames(20) == 20ULL);

    platform::InputFrame InteractFrame{};
    InteractFrame.SetKeyDown(platform::KeyCode::KeyE, true);
    Engine.GetPlatform().InjectInput(InteractFrame);
    REQUIRE(Engine.StepFrames(20) == 20ULL);

    const auto* Character = WorldRef.TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Character != nullptr);
    CHECK_FALSE(Character->ExternalControlActive);
    const auto* CharacterRun = WorldRef.TryGet<physics::CharacterControllerRuntimeComponent>(Player);
    REQUIRE(CharacterRun != nullptr);
    CHECK(CharacterRun->State == physics::CharacterMovementState::Grounded);
    CHECK(Engine.GetInputActions().GetActiveContext() == "Default");

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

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
            gameplay::GameSystemDescription Description{};
            Description.Name = "custom_input_module.read_actions";
            Description.Stage = gameplay::GameSystemStage::Input;
            using InputOnlyWorld = gameplay::GameWorld<gameplay::Reads<>, gameplay::Writes<>>;
            return Systems.Add<InputOnlyWorld>(
                std::move(Description),
                [this](InputOnlyWorld& World) {
                    if (World.Step().ResolvedInput->WasActionPressed("inventory")) {
                        SawInventoryKeyPressed = true;
                    }
                    if (World.Step().ResolvedInput->IsActionDown("choice_1")) {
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
