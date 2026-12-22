// The player's graphics quality: the caps it puts on the developer's render tuning, its settings-file section, and
// the runtime keeping it in save://settings.json across runs.

#include <array>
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

TEST_CASE("Render tuning reaches the renderer's quality settings", "[render_extract]") {
    RenderTuningParams Params{};
    Params.TaaReactiveCurrentWeight = 0.5f;
    Params.TextureMaxAnisotropy = 4;
    Params.ReflectionProbeResolution = 256;
    Params.Gi.HistoryWeight = 0.8f;
    Params.Advanced.TaaCurrentWeight = 0.2f;
    Params.Advanced.GiRaysPerProbe = 64;
    Params.ToneCurve.Gt7PaperWhiteNits = 400.0f;
    render::RenderPostProcessSettings Settings{};
    Params.ApplyTo(Settings);
    CHECK(Settings.TaaReactiveCurrentWeight == 0.5f);
    CHECK(Settings.TextureMaxAnisotropy == 4u);
    CHECK(Settings.ReflectionProbeResolution == 256u);
    CHECK(Settings.Gi.HistoryWeight == 0.8f);
    CHECK(Settings.Advanced.TaaCurrentWeight == 0.2f);
    CHECK(Settings.Advanced.GiRaysPerProbe == 64u);
    CHECK(Settings.ToneCurve.Gt7PaperWhiteNits == 400.0f);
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
    CHECK_FALSE(world::GraphicsSettingsFromJson(core::Json{{"quality", "Low"}, {"unknown", true}}));
    CHECK_FALSE(world::GraphicsSettingsFromJson(core::Json("Low")));
}

TEST_CASE(
    "PlayerSettingsFromJson upgrades an old settings schema version and refuses unversioned or newer files",
    "[render_extract]"
) {
    constexpr core::SchemaUpgradeStep WrapFlatQualityV1ToV2 = [](core::Json& Root) -> core::Result<void> {
        const core::Json* const Quality = Root.Find("graphics_quality");
        if (Quality == nullptr) {
            return core::Fail(core::ErrorCode::InvalidData, "graphics_quality: missing");
        }
        Root["graphics"] = core::Json{{"quality", *Quality}};
        (void)Root.Erase("graphics_quality");
        return {};
    };
    constexpr std::array<core::SchemaUpgradeStep, 1> Steps = {WrapFlatQualityV1ToV2};

    const core::Result<world::PlayerSettings> Upgraded =
        world::PlayerSettingsFromJson(core::Json{{"schema_version", 1}, {"graphics_quality", "Low"}}, Steps);
    REQUIRE(Upgraded);
    CHECK(Upgraded->Graphics.Quality == GraphicsQuality::Low);

    const core::Result<world::PlayerSettings> Newer =
        world::PlayerSettingsFromJson(core::Json{{"schema_version", 2}, {"graphics", {{"quality", "Low"}}}});
    REQUIRE_FALSE(Newer);
    CHECK(Newer.error().Code == core::ErrorCode::Unsupported);

    CHECK_FALSE(world::PlayerSettingsFromJson(core::Json{{"graphics", {{"quality", "Low"}}}}));
    CHECK_FALSE(
        world::PlayerSettingsFromJson(
            core::Json{{"schema_version", 1}, {"graphics", {{"quality", "Low"}}}, {"extra", 1}}
        )
    );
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
         {R"({"schema_version": 1, "graphics": {"quality": "Ultra"}})",
          R"({"schema_version": 1})",
          R"({"schema_version": 2, "graphics": {"quality": "Low"}})",
          R"({"graphics": {"quality": "Low"}})",
          "not json"}) {
        INFO(Broken);
        std::ofstream(SettingsFile) << Broken;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK(QualityOf(Engine) == GraphicsQuality::High);
    }
}

TEST_CASE("Rewinding keeps the graphics quality the player chose last", "[render_extract][runtime][rewind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_graphics_settings_rewind");
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-graphics-rewind", "engine://scenes/default_sandbox.scene.json");
    Config.SaveDirectory = Saves.Path.string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const auto Choose = [&Engine](const char* Quality) {
        REQUIRE(Engine.SendRequestJson("GraphicsSettingsRequest", {{"quality", Quality}}));
    };
    const f64 TickSec = Config.GetFixedTimestepSec();
    REQUIRE(Engine.StepFrames(140) == 140u);
    Choose("Low");
    REQUIRE(Engine.StepFrames(10) == 10u);
    Choose("Medium");
    REQUIRE(Engine.StepFrames(10) == 10u);

    for (const u32 Tick : {145u, 130u, 60u}) {
        INFO("rewind to tick " << Tick);
        REQUIRE(Engine.RewindTo(Tick * TickSec));
        for (u32 Frame = 0; Frame < 100 && Engine.GetRewindTimeline().Seeking; ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        REQUIRE_FALSE(Engine.GetRewindTimeline().Seeking);
        CHECK(QualityOf(Engine) == GraphicsQuality::Medium);
        CHECK(ReadJsonFile(Saves.Path / "settings.json")["graphics"]["quality"] == "Medium");
    }
}
