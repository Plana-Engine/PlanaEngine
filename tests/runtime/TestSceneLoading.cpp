#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <string>
#include <string_view>
#include <thread>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/Result.h"
#include "plana/gameplay/SceneLoading.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/render/GpuAssetCache.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* SandboxScene = "engine://scenes/default_sandbox.scene.json";
constexpr const char* LookdevScene = "engine://scenes/lookdev_day.scene.json";
constexpr const char* LoadingScreen = "engine://ui/loading.ui.json";
// Far more than a busy build machine needs to read a scene.
constexpr std::chrono::minutes LoadingTimeLimit{2};

runtime::RuntimeConfig InRealTime(runtime::RuntimeConfig Config) {
    Config.DeterministicClock = false;
    return Config;
}

core::Json InspectLoading(const runtime::Runtime& Engine) {
    return *test::ValueOf(Engine.InspectEngineState("runtime")).Find("scene_loading");
}

std::string StageOf(const runtime::Runtime& Engine) {
    return *InspectLoading(Engine).Find("stage")->AsString();
}

// Gives up at the time limit; the caller checks what it waited for.
template <typename Condition>
void StepWhile(runtime::Runtime& Engine, const Condition& IsWaiting) {
    const auto Deadline = std::chrono::steady_clock::now() + LoadingTimeLimit;
    while (IsWaiting() && std::chrono::steady_clock::now() < Deadline) {
        REQUIRE(Engine.StepFrame());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void StepUntilShown(runtime::Runtime& Engine) {
    StepWhile(Engine, [&] {
        return StageOf(Engine) != "Shown";
    });
    REQUIRE(StageOf(Engine) == "Shown");
}

void StepTicks(runtime::Runtime& Engine, u64 Ticks) {
    const u64 End = Engine.GetStats().SimTicksExecuted + Ticks;
    StepWhile(Engine, [&] {
        return Engine.GetStats().SimTicksExecuted < End;
    });
    REQUIRE(Engine.GetStats().SimTicksExecuted >= End);
}

usize CountReady(const runtime::Runtime& Engine) {
    return Engine.GetWorld().ReadMessages<gameplay::SceneReadyMessage>().size();
}

void ShowLoadingScreenAtOnce(runtime::Runtime& Engine, f32 MinShownSec) {
    REQUIRE(Engine.PatchTuning("loading_screen", {{"show_after_sec", 0.0}, {"min_shown_sec", MinShownSec}}));
}

}  // namespace

TEST_CASE("No tick runs until everything a scene names has loaded", "[runtime][scene][loading]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(InRealTime(test::MakeHeadlessConfig("plana-scene-loading", LookdevScene))));
    asset::AssetManager& Assets = Engine.GetAssetManager();

    i32 Frames = 0;
    StepWhile(Engine, [&] {
        const bool Waiting = StageOf(Engine) == "AwaitsFirstTick";
        CHECK(Engine.GetStats().SimTicksExecuted == (Waiting ? 0u : 1u));
        Frames += Waiting ? 1 : 0;
        return Waiting;
    });
    CHECK(Frames > 1);
    CHECK(Engine.GetStats().SimTicksExecuted == 1u);
    const core::Json Loading = InspectLoading(Engine);
    // The character is named as a whole model, which stands for its meshes, their materials and textures.
    CHECK(test::ValueOf(Loading.Find("assets")->AsU64()) > 20u);
    CHECK(Loading.Find("loaded_assets")->AsU64() == Loading.Find("assets")->AsU64());

    StepUntilShown(Engine);
    CHECK(Engine.GetStats().SimTicksExecuted == 1u);
    CHECK(Assets.GetPendingAsyncCount() == 0u);
    // Named by a material, which a mesh names, which the scene names.
    CHECK(test::ValueOf(Assets.Inspect().Find("alive_textures")->AsU64()) > 0u);

    StepTicks(Engine, 2);
    REQUIRE(Engine.LoadScene(SandboxScene));
    const u64 Before = Engine.GetStats().SimTicksExecuted;
    StepUntilShown(Engine);
    CHECK(Engine.GetStats().SimTicksExecuted == Before + 1u);
}

TEST_CASE("A paused scene and one that counts time in ticks are not held", "[runtime][scene][loading]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    SECTION("paused") {
        REQUIRE(Engine.Initialize(InRealTime(test::MakeHeadlessConfig("plana-loading-paused", LookdevScene))));
        Engine.SetSimulationPaused(true);
        StepWhile(Engine, [&] {
            return Engine.GetStats().SimTicksExecuted == 0u;
        });
        CHECK(StageOf(Engine) == "Shown");
        CHECK(InspectLoading(Engine).Find("assets")->AsU64() == 0u);
    }
    SECTION("counting ticks") {
        REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-loading-ticks", LookdevScene)));
        REQUIRE(Engine.StepFrame());
        CHECK(Engine.GetStats().SimTicksExecuted == 1u);
        CHECK(StageOf(Engine) == "Shown");
    }
}

TEST_CASE("An asset that is missing does not hold the scene", "[runtime][scene][loading]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(InRealTime(test::MakeHeadlessConfig("plana-loading-missing", SandboxScene))));
    const world::EntityId Entity = Engine.GetWorld().Spawn("Broken");
    Engine.GetWorld().AddOrReplace<world::TransformComponent>(Entity);
    Engine.GetWorld().AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath =
        core::MeshPath(core::PathText{"engine://models/not_there/mesh_0"});
    StepUntilShown(Engine);
    CHECK(Engine.GetStats().SimTicksExecuted == 1u);
}

TEST_CASE("The loading screen shows between ticks only", "[runtime][scene][loading][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(InRealTime(test::MakeHeadlessConfig("plana-loading-screen", SandboxScene))));
    StepUntilShown(Engine);
    const ui::UiWorld& Ui = *Engine.TryGetUi();
    CHECK_FALSE(Ui.IsScreenOpen(LoadingScreen));

    constexpr f32 MinShownSec = 0.2f;
    ShowLoadingScreenAtOnce(Engine, MinShownSec);
    REQUIRE(Engine.LoadScene(LookdevScene));
    const auto Loaded = std::chrono::steady_clock::now();
    REQUIRE(Engine.StepFrame());
    REQUIRE(StageOf(Engine) == "AwaitsFirstTick");
    CHECK(Ui.IsScreenOpen(LoadingScreen));
    CHECK(Engine.GetWorld().TryGetResource<gameplay::SceneLoadingResource>()->Progress < 1.0f);

    StepUntilShown(Engine);
    CHECK(std::chrono::duration<f32>(std::chrono::steady_clock::now() - Loaded).count() >= MinShownSec);
    CHECK_FALSE(Ui.IsScreenOpen(LoadingScreen));
    CHECK(Engine.GetWorld().TryGetResource<gameplay::SceneLoadingResource>()->Progress == 1.0f);
}

TEST_CASE("A game without a loading screen keeps its last picture", "[runtime][scene][loading][ui]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(InRealTime(test::MakeHeadlessConfig("plana-no-loading-screen", SandboxScene))));
    ShowLoadingScreenAtOnce(Engine, 0.0f);
    REQUIRE(Engine.PatchTuning("loading_screen", {{"screen", ""}}));
    StepWhile(Engine, [&] {
        CHECK(Engine.TryGetUi()->GetOpenScreens().empty());
        return StageOf(Engine) != "Shown";
    });
    CHECK(StageOf(Engine) == "Shown");
}

TEST_CASE("Every scene says once that it is ready, in its second moving tick", "[runtime][scene][loading]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-scene-ready", SandboxScene)));
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(3) == 3u);
    CHECK(CountReady(Engine) == 0u);
    Engine.SetSimulationPaused(false);
    for (i32 Scene = 0; Scene < 2; ++Scene) {
        REQUIRE(Engine.StepFrame());
        CHECK(CountReady(Engine) == 0u);
        REQUIRE(Engine.StepFrame());
        CHECK(CountReady(Engine) == 1u);
        REQUIRE(Engine.StepFrame());
        CHECK(CountReady(Engine) == 0u);
        REQUIRE(Engine.LoadScene(SandboxScene));
    }
}

TEST_CASE("A play that began with a loading screen replays to the same end", "[runtime][scene][loading][replay]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        InRealTime(test::MakeHeadlessConfig("plana-loading-replay", "game://scenes/third_person_sample.scene.json"));
    Config.InputRecording = runtime::InputRecordingMode::InputOnly;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    ShowLoadingScreenAtOnce(Engine, 0.0f);
    REQUIRE(Engine.LoadScene("game://scenes/third_person_sample.scene.json"));
    StepTicks(Engine, 90);

    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);
    REQUIRE(Engine.StartReplay(*Recording, -1.0));
    StepWhile(Engine, [&] {
        return !Engine.InspectReplay()["result"]["matches"].IsBool();
    });
    INFO(core::ToCompactJsonText(Engine.InspectReplay()));
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
}

TEST_CASE("The first picture of a scene has every asset on the GPU", "[runtime][scene][loading][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(InRealTime(test::MakeGpuSceneConfig("plana-loading-gpu", SandboxScene, 160, 120)))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping first picture test");
    }
    StepUntilShown(Engine);
    const f32 ShowAfterSec = GENERATE(0.0f, 10.0f);
    REQUIRE(Engine.PatchTuning("loading_screen", {{"show_after_sec", ShowAfterSec}, {"min_shown_sec", 0.0}}));
    REQUIRE(Engine.LoadScene(LookdevScene));
    StepUntilShown(Engine);

    const auto Uploaded = [&Engine] {
        return *Engine.TryGetRenderer()->GetGpuAssetCache().Inspect().Find("total_uploaded_bytes")->AsU64();
    };
    const u64 WithFirstPicture = Uploaded();
    REQUIRE(Engine.StepFrames(4) == 4u);
    CHECK(Uploaded() == WithFirstPicture);
}
