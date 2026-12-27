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
            {{"Frames", 1}, {"Inputs", core::Json::MakeArray({{{"Pointer", {200.0f, 100.0f}}}})}},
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
            {{"Frames", 1}, {"Inputs", core::Json::MakeArray({core::Json::MakeObject()})}},
            Result,
            ErrorCode,
            Error
        )
    );
    CHECK_FALSE(Game.Seen().Pointer.has_value());
}

