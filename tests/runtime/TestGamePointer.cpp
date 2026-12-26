#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Player.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

// A camera 10 m up that looks straight down, in a window with no renderer.
struct PointerGame {
    test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    world::EntityId Camera;
    core::Vec2 WindowSize{0.0f, 0.0f};

    PointerGame() {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-pointer");
        Config.Window.Width = 800;
        Config.Window.Height = 400;
        REQUIRE(Engine.Initialize(Config));
        WindowSize = core::Vec2{800.0f, 400.0f};
        world::World& World = Engine.GetWorld();
        Camera = World.Spawn("PointerCamera");
        World.AddOrReplace<world::TransformComponent>(
            Camera,
            world::TransformComponent{
                .Position = core::WorldPosition64{100.0, 10.0, -50.0},
                .Rotation = glm::angleAxis(glm::radians(-90.0f), core::Vec3{1.0f, 0.0f, 0.0f}),
            }
        );
        World.AddOrReplace<world::CameraComponent>(Camera).Order = 100;
        auto& Lens = World.AddOrReplace<world::ProjectionComponent>(Camera);
        Lens.Kind = world::ProjectionKind::Orthographic;
        Lens.OrthographicHeightM = 20.0f;
        REQUIRE(Engine.StepFrames(2) == 2);
    }

    const platform::ResolvedInputActions& Step(std::optional<core::Vec2> Pointer) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = Pointer;
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
        return Seen();
    }

    [[nodiscard]] const platform::ResolvedInputActions& Seen() const {
        return Engine.GetWorld().TryGetResource<gameplay::PlayerInputs>()->Slots[0];
    }
};

// Where the pointer's ray meets the ground at y = 0.
[[nodiscard]] core::WorldPosition64 GroundPoint(const platform::PointerState& Pointer) {
    const f64 Distance = -Pointer.RayOrigin.Y / static_cast<f64>(Pointer.RayDirection.y);
    return Pointer.RayOrigin.Translated(core::DVec3{Pointer.RayDirection} * Distance);
}

}  // namespace

TEST_CASE("The game's pointer is a world ray through its pixel, without a renderer", "[runtime][input][pointer]") {
    PointerGame Game;
    // Straight down with the camera's up toward -Z: the view is 40 m wide and 20 m high around (100, -50).
    const platform::PointerState Middle = test::ValueOf(Game.Step(core::Vec2{400.0f, 200.0f}).Pointer);
    CHECK(Middle.Pixels == core::Vec2{400.0f, 200.0f});
    CHECK_FALSE(Middle.OverUi);
    CHECK(GroundPoint(Middle).X == Catch::Approx(100.0));
    CHECK(GroundPoint(Middle).Z == Catch::Approx(-50.0));
    const platform::PointerState Corner = test::ValueOf(Game.Step(core::Vec2{0.0f, 0.0f}).Pointer);
    CHECK(GroundPoint(Corner).X == Catch::Approx(80.0));
    CHECK(GroundPoint(Corner).Z == Catch::Approx(-60.0));

    auto& Lens = Game.Engine.GetWorld().Get<world::ProjectionComponent>(Game.Camera);
    Lens.Kind = world::ProjectionKind::Perspective;
    Lens.FovYDeg = core::Degrees(90.0f);
    REQUIRE(Game.Engine.StepFrame());
    const platform::PointerState Edge = test::ValueOf(Game.Step(core::Vec2{400.0f, 0.0f}).Pointer);
    CHECK(GroundPoint(Edge).X == Catch::Approx(100.0));
    CHECK(GroundPoint(Edge).Z == Catch::Approx(-60.0));
}

TEST_CASE("The game has no pointer outside its view, without a camera, or while a tool looks", "[runtime][pointer]") {
    PointerGame Game;
    const core::Vec2 Inside{10.0f, 10.0f};
    REQUIRE(Game.Step(Inside).Pointer.has_value());
    CHECK_FALSE(Game.Step(std::nullopt).Pointer.has_value());
    CHECK_FALSE(Game.Step(core::Vec2{800.0f, 10.0f}).Pointer.has_value());
    CHECK_FALSE(Game.Step(core::Vec2{10.0f, -1.0f}).Pointer.has_value());

    Game.Engine.SetViewerCameraEnabled(true);
    CHECK_FALSE(Game.Step(Inside).Pointer.has_value());
    Game.Engine.SetViewerCameraEnabled(false);

    Game.Engine.SetGameViewArea(std::nullopt);
    CHECK_FALSE(Game.Step(Inside).Pointer.has_value());
    // The view fills the right half of the window at half its width and full height.
    Game.Engine.SetGameViewArea(runtime::GameViewArea{.Min = {0.5f, 0.0f}, .Size = {0.5f, 1.0f}});
    CHECK_FALSE(Game.Step(core::Vec2{399.0f, 100.0f}).Pointer.has_value());
    const core::Vec2 InView = test::ValueOf(Game.Step(core::Vec2{600.0f, 100.0f}).Pointer).Pixels;
    CHECK(InView == core::Vec2{400.0f, 100.0f});
    CHECK(Game.Engine.GameViewToWindow(InView) == core::Vec2{600.0f, 100.0f});
    Game.Engine.SetGameViewArea(runtime::GameViewArea{});

    Game.Engine.GetWorld().Despawn(Game.Camera);
    REQUIRE(Game.Engine.StepFrame());
    CHECK_FALSE(Game.Step(Inside).Pointer.has_value());
}

TEST_CASE(
    "The pointer knows it is over the UI, and the UI keeps its press, without a renderer",
    "[runtime][ui][pointer]"
) {
    PointerGame Game;
    REQUIRE(Game.Engine.PatchTuning(
        "input_bindings",
        core::Json{{"contexts", {{"Default", {{"actions", {{"fire", {"MouseLeft"}}}}}}}}}
    ));
    const core::Json Screen = test::ParseJsonText(R"({"schema_version": 5, "screen": "hud", "entities": [
        {"name": "map", "components": {
          "Node": {"position_type": "Absolute", "left": "0%", "top": "0%", "width": "50%", "height": "100%"},
          "Button": {"style": "button"}}}]})");
    REQUIRE(Game.Engine.TryGetUi()->LoadScreen("engine://ui/hud.ui.json", Screen));
    REQUIRE(Game.Engine.StepFrame());
    const auto Click = [&Game](core::Vec2 At) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.SetKeyDown(platform::KeyCode::MouseLeft, true);
        Game.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Game.Engine.StepFrame());
        const platform::ResolvedInputActions Seen = Game.Seen();
        Game.Step(At);
        return Seen;
    };
    const platform::ResolvedInputActions OnMap = Click(core::Vec2{100.0f, 200.0f});
    CHECK(test::ValueOf(OnMap.Pointer).OverUi);
    CHECK_FALSE(OnMap.IsActionDown("fire"_id));
    const platform::ResolvedInputActions Beside = Click(core::Vec2{700.0f, 200.0f});
    CHECK_FALSE(test::ValueOf(Beside.Pointer).OverUi);
    CHECK(Beside.IsActionDown("fire"_id));
}

TEST_CASE("sim_step points in the game view, and a replay reads the same ray", "[runtime][agent][replay][pointer]") {
    PointerGame Game;
    agent::EditorCommandRegistry Commands(Game.Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    REQUIRE(
        test::InvokeTool(
            Dispatcher,
            "sim_step",
            {{"frames", 1}, {"inputs", core::Json::MakeArray({{{"pointer", {200.0f, 100.0f}}}})}},
            Result,
            ErrorCode,
            Error
        )
    );
    const platform::PointerState Pointed = test::ValueOf(Game.Seen().Pointer);
    CHECK(Pointed.Pixels == core::Vec2{200.0f, 100.0f});
    CHECK(GroundPoint(Pointed).X == Catch::Approx(90.0));

    REQUIRE(
        test::InvokeTool(
            Dispatcher,
            "sim_step",
            {{"frames", 1}, {"inputs", core::Json::MakeArray({core::Json::MakeObject()})}},
            Result,
            ErrorCode,
            Error
        )
    );
    CHECK_FALSE(Game.Seen().Pointer.has_value());
}

TEST_CASE("A replay gives the game the recorded pointer rays, not the live ones", "[runtime][replay][pointer]") {
    const test::ScopedConsoleSilence Silence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(
        test::InTestGame(test::MakeHeadlessConfig("plana-pointer-replay", "game://scenes/humanoid_showcase.scene.json"))
    ));
    const auto Step = [&Engine](core::Vec2 Pointer) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = Pointer;
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
        return std::as_const(Engine.GetWorld()).TryGetResource<gameplay::PlayerInputs>()->Slots[0].Pointer;
    };
    std::vector<std::optional<platform::PointerState>> Played;
    Played.reserve(8u);
    for (u32 Tick = 0; Tick < 8u; ++Tick) {
        Played.push_back(Step(core::Vec2{100.0f + (static_cast<f32>(Tick) * 7.3f), 50.0f}));
    }
    REQUIRE(Played.back().has_value());
    REQUIRE(Engine.StartReplay(test::ValueOf(Engine.BuildInputRecording()), -1.0));
    for (const std::optional<platform::PointerState>& Expected : Played) {
        CHECK(Step(core::Vec2{5.0f, 5.0f}) == Expected);
    }
}

TEST_CASE("Each player's input is read in the context the game gave that player", "[runtime][input]") {
    PointerGame Game;
    world::World& World = Game.Engine.GetWorld();
    REQUIRE(Game.Engine.PatchTuning(
        "input_bindings",
        core::Json{
            {"contexts",
             {{"Default", {{"actions", {{"jump", {"Space"}}}}}},
              {"Driving", {{"mouse_mode", "Locked"}, {"actions", {{"brake", {"Space"}}}}}}}},
        }
    ));
    const world::EntityId Player = World.Spawn("Driver");
    World.AddOrReplace<gameplay::PlayerComponent>(Player).Slot = 0u;
    const auto PressSpace = [&]() -> const platform::ResolvedInputActions& {
        platform::InputFrame Frame{};
        Frame.SetKeyDown(platform::KeyCode::Space, true);
        Game.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Game.Engine.StepFrame());
        return Game.Seen();
    };
    CHECK(PressSpace().IsActionDown("jump"_id));
    CHECK_FALSE(gameplay::WantsMouseLock(World));

    World.Get<gameplay::PlayerComponent>(Player).InputContext = "Driving"_id;
    CHECK(PressSpace().IsActionDown("brake"_id));
    CHECK_FALSE(Game.Seen().IsActionDown("jump"_id));
    CHECK(gameplay::WantsMouseLock(World));

    World.Get<gameplay::PlayerComponent>(Player).InputContext = "no_such_context"_id;
    CHECK(PressSpace().IsActionDown("jump"_id));
}

TEST_CASE("A context's mouse mode overrules what the camera asks for", "[gameplay][input]") {
    PointerGame Game;
    world::World& World = Game.Engine.GetWorld();
    const world::EntityId Walker = World.Spawn("Walker");
    World.AddOrReplace<world::TransformComponent>(Walker);
    World.AddOrReplace<gameplay::FirstPersonCameraComponent>(Game.Camera).Target = World.MakeRef(Walker);
    REQUIRE(Game.Engine.StepFrame());
    CHECK(gameplay::WantsMouseLock(World));
    REQUIRE(
        Game.Engine.PatchTuning("input_bindings", core::Json{{"contexts", {{"Default", {{"mouse_mode", "Free"}}}}}})
    );
    CHECK_FALSE(gameplay::WantsMouseLock(World));
}

TEST_CASE("UI tied to a place in the world sits there and is clicked without a renderer", "[runtime][ui][anchor]") {
    PointerGame Game;
    const core::Json Screen = test::ParseJsonText(R"({"schema_version": 5, "screen": "tower", "entities": [
        {"name": "slot", "components": {
            "Node": {"position_type": "Absolute", "width": "40px", "height": "40px"},
            "Button": {"style": "button"},
            "UiWorldAnchor": {"position": [105.0, 0.0, -50.0]}}}
    ]})");
    REQUIRE(Game.Engine.TryGetUi()->LoadScreen("engine://ui/tower.ui.json", Screen));
    REQUIRE(Game.Engine.StepFrames(2) == 2u);
    const world::World& Ui = std::as_const(*Game.Engine.TryGetUi()).GetWorld();
    const auto* const Placed = Ui.TryGet<ui::NodeRuntimeComponent>(Ui.FindEntityByName("slot"));
    REQUIRE(Placed != nullptr);
    CHECK(Placed->Shown);
    const core::Vec2 Center = Placed->PositionPixels + (Placed->SizePixels * 0.5f);
    CHECK(Center.x == Catch::Approx(500.0f).margin(0.01f));
    CHECK(Center.y == Catch::Approx(200.0f).margin(0.01f));
    const platform::ResolvedInputActions& Seen = Game.Step(Center);
    CHECK(test::ValueOf(Seen.Pointer).OverUi);
}
