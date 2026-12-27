#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <concepts>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestLogLevels.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/cli/CliApp.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

TEST_CASE("Free camera ascends/descends with RMB + E/Q only", "[runtime][input]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 1;

    runtime::Runtime EngineRuntime;
    REQUIRE(EngineRuntime.Initialize(Config));
    EngineRuntime.ClearWorldScene("free_camera_test");

    world::World& RuntimeWorld = EngineRuntime.GetWorld();
    const world::EntityId Camera = RuntimeWorld.Spawn("FreeCamera");
    RuntimeWorld.AddOrReplace<world::TransformComponent>(Camera);
    RuntimeWorld.AddOrReplace<world::CameraComponent>(Camera);
    RuntimeWorld.AddOrReplace<world::FreeFlyCameraComponent>(Camera);

    const auto StepWithKeys = [&](bool RightMouse, std::initializer_list<platform::KeyCode> Keys) {
        const f64 Before = RuntimeWorld.Get<world::TransformComponent>(Camera).Position.Y;
        platform::InputFrame Frame{};
        Frame.SetKeyDown(platform::KeyCode::MouseRight, RightMouse);
        for (const platform::KeyCode Key : Keys) {
            Frame.SetKeyDown(Key, true);
        }
        EngineRuntime.GetPlatform().InjectInput(Frame);
        REQUIRE(EngineRuntime.StepFrame());
        return RuntimeWorld.Get<world::TransformComponent>(Camera).Position.Y - Before;
    };

    CHECK(StepWithKeys(true, {platform::KeyCode::KeyE}) > 1e-4);
    CHECK(StepWithKeys(false, {platform::KeyCode::KeyE}) == Catch::Approx(0.0));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ}) < -1e-4);
    CHECK(StepWithKeys(false, {platform::KeyCode::KeyQ}) == Catch::Approx(0.0));

    for (const platform::KeyCode Key :
         {platform::KeyCode::Numpad9,
          platform::KeyCode::PageUp,
          platform::KeyCode::Numpad7,
          platform::KeyCode::PageDown}) {
        INFO("Unbound key: " << plana::core::EnumName(Key));
        CHECK(StepWithKeys(true, {Key}) == Catch::Approx(0.0));
    }

    CHECK(StepWithKeys(true, {platform::KeyCode::Space, platform::KeyCode::LeftControl}) == Catch::Approx(0.0));

    CHECK(plana::core::EnumFromName<platform::KeyCode>("Numpad7") == platform::KeyCode::Numpad7);
    CHECK_FALSE(plana::core::EnumFromName<platform::KeyCode>("Count").has_value());

    plana::core::Json Contexts =
        EngineRuntime.GetWorld().TuningToJson("input_bindings", plana::core::FieldFilter::Saved)["Contexts"];
    Contexts["FreeCamera"]["Actions"]["fly_up"] = plana::test::ParseJsonText(R"(["KeyR"])");
    const plana::core::Json FlyUpPatch{{"Contexts", std::move(Contexts)}};
    REQUIRE(EngineRuntime.PatchTuning("input_bindings", FlyUpPatch));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyR}) > 1e-4);
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyE}) == Catch::Approx(0.0));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ}) < -1e-4);

    RuntimeWorld.Remove<world::FreeFlyCameraComponent>(Camera);
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ, platform::KeyCode::KeyW}) == Catch::Approx(0.0));

    EngineRuntime.Shutdown();
}

namespace {

using ProbeNothingWorld = plana::gameplay::GameWorld<plana::world::Reads<>, plana::world::Writes<>>;

class LifecycleProbeModule final : public plana::gameplay::IGameModule {
public:
    explicit LifecycleProbeModule(bool InRegisterSucceeds)
        : RegisterSucceeds(InRegisterSucceeds) {}

    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "lifecycle_probe";
    }

    void OnRegisterSystems(plana::gameplay::GameSystemRegistrar& Systems) override {
        ++RegisterCalls;
        if (!RegisterSucceeds) {
            Systems.Add<ProbeNothingWorld>(
                {.Name = "physics.extra", .Stage = plana::world::SystemStage::Input},
                [](ProbeNothingWorld& /*World*/) {}
            );
        }
    }

    plana::i32 RegisterCalls = 0;

private:
    bool RegisterSucceeds = true;
};

}  // namespace

namespace {

struct StageOrderProbeResource {
    static constexpr auto OnSceneLoad = plana::world::SceneLoad::Reset;
    std::vector<std::string> Ran;
    bool AllDeltasPositive = true;
    bool SawResolvedInput = false;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<StageOrderProbeResource>(
                "Test game resource: what the stage order probe systems saw."
            )
                .Field("Ran", &StageOrderProbeResource::Ran)
                .Field("AllDeltasPositive", &StageOrderProbeResource::AllDeltasPositive)
                .Field("SawResolvedInput", &StageOrderProbeResource::SawResolvedInput)
                .Build();
        return Descriptor;
    }
};

using ProbeWorld = plana::gameplay::GameWorld<
    plana::world::Reads<plana::world::FixedTime, plana::gameplay::PlayerInputs, plana::gameplay::PlayerComponent>,
    plana::world::Writes<StageOrderProbeResource>>;

void RecordProbeRun(ProbeWorld& World, std::string Name) {
    StageOrderProbeResource& Probe = World.GetResource<StageOrderProbeResource>();
    Probe.Ran.push_back(std::move(Name));
    Probe.SawResolvedInput = Probe.SawResolvedInput ||
        !World.GetResource<plana::gameplay::PlayerInputs>()
             .ForPlayer(plana::gameplay::PlayerComponent{.Slot = 0u})
             .ActiveContext.IsEmpty();
    Probe.AllDeltasPositive = Probe.AllDeltasPositive && World.GetResource<plana::world::FixedTime>().DeltaSec > 0.0f;
}

void ProbeInput(ProbeWorld& World) {
    RecordProbeRun(World, "stage_order_probe.input");
}

void ProbePrePhysics(ProbeWorld& World) {
    RecordProbeRun(World, "stage_order_probe.pre_physics");
}

void ProbePostPhysics(ProbeWorld& World) {
    RecordProbeRun(World, "stage_order_probe.post_physics");
}

class StageOrderProbeModule final : public plana::gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "stage_order_probe";
    }

    void OnRegisterComponents(plana::gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<StageOrderProbeResource>();
    }

    void OnRegisterSystems(plana::gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "stage_order_probe.input", .Stage = plana::world::SystemStage::Input}, ProbeInput);
        Systems.Add(
            {.Name = "stage_order_probe.pre_physics",
             .Stage = plana::world::SystemStage::PrePhysics,
             .After = {"gameplay.root_motion_handoff"},
             .Before = {"gameplay.ragdoll_activation"}},
            ProbePrePhysics
        );
        Systems.Add(
            {.Name = "stage_order_probe.post_physics", .Stage = plana::world::SystemStage::PostPhysics},
            ProbePostPhysics
        );
    }
};

template <typename T>
concept CanStepPhysics = requires(T& Physics, plana::physics::PhysicsStepWorld View) { Physics.Step(View, 0.0); };
template <typename T>
concept CanResetPhysics = requires(T& Physics) { Physics.ResetSimulationState(); };
template <typename T>
concept CanShutdownPhysics = requires(T& Physics) { Physics.Shutdown(); };
static_assert(CanStepPhysics<plana::physics::PhysicsWorld>);
static_assert(!CanStepPhysics<plana::gameplay::GamePhysics>);
static_assert(!CanResetPhysics<plana::gameplay::GamePhysics>);
static_assert(!CanShutdownPhysics<plana::gameplay::GamePhysics>);

using ReadTransformWorld = plana::gameplay::GameWorld<
    plana::world::Reads<plana::world::TransformComponent>,
    plana::world::Writes<plana::world::CameraComponent>>;
template <typename WorldType, typename ComponentType>
concept CanTryGet = requires(WorldType& View) { View.template TryGet<ComponentType>(plana::world::EntityId{}); };
template <typename WorldType, typename ComponentType>
concept CanAddComponent =
    requires(WorldType& View) { View.template AddOrReplace<ComponentType>(plana::world::EntityId{}); };
template <typename WorldType>
concept CanSpawn = requires(WorldType& View) { View.Spawn("x"); };
static_assert(std::is_same_v<
              decltype(std::declval<ReadTransformWorld&>()
                           .TryGet<plana::world::TransformComponent>(plana::world::EntityId{})),
              const plana::world::TransformComponent*>);
static_assert(
    std::is_same_v<
        decltype(std::declval<ReadTransformWorld&>().TryGet<plana::world::CameraComponent>(plana::world::EntityId{})),
        plana::world::CameraComponent*>
);
static_assert(!CanTryGet<ReadTransformWorld, plana::world::NameComponent>);
static_assert(!CanAddComponent<ReadTransformWorld, plana::world::CameraComponent>);
static_assert(!CanAddComponent<ReadTransformWorld, plana::world::TransformComponent>);
static_assert(!CanSpawn<ReadTransformWorld>);
static_assert(
    !CanSpawn<plana::gameplay::GameWorld<plana::world::Reads<>, plana::world::Writes<plana::world::NameComponent>>>
);

static_assert(plana::world::OwnedComponent<plana::anim::AnimatorRuntimeComponent>);
static_assert(!plana::world::OwnedComponent<plana::anim::AnimatorComponent>);
static_assert(std::is_same_v<
              decltype(std::declval<plana::world::World&>()
                           .TryGet<plana::anim::AnimatorRuntimeComponent>(plana::world::EntityId{})),
              const plana::anim::AnimatorRuntimeComponent*>);
static_assert(!CanAddComponent<plana::world::World, plana::anim::AnimatorRuntimeComponent>);
static_assert(CanAddComponent<plana::world::World, plana::anim::AnimatorComponent>);
static_assert(std::is_same_v<
              decltype(std::declval<plana::world::World&>()
                           .TryGet<plana::anim::AnimatorRuntimeComponent>(plana::anim::AnimationWrite, {})),
              plana::anim::AnimatorRuntimeComponent*>);

}  // namespace

TEST_CASE("CLI headless execution entry point", "[runtime][cli]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::array<std::string_view, 4> Args = {"--frames", "10", "--seed", "0xABCD"};
    REQUIRE(plana::cli::RunCli(Args) == 0);

    const plana::test::ScopedLogLevels LogLevels;
    const std::array<std::string_view, 4> RunWithLogLevel = {"--log-level", "warn", "--log-level", "Physics=error"};
    REQUIRE(plana::cli::RunCli(RunWithLogLevel) == 0);
    CHECK(plana::core::Logger::GetMinLevel(plana::core::LogCategory::Render) == plana::core::LogLevel::Warn);
    CHECK(plana::core::Logger::GetMinLevel(plana::core::LogCategory::Physics) == plana::core::LogLevel::Error);

    const std::array<std::string_view, 1> BadArgs = {"--nonexistent-flag"};
    REQUIRE(plana::cli::RunCli(BadArgs) == 2);
    const std::array<std::string_view, 1> HelpArgs = {"--help"};
    REQUIRE(plana::cli::RunCli(HelpArgs) == 0);

#if defined(PLANA_HEADLESS_ONLY)
    const std::array<std::string_view, 3> WindowArgs = {"--window", "--frames", "1"};
    REQUIRE(plana::cli::RunCli(WindowArgs) != 0);
#else
    plana::runtime::Runtime WindowedRuntime;
    plana::runtime::RuntimeConfig WinConfig{};
    WinConfig.Mode = plana::runtime::RuntimeMode::Window;
    WinConfig.Graphics = plana::runtime::GraphicsMode::Off;
    WinConfig.Window.Title = "PlanaEngine Hidden Test";
    WinConfig.Window.Width = 640;
    WinConfig.Window.Height = 360;
    WinConfig.Window.Hidden = true;
    WinConfig.WorkerThreads = 2;
    WinConfig.MaxFrames = 3;

    REQUIRE(WindowedRuntime.Initialize(WinConfig));
    REQUIRE(WindowedRuntime.GetPlatform().GetNativeWindowHandle() != nullptr);
    const plana::runtime::RuntimeStats WinStats = plana::test::ValueOf(WindowedRuntime.Run());
    REQUIRE(WinStats.FramesExecuted == 3);
    const auto Snapshot = WindowedRuntime.Inspect();
    REQUIRE(Snapshot["Mode"] == "Window");
    REQUIRE(Snapshot["Platform"]["WindowBuildSupported"] == true);
    WindowedRuntime.Shutdown();
#endif
}

namespace {

// Longer than a busy machine holds up a frame by itself, so that only a frame or stage with this stall takes this long.
constexpr std::chrono::milliseconds StallTime{500};
constexpr double StallMs = std::chrono::duration<double, std::milli>(StallTime).count();

plana::runtime::RuntimeStats RunWithStalledFirstFrame(plana::u64 WarmupFrames, plana::core::Json& OutSnapshot) {
    using plana::world::SystemStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.TimingWarmupFrames = WarmupFrames;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    plana::u64 Runs = 0;
    const plana::test::ScopedTestSystem Stall(
        EngineRuntime,
        {
            .Name = "test.stall",
            .Stage = SystemStage::PrePhysics,
            .Run = [&Runs](plana::world::SystemContext&) {
                if (Runs++ == 0) {
                    std::this_thread::sleep_for(StallTime);
                }
            },
        }
    );

    const plana::runtime::RuntimeStats Stats = plana::test::ValueOf(EngineRuntime.Run());
    OutSnapshot = EngineRuntime.CapturePerformanceSnapshot();
    EngineRuntime.Shutdown();
    return Stats;
}

}  // namespace

TEST_CASE("Runtime excludes timing warm-up frames from wall-clock and CPU stage aggregates", "[runtime][perf]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    constexpr auto PrePhysicsIndex = static_cast<plana::usize>(plana::world::SystemStage::PrePhysics);

    SECTION("Without warm-up the stalled first frame dominates the aggregates") {
        plana::core::Json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(0, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.TimedFrames == 6);
        REQUIRE(Stats.MaxFrameTimeMs >= StallMs);
        REQUIRE(Stats.StageTimings[PrePhysicsIndex].MaxMs >= StallMs);
        REQUIRE(Snapshot["FrameWallTimeMs"]["WarmupFrames"] == 0);
        REQUIRE(Snapshot["FrameWallTimeMs"]["TimedFrames"] == 6);
    }

    SECTION("One warm-up frame removes the stall while every frame still executes") {
        plana::core::Json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(1, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Snapshot["SimTicksExecuted"] == 6);
        REQUIRE(Stats.TimedFrames == 5);
        REQUIRE(Stats.MaxFrameTimeMs < StallMs);
        REQUIRE(Stats.AverageFrameTimeMs == Catch::Approx(Stats.TotalWallTimeMs / 5.0));

        const plana::runtime::StageTimingStats& PrePhysics = Stats.StageTimings[PrePhysicsIndex];
        REQUIRE(PrePhysics.MaxMs < StallMs);
        REQUIRE(PrePhysics.AverageMs == Catch::Approx(PrePhysics.TotalMs / 5.0));

        REQUIRE(Snapshot["FramesExecuted"] == 6);
        REQUIRE(Snapshot["FrameWallTimeMs"]["WarmupFrames"] == 1);
        REQUIRE(Snapshot["FrameWallTimeMs"]["TimedFrames"] == 5);
        REQUIRE(plana::test::ValueOf(Snapshot["FrameWallTimeMs"]["MaxMs"].AsF64()) < StallMs);
    }

    SECTION("Warm-up covering the whole run leaves the aggregates empty but keeps the last frame") {
        plana::core::Json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(10, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.TimedFrames == 0);
        REQUIRE(Stats.TotalWallTimeMs == 0.0);
        REQUIRE(Stats.AverageFrameTimeMs == 0.0);
        REQUIRE(Stats.MaxFrameTimeMs == 0.0);
        REQUIRE(Stats.LastFrameTimeMs > 0.0);
        REQUIRE(Stats.StageTimings[PrePhysicsIndex].TotalMs == 0.0);
    }
}

TEST_CASE("Each fixed-tick stage's CPU time counts under that stage", "[runtime][perf]") {
    using plana::world::SystemStage;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    const plana::test::ScopedTestSystem Stall(
        EngineRuntime,
        {
            .Name = "test.input_stall",
            .Stage = SystemStage::Input,
            .Run = [](plana::world::SystemContext&) {
                std::this_thread::sleep_for(StallTime);
            },
        }
    );

    REQUIRE(EngineRuntime.StepFrame());
    const auto& Timings = EngineRuntime.GetStats().StageTimings;
    CHECK(Timings[static_cast<plana::usize>(SystemStage::Input)].LastMs >= StallMs);
    CHECK(Timings[static_cast<plana::usize>(SystemStage::PrePhysics)].LastMs < StallMs);
}

TEST_CASE("Runtime counts long frames and perf_inspect reports them", "[runtime][perf][agent]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    REQUIRE(EngineRuntime.GetLongFrameThresholdMs() == Catch::Approx(25.0));

    EngineRuntime.RegisterFrameHook(
        plana::runtime::FrameHookPoint::BeforeTicks,
        [](const plana::runtime::FrameContext& Context) {
            if (Context.FrameIndex == 1 || Context.FrameIndex == 3) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
        }
    );
    const plana::runtime::RuntimeStats Stats = plana::test::ValueOf(EngineRuntime.Run());
    REQUIRE(Stats.LongFrames >= 2);
    REQUIRE(Stats.LongFrames <= Stats.TimedFrames);

    plana::agent::EditorCommandRegistry Commands(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const plana::core::Json Performance = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "perf_inspect"},
        {"params", plana::core::Json::MakeObject()},
    });
    REQUIRE(Performance.Contains("result"));
    const plana::core::Json& Result = Performance["result"];
    REQUIRE(Result["FrameWallTimeMs"]["LongFrames"] == Stats.LongFrames);
    REQUIRE(plana::test::ValueOf(Result["FrameWallTimeMs"]["LongFrameThresholdMs"].AsF64()) == Catch::Approx(25.0));
    REQUIRE(Result["Gpu"]["GraphicsActive"] == false);
    REQUIRE(Result["FrameWallTimeMs"]["RecentFrames"] == Stats.TimedFrames);
    REQUIRE(plana::test::ValueOf(Result["FrameWallTimeMs"]["RecentP99Ms"].AsF64()) >= 40.0);
    REQUIRE(plana::test::ValueOf(Result["SlowestRecentFrame"]["WallMs"].AsF64()) >= 40.0);
    REQUIRE(Result["AudioOutput"].Contains("UnderrunFrames"));
    REQUIRE(plana::test::ValueOf(Result["Memory"]["ProcessMb"].AsF64()) > 1.0);
    REQUIRE_FALSE(Result["Memory"].Contains("GpuUsedMb"));

    REQUIRE(EngineRuntime.GetStats().LongFrames == Stats.LongFrames);

    REQUIRE(Dispatcher
                .ExecuteRequest({
                    {"jsonrpc", "2.0"},
                    {"id", 3},
                    {"method", "perf_reset"},
                    {"params", plana::core::Json::MakeObject()},
                })
                .Contains("result"));
    const plana::core::Json AfterReset = EngineRuntime.CapturePerformanceSnapshot();
    REQUIRE(AfterReset["FrameWallTimeMs"]["RecentFrames"] == 0);
    REQUIRE(AfterReset["SlowestRecentFrame"].IsNull());

    const plana::core::Json BadTop = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "perf_inspect"},
        {"params", {{"MaxSystems", "no"}}},
    });
    REQUIRE(BadTop.Contains("error"));

    const plana::core::Json Audio = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "engine_state"},
        {"params", {{"Subsystem", "audio"}}},
    });
    REQUIRE(Audio.Contains("result"));
    REQUIRE(Audio["result"]["Subsystem"] == "plana::audio::AudioEngine");
    REQUIRE(Audio["result"]["OutputRing"].Contains("UnderrunFrames"));

    EngineRuntime.Shutdown();
}

TEST_CASE("CLI --warmup-frames extends a bounded run", "[runtime][cli][perf]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::array<std::string_view, 4> Args = {"--frames", "4", "--warmup-frames", "2"};
    REQUIRE(plana::cli::RunCli(Args) == 0);
}

namespace {

[[nodiscard]] plana::u64 CountHotReloadsAfterEdit(
    std::optional<plana::u32> PollIntervalMs,
    const char* Stem,
    bool FullReload = false
) {
    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath(Stem);
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "tuning", Ec);
    std::ofstream(TemporaryContent / "tuning" / "spring_bone.json") << R"({"SchemaVersion":1,"Values":{}})";

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    Config.HotReloadPollIntervalMs = PollIntervalMs;
    REQUIRE(Engine.Initialize(Config));

    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://tuning/spring_bone.json",
        R"({"SchemaVersion":1,"Values":{"ReferenceRateHz":20.0}})"
    ));
    if (FullReload) {
        Engine.RequestFullReload();
    }
    REQUIRE(Engine.StepFrame());
    const plana::u64 Applied = Engine.GetStats().HotReloadEventsApplied;

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
    return Applied;
}

}  // namespace
