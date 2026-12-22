// PlayerStart debug draw (gameplay.player_start_debug_draw, world::DebugDrawParams::PlayerStarts): where a player's
// character starts and which way it faces.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <limits>

#include "PlayerStartDebugDraw.h"
#include "TestRuntimeConfig.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct LineExtent {
    usize LineCount = 0;
    f64 TopY = std::numeric_limits<f64>::lowest();
    f64 LowestX = std::numeric_limits<f64>::max();
};

LineExtent DrawPlayerStarts(world::World& World) {
    World.GetDebugDraw().Clear();
    gameplay::PlayerStartDebugDrawWorld View(World);
    gameplay::EmitPlayerStartDebugDraw(View);
    LineExtent Extent;
    for (const world::DebugLineCommand& Line : World.GetDebugDraw().GetLines()) {
        ++Extent.LineCount;
        for (const core::WorldPosition64& Point : {Line.Start, Line.End}) {
            Extent.TopY = std::max(Extent.TopY, Point.Y);
            Extent.LowestX = std::min(Extent.LowestX, Point.X);
        }
    }
    return Extent;
}

}  // namespace

TEST_CASE(
    "PlayerStart debug draw shows a character's capsule and facing only while its show flag is on",
    "[gameplay][player]"
) {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-player-start-debug-draw")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Start = World.Spawn("Start");
    World.AddOrReplace<world::TransformComponent>(
        Start,
        world::TransformComponent{
            .Position = core::WorldPosition64{10.0, 2.0, 0.0},
            .Rotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Up),
        }
    );
    World.AddOrReplace<gameplay::PlayerStartComponent>(Start);

    CHECK(DrawPlayerStarts(World).LineCount == 0u);

    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"player_starts", true}}));
    const LineExtent Shown = DrawPlayerStarts(World);
    CHECK(Shown.LineCount > 0u);
    CHECK(Shown.TopY == Catch::Approx(2.0 + 1.8).margin(1e-3));
    CHECK(Shown.LowestX == Catch::Approx(10.0 - (2.0 * 0.35 + 0.3)).margin(1e-3));
}

TEST_CASE(
    "PlayerStart debug draw hides while the view is inside the capsule or right beside it",
    "[gameplay][player]"
) {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-player-start-debug-draw-view")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Start = World.Spawn("Start");
    World.AddOrReplace<world::TransformComponent>(Start);
    World.AddOrReplace<gameplay::PlayerStartComponent>(Start);
    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"player_starts", true}}));

    const auto LinesFrom = [&World](const core::WorldPosition64& View) {
        World.GetDebugDraw().SetViewOrigin(View);
        return DrawPlayerStarts(World).LineCount;
    };
    CHECK(LinesFrom({0.0, 1.6, 0.0}) == 0u);
    CHECK(LinesFrom({0.0, 1.6, 1.0}) == 0u);
    CHECK(LinesFrom({0.0, 1.6, 3.0}) > 0u);
}

TEST_CASE("PlayerStart debug draw shows while the scene waits for Play and hides once it plays", "[gameplay][player]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-player-start-debug-draw-play")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Start = World.Spawn("Start");
    // Out of the view's reach: the lines hide up close.
    World.AddOrReplace<world::TransformComponent>(
        Start,
        world::TransformComponent{.Position = core::WorldPosition64{10.0, 0.0, 0.0}}
    );
    World.AddOrReplace<gameplay::PlayerStartComponent>(Start);
    REQUIRE(Engine.PatchTuning("debug_draw", core::Json{{"player_starts", true}}));

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2);
    CHECK_FALSE(World.TryGetResource<world::FrameTime>()->SceneStarted);
    CHECK(DrawPlayerStarts(World).LineCount > 0u);

    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(1) == 1);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(1) == 1);
    CHECK(World.TryGetResource<world::FrameTime>()->SceneStarted);
    CHECK(DrawPlayerStarts(World).LineCount == 0u);

    Engine.ClearWorldScene("empty");
    REQUIRE(Engine.StepFrames(1) == 1);
    CHECK_FALSE(Engine.GetWorld().TryGetResource<world::FrameTime>()->SceneStarted);
}
