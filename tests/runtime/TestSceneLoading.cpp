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
    return *test::ValueOf(Engine.InspectSubsystem("runtime")).Find("SceneLoading");
}

std::string StageOf(const runtime::Runtime& Engine) {
    return *InspectLoading(Engine).Find("Stage")->AsString();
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
    const u64 End = Engine.GetSimTick() + Ticks;
    StepWhile(Engine, [&] {
        return Engine.GetSimTick() < End;
    });
    REQUIRE(Engine.GetSimTick() >= End);
}

usize CountReady(const runtime::Runtime& Engine) {
    return Engine.GetWorld().ReadMessages<gameplay::SceneReadyMessage>().size();
}

void ShowLoadingScreenAtOnce(runtime::Runtime& Engine, f32 MinShownSec) {
    REQUIRE(Engine.PatchTuning("loading_screen", {{"ShowAfterSec", 0.0}, {"MinShownSec", MinShownSec}}));
}

}  // namespace

TEST_CASE("The first picture of a scene has every asset on the GPU", "[runtime][scene][loading][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!Engine.Initialize(InRealTime(test::MakeGpuSceneConfig("plana-loading-gpu", SandboxScene, 160, 120)))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping first picture test");
    }
    StepUntilShown(Engine);
    const f32 ShowAfterSec = GENERATE(0.0f, 10.0f);
    REQUIRE(Engine.PatchTuning("loading_screen", {{"ShowAfterSec", ShowAfterSec}, {"MinShownSec", 0.0}}));
    REQUIRE(Engine.LoadScene(LookdevScene));
    StepUntilShown(Engine);

    const auto Uploaded = [&Engine] {
        return *Engine.TryGetRenderer()->GetGpuAssetCache().Inspect().Find("TotalUploadedBytes")->AsU64();
    };
    const u64 WithFirstPicture = Uploaded();
    REQUIRE(Engine.StepFrames(4) == 4u);
    CHECK(Uploaded() == WithFirstPicture);
}
