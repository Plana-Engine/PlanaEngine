#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "plana/anim/AnimRuntimeComponent.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeShowcaseConfig() {
    plana::runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-sim-step-test";
    Cfg.Mode = plana::runtime::RuntimeMode::Headless;
    Cfg.Graphics = plana::runtime::GraphicsMode::Disabled;
    Cfg.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    // Rigid bodies, character controllers, animation and SpringBone all in one scene.
    Cfg.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Cfg.FixedTimestepSeconds = 1.0 / 60.0;
    Cfg.DeterministicClock = true;
    Cfg.WorkerThreads = 2;
    return Cfg;
}

// Exact simulation fingerprint: every Transform plus every evaluated pose, in EntityId order.
struct SimFingerprint {
    std::vector<plana::f64> Values;
};

[[nodiscard]] SimFingerprint Capture(plana::world::World& TargetWorld) {
    SimFingerprint Out;
    TargetWorld.EachDeterministic<plana::world::TransformComponent>([&](plana::world::EntityId /*Entity*/,
                                                                        const plana::world::TransformComponent& Trans) {
        Out.Values.push_back(Trans.Position.X);
        Out.Values.push_back(Trans.Position.Y);
        Out.Values.push_back(Trans.Position.Z);
        Out.Values.push_back(Trans.Rotation.w);
        Out.Values.push_back(Trans.Rotation.x);
        Out.Values.push_back(Trans.Rotation.y);
        Out.Values.push_back(Trans.Rotation.z);
    });
    TargetWorld.EachDeterministic<plana::anim::AnimRuntimeComponent>(
        [&](plana::world::EntityId /*Entity*/, const plana::anim::AnimRuntimeComponent& AnimState) {
            for (const plana::core::Mat4& Mat : AnimState.ModelSpaceMatrices) {
                for (plana::i32 Col = 0; Col < 4; ++Col) {
                    for (plana::i32 Row = 0; Row < 4; ++Row) {
                        Out.Values.push_back(static_cast<plana::f64>(Mat[Col][Row]));
                    }
                }
            }
        }
    );
    return Out;
}

constexpr plana::u64 WarmupFrames = 4;
constexpr plana::u32 SteppedTicks = 60;

}  // namespace

TEST_CASE("RequestSimulationStep only queues ticks while paused", "[runtime][sim_step]") {
    using namespace plana;
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
    REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);

    Engine.RequestSimulationStep(1);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    Engine.SetSimulationPaused(true);
    Engine.RequestSimulationStep(2);
    Engine.RequestSimulationStep(1);
    CHECK(Engine.GetPendingSimulationSteps() == 3u);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetPendingSimulationSteps() == 2u);

    Engine.SetSimulationPaused(false);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("Paused single steps reproduce continuous play exactly", "[runtime][sim_step][determinism]") {
    using namespace plana;
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    SimFingerprint Continuous;
    {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames + SteppedTicks) == WarmupFrames + SteppedTicks);
        Continuous = Capture(Engine.GetWorld());
        Engine.Shutdown();
    }
    REQUIRE(!Continuous.Values.empty());

    SECTION("one requested step per frame") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        Engine.SetSimulationPaused(true);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.RequestSimulationStep(1);
            REQUIRE(Engine.StepFrame());
        }
        CHECK(Engine.GetPendingSimulationSteps() == 0u);
        CHECK(Capture(Engine.GetWorld()).Values == Continuous.Values);
        Engine.Shutdown();
    }

    SECTION("paused frames between steps change nothing") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        Engine.SetSimulationPaused(true);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.RequestSimulationStep(1);
            REQUIRE(Engine.StepFrame());
            const SimFingerprint AfterStep = Capture(Engine.GetWorld());
            REQUIRE(Engine.StepFrames(2) == 2u);
            INFO("Paused frames after stepped tick " << Tick);
            REQUIRE(Capture(Engine.GetWorld()).Values == AfterStep.Values);
        }
        CHECK(Capture(Engine.GetWorld()).Values == Continuous.Values);
        Engine.Shutdown();
    }

    core::Logger::SetConsoleEnabled(PrevConsole);
}
