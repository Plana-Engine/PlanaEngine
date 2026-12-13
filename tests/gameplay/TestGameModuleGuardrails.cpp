#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "PlayerInputGameModule.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using plana::operator""_id;

// Game rules belong to game modules: an engine Runtime without one never runs game logic, and a game's own
// input contexts decide what the character reads.

namespace {

// The actions of the "Dialogue" context the custom input game saw, for the test to read back.
struct DialogueActionsSeenResource {
    static constexpr std::string_view ResourceName = "DialogueActionsSeen";
    bool SawInventoryKeyPressed = false;
    bool SawChoice1KeyDown = false;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<DialogueActionsSeenResource>(
                "DialogueActionsSeen",
                "Test game resource: the dialogue actions a game system saw."
            )
                .Field("SawInventoryKeyPressed", &DialogueActionsSeenResource::SawInventoryKeyPressed)
                .Field("SawChoice1KeyDown", &DialogueActionsSeenResource::SawChoice1KeyDown)
                .Build();
        return Descriptor;
    }
};

using DialogueActionsWorld = plana::gameplay::GameWorld<
    plana::world::Reads<plana::gameplay::PlayerInputs, plana::gameplay::PlayerComponent>,
    plana::world::Writes<DialogueActionsSeenResource>>;

void ReadDialogueActions(DialogueActionsWorld& World) {
    DialogueActionsSeenResource& Seen = World.GetResource<DialogueActionsSeenResource>();
    World.Each<plana::gameplay::PlayerComponent>([&](plana::world::EntityId,
                                                     const plana::gameplay::PlayerComponent& Player) {
        const plana::platform::ResolvedInputActions& Input =
            World.GetResource<plana::gameplay::PlayerInputs>().ForPlayer(Player);
        Seen.SawInventoryKeyPressed = Seen.SawInventoryKeyPressed || Input.WasActionPressed("inventory"_id);
        Seen.SawChoice1KeyDown = Seen.SawChoice1KeyDown || Input.IsActionDown("choice_1"_id);
    });
}

}  // namespace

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
        [[nodiscard]] std::string_view GetName() const noexcept override {
            return "custom_input_module";
        }

        void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
            Components.RegisterGameResource<DialogueActionsSeenResource>();
        }

        core::Result<void> OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
            // The usual player controls: they must see no move or sprint while "Dialogue" is active.
            if (core::Result<void> Added = Systems.Add<gameplay::PlayerCharacterInputWorld>(
                    world::SystemPlacement{
                        .Name = "custom_input_module.player_character_input",
                        .Stage = world::SystemStage::Input,
                    },
                    gameplay::ApplyPlayerCharacterInput
                );
                !Added) {
                return Added;
            }
            world::SystemPlacement Description{};
            Description.Name = "custom_input_module.read_actions";
            Description.Stage = world::SystemStage::Input;
            return Systems.Add<DialogueActionsWorld>(std::move(Description), ReadDialogueActions);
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
    // A game's input contexts are data: the "Dialogue" context and its choice as the active one, as a game's
    // input_bindings.json would hold them. "contexts" is written whole, so the patch keeps the engine's contexts.
    core::Json Contexts = Engine.GetWorld().TuningToJson("input_bindings")["contexts"];
    Contexts["Dialogue"] = core::Json{{"actions", {{"inventory", {"KeyI"}}, {"choice_1", {"Digit1"}}}}};
    const core::Json DialoguePatch{{"active_context", "Dialogue"}, {"contexts", std::move(Contexts)}};
    REQUIRE(Engine.PatchTuning("input_bindings", DialoguePatch));

    // Verify VFS dynamic scene enumeration discovers all .scene.json files in sorted order.
    const std::vector<std::string> Scenes = Engine.GetVfs().ListFiles("engine://scenes", ".scene.json");
    CHECK(Scenes.size() >= 4u);
    CHECK(std::ranges::is_sorted(Scenes));
    CHECK(std::ranges::find(Scenes, "engine://scenes/default_sandbox.scene.json") != Scenes.end());
    CHECK(std::ranges::find(Scenes, "engine://scenes/lookdev_day.scene.json") != Scenes.end());

    // Inject W + Left Shift (Default move / sprint) + KeyI + Digit1 via AgentDispatcher sim_step.
    // The active "Dialogue" context has no move binding or sprint action, so VrmHeroine gets no move/sprint input.
    agent::AgentDispatcher Dispatcher(Engine);
    const core::Json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim_step"},
        {"params", {{"frames", 2}, {"inputs", {{{"keys", {"KeyW", "LeftShift", "KeyI", "Digit1"}}, {"repeat", 2}}}}}},
    });
    REQUIRE(Response.Contains("result"));

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Player.IsValid());
    const auto* MoveIntent = Engine.GetWorld().TryGet<physics::CharacterMoveInputComponent>(Player);
    REQUIRE(MoveIntent != nullptr);
    CHECK(MoveIntent->MoveInput.x == 0.0f);
    CHECK(MoveIntent->MoveInput.y == 0.0f);
    CHECK(MoveIntent->MoveSpeedMps == physics::CharacterMoveInputComponent{}.MoveSpeedMps);
    const auto* Seen = std::as_const(Engine.GetWorld()).TryGetResource<DialogueActionsSeenResource>();
    REQUIRE(Seen != nullptr);
    CHECK(Seen->SawInventoryKeyPressed);
    CHECK(Seen->SawChoice1KeyDown);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "The usual player controls steer only the character a player controls, at its walk, sprint or crouch speed",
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
    auto* Control = World.TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Control != nullptr);
    Control->WalkSpeedMps = 1.0f;
    Control->SprintSpeedMps = 3.0f;
    Control->CrouchSpeedMps = 0.5f;

    // A character no player controls is steered by other game code: the player's input leaves it alone.
    const world::EntityId Other = World.Spawn("OtherCharacter");
    World.AddOrReplace<world::TransformComponent>(Other).Position = core::WorldPosition64{6.0, 1.0, 6.0};
    World.AddOrReplace<physics::CharacterControllerComponent>(Other);
    World.AddOrReplace<physics::CharacterMoveInputComponent>(Other).MoveSpeedMps = 2.2f;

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
    const auto CharacterOf = [&World](world::EntityId Entity) -> const physics::CharacterMoveInputComponent& {
        return *World.TryGet<physics::CharacterMoveInputComponent>(Entity);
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

TEST_CASE(
    "Each player steers only the character it controls with its own slot's input, and a rig turns by its player's look",
    "[gameplay][input]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-two-players", PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json");
    Config.GameModule = &test::SharedPlayerInputGameModule();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();

    // Character A is the scene's VrmHeroine, steered by PlayerSlot0 (which joined when the scene loaded). Character B
    // gets a slot 1 player; a third player steers nothing, and character C has no player.
    const world::EntityId CharacterA = World.FindEntityByName("VrmHeroine");
    REQUIRE(CharacterA.IsValid());
    auto* const PlayerA = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(PlayerA != nullptr);
    PlayerA->Controlled = World.MakeRef(CharacterA);
    const auto SpawnCharacter = [&World](std::string_view Name, f64 X) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity).Position = core::WorldPosition64{X, 1.0, 6.0};
        World.AddOrReplace<physics::CharacterControllerComponent>(Entity);
        World.AddOrReplace<physics::CharacterMoveInputComponent>(Entity);
        return Entity;
    };
    const world::EntityId CharacterB = SpawnCharacter("CharacterB", 6.0);
    const world::EntityId CharacterC = SpawnCharacter("CharacterC", -6.0);
    const world::EntityId PlayerB = World.Spawn("PlayerSlot1");
    World.AddOrReplace<gameplay::PlayerComponent>(PlayerB) = {.Slot = 1u, .Controlled = World.MakeRef(CharacterB)};
    World.AddOrReplace<gameplay::PlayerComponent>(World.Spawn("PlayerSlot2")).Slot = 2u;
    const auto SpawnRig = [&World](std::string_view Name, world::EntityId Target) {
        const world::EntityId Camera = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera).Target = World.MakeRef(Target);
        return Camera;
    };
    const world::EntityId RigA = SpawnRig("RigA", CharacterA);
    const world::EntityId RigB = SpawnRig("RigB", CharacterB);

    const auto CharacterOf = [&World](world::EntityId Entity) -> const physics::CharacterMoveInputComponent& {
        return *World.TryGet<physics::CharacterMoveInputComponent>(Entity);
    };
    const auto YawOf = [&World](world::EntityId Rig) {
        return World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Rig)->OrbitYawDeg.Value;
    };
    const auto StepWithLocalMove = [&](core::Vec2 Move) {
        platform::InputFrame Frame{};
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.MoveAxis = Move;
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
    };

    StepWithLocalMove(core::Vec2{0.0f, 0.0f});
    const f32 YawA = YawOf(RigA);
    const f32 YawB = YawOf(RigB);

    // Slot 1's input moves B only and turns only B's rig, for one tick.
    platform::ResolvedInputActions SlotOneInput{};
    SlotOneInput.MoveVector = core::Vec2{1.0f, 0.0f};
    SlotOneInput.LookDelta = core::Vec2{5.0f, 0.0f};
    REQUIRE(Engine.SubmitPlayerInput(1u, SlotOneInput));
    StepWithLocalMove(core::Vec2{0.0f, 0.0f});
    CHECK(CharacterOf(CharacterA).MoveInput.x == 0.0f);
    CHECK(CharacterOf(CharacterB).MoveInput.x == 1.0f);
    CHECK(CharacterOf(CharacterC).MoveInput.x == 0.0f);
    CHECK(YawOf(RigA) == YawA);
    CHECK(YawOf(RigB) != YawB);

    // This machine's input (slot 0) moves A only, and slot 1 got nothing for this tick.
    StepWithLocalMove(core::Vec2{0.0f, 1.0f});
    CHECK(CharacterOf(CharacterA).MoveInput.y == 1.0f);
    CHECK(CharacterOf(CharacterB).MoveInput.x == 0.0f);
    CHECK(CharacterOf(CharacterB).MoveInput.y == 0.0f);
    CHECK(CharacterOf(CharacterC).MoveInput.y == 0.0f);

    // Slot 0 is this machine's own input, and there are only MaxPlayerSlots slots.
    CHECK_FALSE(Engine.SubmitPlayerInput(0u, SlotOneInput));
    CHECK_FALSE(Engine.SubmitPlayerInput(gameplay::MaxPlayerSlots, SlotOneInput));

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

using PlayerOnlyWorld = plana::gameplay::GameWorld<
    plana::world::Reads<plana::gameplay::PlayerInputs, plana::gameplay::PlayerComponent>,
    plana::world::Writes<>>;
// A game view is the engine's view; one that takes requests is not a game view (the registrar refuses it).
static_assert(plana::gameplay::IsGameWorld<PlayerOnlyWorld>);
static_assert(!plana::gameplay::IsGameWorld<plana::world::SystemWorld<
                  plana::world::Reads<>,
                  plana::world::Writes<>,
                  plana::world::Sends<>,
                  plana::world::Takes<plana::physics::CharacterJumpRequest>>>);

void ReadNothing(PlayerOnlyWorld& /*World*/) {}

}  // namespace

TEST_CASE("Game systems run only in fixed-tick stages and read input per player", "[gameplay][guardrails]") {
    using namespace plana;
    world::SystemScheduler Scheduler;
    gameplay::GameSystemRegistrar Registrar(Scheduler, "stage_game.");
    const core::Result<void> PerFrame = Registrar.Add<PlayerOnlyWorld>(
        {.Name = "stage_game.draw", .Stage = world::SystemStage::FrameUpdate},
        ReadNothing
    );
    REQUIRE_FALSE(PerFrame);
    CHECK(PerFrame.error().Code == core::ErrorCode::InvalidData);
    CHECK(PerFrame.error().Message.find("per-frame stage") != std::string::npos);
    const core::Result<void> NoRun =
        Registrar.Add<PlayerOnlyWorld>({.Name = "stage_game.empty", .Stage = world::SystemStage::Animation}, nullptr);
    REQUIRE_FALSE(NoRun);
    CHECK(NoRun.error().Message == "game system 'stage_game.empty' has no Run function");
    CHECK(
        Registrar.Add<PlayerOnlyWorld>({.Name = "stage_game.tick", .Stage = world::SystemStage::Animation}, ReadNothing)
    );
    // The scheduler refuses a second system with the same name.
    const core::Result<void> Twice = Registrar.Add<PlayerOnlyWorld>(
        {.Name = "stage_game.tick", .Stage = world::SystemStage::Animation},
        ReadNothing
    );
    REQUIRE_FALSE(Twice);
    CHECK(Twice.error().Message == "system 'stage_game.tick' is already registered");

    gameplay::PlayerInputs Inputs{};
    Inputs.Slots[2].ActiveContext = "Driving"_id;
    CHECK(Inputs.ForPlayer(gameplay::PlayerComponent{.Slot = 2}).ActiveContext == "Driving"_id);
}
