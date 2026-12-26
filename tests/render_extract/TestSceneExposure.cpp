#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("The camera's exposure scales every light of the scene, the fog's ambient light too", "[render_extract]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(
        test::InTestGame(test::MakeHeadlessConfig("scene-exposure", "game://scenes/volumetric_beams.scene.json"))
    ));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const auto ExtractAt = [&Engine](f32 Ev100) {
        Engine.GetWorld().Each<world::ExposureComponent>([Ev100](world::EntityId, world::ExposureComponent& Exposure) {
            Exposure.Ev100 = Ev100;
        });
        return Engine.BuildWorldRenderScene();
    };
    const render::RenderScene Night = ExtractAt(5.0f);
    const render::RenderScene Day = ExtractAt(14.0f);
    REQUIRE(Day.Volumetrics.AmbientRadianceNits.x > 0.0f);
    REQUIRE_FALSE(Day.LocalLights.empty());
    const f32 Expected = 512.0f;
    CHECK(Night.Environment.SkyIntensity / Day.Environment.SkyIntensity == Catch::Approx(Expected));
    CHECK(Night.LocalLights.front().Intensity / Day.LocalLights.front().Intensity == Catch::Approx(Expected));
    CHECK(Night.Volumetrics.AmbientRadianceNits.x / Day.Volumetrics.AmbientRadianceNits.x == Catch::Approx(Expected));
}
