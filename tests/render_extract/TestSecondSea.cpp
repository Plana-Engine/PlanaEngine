#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRecordedLog.h"
#include "TestRuntimeConfig.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/Water.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("A second sea is not drawn and is reported once", "[water][render_extract]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-second-sea-test")));
    world::World& World = Engine.GetWorld();
    for (const f64 X : {0.0, 5000.0}) {
        const world::EntityId Sea = World.Spawn(X == 0.0 ? "NearSea" : "FarSea");
        World.AddOrReplace<world::TransformComponent>(Sea, world::TransformComponent{.Position = {X, 0.0, 0.0}});
        World.AddOrReplace<water::SeaComponent>(Sea).Material = core::MaterialPath("engine://materials/checker");
    }
    test::RecordedLog Log(core::LogCategory::Render, core::LogLevel::Error);
    for (i32 Frame = 0; Frame < 5; ++Frame) {
        REQUIRE(Engine.StepFrame());
        CHECK(Engine.BuildWorldRenderScene().Sea.has_value());
    }
    CHECK(Log.Count("Sea '", "one sea") == 1);
}
