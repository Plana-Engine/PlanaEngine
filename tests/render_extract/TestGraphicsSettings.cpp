// The player's graphics quality: the caps it puts on the developer's render tuning, its settings-file section, and
// the runtime keeping it in save://settings.json across runs.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/render_extract/GraphicsSettings.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;
using render_extract::RenderTuningParams;
using world::GraphicsQuality;

namespace {

[[nodiscard]] core::Json ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
    return core::Json::Parse(Text).value_or(core::Json());
}

[[nodiscard]] GraphicsQuality QualityOf(runtime::Runtime& Engine) {
    const auto* Settings = std::as_const(Engine.GetWorld()).TryGetResource<world::GraphicsSettingsResource>();
    REQUIRE(Settings != nullptr);
    return Settings->Quality;
}

}  // namespace

TEST_CASE(
    "Graphics quality High keeps the developer's render tuning; Medium and Low cap the costly values",
    "[render_extract]"
) {
    RenderTuningParams Developer{};
    Developer.SunShadowMapResolution = 4096;
    Developer.LocalShadowMaxLights = 8;
    Developer.LocalShadowAtlasResolution = 4096;
    Developer.MeshLodDistanceScale = 1.0f;
    Developer.ScreenReflection.Quality = render::ScreenReflectionQuality::High;
    Developer.Gi.ProbesPerFrame = 2048;

    const RenderTuningParams High = render_extract::WithGraphicsQuality(Developer, GraphicsQuality::High);
    CHECK(High.SunShadowMapResolution == 4096);
    CHECK(High.LocalShadowMaxLights == 8);
    CHECK(High.LocalShadowAtlasResolution == 4096);
    CHECK(High.MeshLodDistanceScale == 1.0f);
    CHECK(High.ScreenReflection.Quality == render::ScreenReflectionQuality::High);
    CHECK(High.Gi.ProbesPerFrame == 2048);

    const RenderTuningParams Medium = render_extract::WithGraphicsQuality(Developer, GraphicsQuality::Medium);
    CHECK(Medium.SunShadowMapResolution == 2048);
    CHECK(Medium.LocalShadowMaxLights == 4);
    CHECK(Medium.LocalShadowAtlasResolution == 2048);
    CHECK(Medium.MeshLodDistanceScale == 0.75f);
    CHECK(Medium.ScreenReflection.Quality == render::ScreenReflectionQuality::Low);
    CHECK(Medium.Gi.ProbesPerFrame == 1024);

    const RenderTuningParams Low = render_extract::WithGraphicsQuality(Developer, GraphicsQuality::Low);
    CHECK(Low.SunShadowMapResolution == 1024);
    CHECK(Low.LocalShadowMaxLights == 2);
    CHECK(Low.LocalShadowAtlasResolution == 1024);
    CHECK(Low.MeshLodDistanceScale == 0.5f);
    CHECK(Low.ScreenReflection.Quality == render::ScreenReflectionQuality::Off);
    CHECK(Low.Gi.ProbesPerFrame == 512);
    CHECK(Low.ToneMapper == Developer.ToneMapper);

    RenderTuningParams Modest{};
    Modest.SunShadowMapResolution = 512;
    Modest.LocalShadowMaxLights = 1;
    Modest.LocalShadowAtlasResolution = 512;
    Modest.MeshLodDistanceScale = 0.25f;
    Modest.Gi.ProbesPerFrame = 128;
    const RenderTuningParams ModestLow = render_extract::WithGraphicsQuality(Modest, GraphicsQuality::Low);
    CHECK(ModestLow.SunShadowMapResolution == 512);
    CHECK(ModestLow.LocalShadowMaxLights == 1);
    CHECK(ModestLow.LocalShadowAtlasResolution == 512);
    CHECK(ModestLow.MeshLodDistanceScale == 0.25f);
    CHECK(ModestLow.Gi.ProbesPerFrame == 128);
}

TEST_CASE(
    "The graphics section of the settings file reads back what it wrote and refuses an unknown quality",
    "[render_extract]"
) {
    const core::Json Written = world::GraphicsSettingsToJson({.Quality = GraphicsQuality::Medium});
    CHECK(Written == core::Json{{"quality", "Medium"}});
    const core::Result<world::GraphicsSettingsResource> Read = world::GraphicsSettingsFromJson(Written);
    REQUIRE(Read);
    CHECK(Read->Quality == GraphicsQuality::Medium);

    const core::Result<world::GraphicsSettingsResource> Empty =
        world::GraphicsSettingsFromJson(core::Json::MakeObject());
    REQUIRE(Empty);
    CHECK(Empty->Quality == GraphicsQuality::High);

    CHECK_FALSE(world::GraphicsSettingsFromJson(core::Json{{"quality", "Ultra"}}));
    CHECK_FALSE(world::GraphicsSettingsFromJson(core::Json{{"quality", 1}}));
    CHECK_FALSE(world::GraphicsSettingsFromJson(core::Json("Low")));
}

TEST_CASE("GraphicsSettingsRequest changes the quality and the next run starts with it", "[render_extract][runtime]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_graphics_settings");
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-graphics-settings", "engine://scenes/default_sandbox.scene.json");
    Config.SaveDirectory = Saves.Path.string();
    const std::filesystem::path SettingsFile = Saves.Path / "settings.json";
    {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK(QualityOf(Engine) == GraphicsQuality::High);
        REQUIRE(Engine.StepFrame());
        CHECK_FALSE(std::filesystem::exists(SettingsFile));

        Engine.GetWorld().SendRequest(world::GraphicsSettingsRequest{.Quality = GraphicsQuality::Medium});
        Engine.GetWorld().SendRequest(world::GraphicsSettingsRequest{.Quality = GraphicsQuality::Low});
        REQUIRE(Engine.StepFrame());
        CHECK(QualityOf(Engine) == GraphicsQuality::Low);
        CHECK(ReadJsonFile(SettingsFile) == core::Json{{"schema_version", 1}, {"graphics", {{"quality", "Low"}}}});
    }
    {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK(QualityOf(Engine) == GraphicsQuality::Low);
    }
    for (const char* Broken :
         {R"({"schema_version": 1, "graphics": {"quality": "Ultra"}})", R"({"schema_version": 1})", "not json"}) {
        INFO(Broken);
        std::ofstream(SettingsFile) << Broken;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK(QualityOf(Engine) == GraphicsQuality::High);
    }
}
