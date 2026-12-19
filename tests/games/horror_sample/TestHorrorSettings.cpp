// Horror Sample settings screen (Settings.h): Escape on the title opens it, its dropdown sets the player's graphics
// quality through the engine, and closing it goes back to the title.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/horror_sample/Settings.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GraphicsSettings.h"
#include "plana/world/World.h"

using namespace plana;
using games::horror_sample::GraphicsQualityOfRow;
using games::horror_sample::GraphicsQualityRow;
using world::GraphicsQuality;

namespace {

[[nodiscard]] GraphicsQuality EngineQuality(const runtime::Runtime& Engine) {
    const auto* Settings = Engine.GetWorld().TryGetResource<world::GraphicsSettingsResource>();
    REQUIRE(Settings != nullptr);
    return Settings->Quality;
}

[[nodiscard]] u32 ShownRow(const runtime::Runtime& Engine) {
    const auto* Shown = Engine.GetWorld().TryGetResource<games::horror_sample::HorrorSettingsResource>();
    REQUIRE(Shown != nullptr);
    return Shown->GraphicsQuality;
}

}  // namespace

TEST_CASE("Horror Sample: the settings dropdown lists the graphics qualities from High down", "[horror_sample]") {
    CHECK(GraphicsQualityRow(GraphicsQuality::High) == 0u);
    CHECK(GraphicsQualityRow(GraphicsQuality::Medium) == 1u);
    CHECK(GraphicsQualityRow(GraphicsQuality::Low) == 2u);
    CHECK(GraphicsQualityOfRow(0.0f) == GraphicsQuality::High);
    CHECK(GraphicsQualityOfRow(1.0f) == GraphicsQuality::Medium);
    CHECK(GraphicsQualityOfRow(2.0f) == GraphicsQuality::Low);
    CHECK_FALSE(GraphicsQualityOfRow(3.0f).has_value());
    CHECK_FALSE(GraphicsQualityOfRow(-1.0f).has_value());
    CHECK_FALSE(GraphicsQualityOfRow(0.5f).has_value());
}

TEST_CASE(
    "Horror Sample: choosing a graphics quality on the title sets the engine's and the next run keeps it",
    "[horror_sample][game_project]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_horror_settings");
    const auto Start = [&](games::horror_sample::HorrorSampleModule& Module) {
        runtime::RuntimeConfig Config =
            test::MakeHeadlessConfig("plana-horror-settings", "game://scenes/horror_sample.scene.json");
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameModule = &Module;
        Config.SaveDirectory = Saves.Path.string();
        return Config;
    };
    {
        games::horror_sample::HorrorSampleModule Module;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Start(Module)));
        test::StepJoinTick(Engine);
        REQUIRE(Engine.StepFrame());
        CHECK(ShownRow(Engine) == 0u);

        Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "horror.graphics_quality"_id, .Input = 2.0f});
        REQUIRE(Engine.StepFrames(2) == 2u);
        CHECK(EngineQuality(Engine) == GraphicsQuality::Low);
        CHECK(ShownRow(Engine) == 2u);
        CHECK(std::filesystem::exists(Saves.Path / "settings.json"));

        Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "horror.graphics_quality"_id, .Input = 7.0f});
        REQUIRE(Engine.StepFrames(2) == 2u);
        CHECK(EngineQuality(Engine) == GraphicsQuality::Low);
        Engine.Shutdown();
    }
    games::horror_sample::HorrorSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Start(Module)));
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrame());
    CHECK(EngineQuality(Engine) == GraphicsQuality::Low);
    CHECK(ShownRow(Engine) == 2u);
    Engine.Shutdown();
}

TEST_CASE(
    "Horror Sample: Escape on the title opens the settings screen, which shows the quality and closes again",
    "[horror_sample][game_project][ui]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Saves("plana_horror_settings_screen");
    games::horror_sample::HorrorSampleModule Module;
    runtime::RuntimeConfig Config =
        test::MakeGpuSceneConfig("plana-horror-settings-screen", "game://scenes/horror_sample.scene.json", 640, 360);
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    Config.SaveDirectory = Saves.Path.string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the Horror Sample settings screen test");
    }
    test::StepJoinTick(Engine);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Engine.TryGetUi() != nullptr);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/title.ui.json"});

    platform::InputFrame Escape{};
    Escape.SetKeyDown(platform::KeyCode::Escape, true);
    Engine.GetPlatform().InjectInput(Escape);
    Engine.GetPlatform().InjectInput(platform::InputFrame{});
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK(
        Engine.TryGetUi()->GetOpenScreens() ==
        std::vector<std::string>{"game://ui/title.ui.json", "game://ui/settings.ui.json"}
    );
    world::World& UiEntities = Engine.TryGetUi()->GetWorld();
    const auto ShownText = [&](const char* Name) {
        const auto* Text = UiEntities.TryGet<ui::TextRuntimeComponent>(UiEntities.FindEntityByName(Name));
        REQUIRE(Text != nullptr);
        return Text->String;
    };
    CHECK(ShownText("settings_heading") == "그래픽 설정");
    CHECK(ShownText("quality_face") == "높음");

    Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "horror.graphics_quality"_id, .Input = 1.0f});
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK(EngineQuality(Engine) == GraphicsQuality::Medium);
    CHECK(ShownText("quality_face") == "중간");

    Engine.GetWorld().SendRequest(gameplay::UiActionRequest{.Action = "horror.close_settings"_id});
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(Engine.TryGetUi()->GetOpenScreens() == std::vector<std::string>{"game://ui/title.ui.json"});
    Engine.Shutdown();
}
